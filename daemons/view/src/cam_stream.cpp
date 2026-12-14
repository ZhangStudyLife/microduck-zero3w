#include "cam_stream.hpp"
#include "cam_webrtc.hpp"
#include <event2/buffer.h>
#include <event2/bufferevent.h>
#include <algorithm>
#include <cerrno>
#include <cstring>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

namespace {
using Bytes = std::vector<uint8_t>;
constexpr timeval second{1, 0};

void u32(Bytes& b, uint32_t n) {
    b.insert(b.end(), {uint8_t(n >> 24), uint8_t(n >> 16), uint8_t(n >> 8), uint8_t(n)});
}
void u16(Bytes& b, uint16_t n) { b.insert(b.end(), {uint8_t(n >> 8), uint8_t(n)}); }
void patch(Bytes& b, size_t at, uint32_t n) {
    for (int i = 3; i >= 0; --i) { b[at + i] = uint8_t(n); n >>= 8; }
}
size_t box(Bytes& b, const char* name) {
    size_t at = b.size();
    u32(b, 0);
    b.insert(b.end(), name, name + 4);
    return at;
}
void end(Bytes& b, size_t at) { patch(b, at, b.size() - at); }
void words(Bytes& b, std::initializer_list<uint32_t> values) {
    for (auto n : values) u32(b, n);
}
void matrix(Bytes& b) { words(b, {65536,0,0, 0,65536,0, 0,0,0x40000000}); }

void init(Bytes& b, const CamFrameDesc& d, const Bytes& vps, const Bytes& sps, const Bytes& pps) {
    b.clear();
    bool hevc = d.flags & CAM_FRAME_H265;
    Bytes profile;
    if (hevc) {
        for (size_t i = 0; i < sps.size() && profile.size() < 15; ++i) {
            if (i >= 2 && !sps[i-2] && !sps[i-1] && sps[i] == 3) continue;
            profile.push_back(sps[i]);
        }
        if (profile.size() < 15) return;
    }
    auto ftyp = box(b, "ftyp");
    words(b, {0x69736f36, 1, 0x69736f36, hevc ? 0x68766331u : 0x61766331u});
    end(b, ftyp);
    auto moov = box(b, "moov"), mvhd = box(b, "mvhd");
    words(b, {0,0,0,90000,0,65536,0x01000000,0,0});
    matrix(b); words(b, {0,0,0,0,0,0,2}); end(b, mvhd);
    auto trak = box(b, "trak"), tkhd = box(b, "tkhd");
    words(b, {7,0,0,1,0,0,0,0,0,0}); matrix(b);
    words(b, {uint32_t(d.width) << 16, uint32_t(d.height) << 16}); end(b, tkhd);
    auto mdia = box(b, "mdia"), mdhd = box(b, "mdhd");
    words(b, {0,0,0,90000,0,0x55c40000}); end(b, mdhd);
    auto hdlr = box(b, "hdlr");
    words(b, {0,0,0x76696465,0,0,0}); b.push_back(0); end(b, hdlr);
    auto minf = box(b, "minf"), vmhd = box(b, "vmhd");
    words(b, {1,0,0}); end(b, vmhd);
    auto dinf = box(b, "dinf"), dref = box(b, "dref");
    words(b, {0,1}); auto url = box(b, "url "); u32(b, 1);
    end(b, url); end(b, dref); end(b, dinf);
    auto stbl = box(b, "stbl"), stsd = box(b, "stsd");
    words(b, {0,1}); auto entry = box(b, hevc ? "hvc1" : "avc1");
    words(b, {0,1,0,0,0,0}); u16(b, d.width); u16(b, d.height);
    words(b, {0x480000,0x480000,0}); u16(b, 1);
    b.insert(b.end(), 32, 0); u16(b, 24); u16(b, 0xffff);
    auto config = box(b, hevc ? "hvcC" : "avcC");
    if (hevc) {
        b.push_back(1);
        b.insert(b.end(), profile.begin() + 3, profile.end());
        b.insert(b.end(), {0xf0,0,0xfc,0xfd,0xf8,0xf8,0,0,0x0f,3});
        unsigned type = 32;
        for (auto nal : {&vps, &sps, &pps}) {
            b.push_back(0x80 | type++); u16(b, 1); u16(b, nal->size());
            b.insert(b.end(), nal->begin(), nal->end());
        }
    } else {
        b.insert(b.end(), {1,sps[1],sps[2],sps[3],0xff,0xe1});
        u16(b, sps.size()); b.insert(b.end(), sps.begin(), sps.end());
        b.push_back(1); u16(b, pps.size()); b.insert(b.end(), pps.begin(), pps.end());
    }
    end(b, config); end(b, entry); end(b, stsd);
    for (auto name : {"stts", "stsc", "stsz", "stco"}) {
        auto at = box(b, name); words(b, {0,0});
        if (!std::strcmp(name, "stsz")) u32(b, 0);
        end(b, at);
    }
    end(b, stbl); end(b, minf); end(b, mdia); end(b, trak);
    auto mvex = box(b, "mvex"), trex = box(b, "trex");
    words(b, {0,1,1,0,0,0}); end(b, trex); end(b, mvex); end(b, moov);
}

void fragment(Bytes& b, uint32_t seq, uint64_t dts, uint32_t dur, uint32_t size, bool idr) {
    b.clear();
    auto moof = box(b, "moof"), mfhd = box(b, "mfhd");
    words(b, {0,seq}); end(b, mfhd);
    auto traf = box(b, "traf"), tfhd = box(b, "tfhd");
    words(b, {0x020000,1}); end(b, tfhd);
    auto tfdt = box(b, "tfdt");
    words(b, {0x01000000,uint32_t(dts >> 32),uint32_t(dts)}); end(b, tfdt);
    auto trun = box(b, "trun");
    words(b, {0x701,1,0,dur,size,idr ? 0x02000000u : 0x01010000u});
    end(b, trun); end(b, traf); end(b, moof);
    patch(b, trun + 16, b.size() + 8);
    auto mdat = box(b, "mdat"); patch(b, mdat, size + 8);
}

// Locate 00 00 01; the optional fourth zero is trimmed from the previous NAL.
size_t prefix(const uint8_t* p, size_t i, size_t n) {
    for (; i + 2 < n; ++i) if (!p[i] && !p[i+1] && p[i+2] == 1) return i;
    return n;
}
} // namespace

bool AnnexB::next(const uint8_t*& nal, size_t& length) {
    while (cursor < end) {
        cursor += prefix(cursor, 0, end - cursor);
        if (cursor == end) break;
        nal = cursor + 3;
        cursor = nal + prefix(nal, 0, end - nal);
        length = cursor - nal;
        while (length && !nal[length-1]) --length;
        if (length) return true;
    }
    return false;
}

CamStream::CamStream(event_base* base) : base_(base),
    retry_(evtimer_new(base, [](int, short, void* arg) { static_cast<CamStream*>(arg)->open_source(); }, this)),
    chunk_(evbuffer_new()) {
    // Each three-byte start code expands by at most one byte per NAL.
    sample_.reserve(CAM_RING_SLOT_SIZE + CAM_RING_SLOT_SIZE / 4);
    header_.reserve(128);
}
CamStream::~CamStream() { close_source(); event_free(retry_); evbuffer_free(chunk_); }

void CamStream::attach(evhttp_request* req, bool mjpeg, std::string_view page) {
    if (total_viewers() >= 6) return respond(req, 503, R"({"ok":false,"error":"viewers"})");
    auto* headers = evhttp_request_get_output_headers(req);
    evhttp_add_header(headers, "Cache-Control", "no-store");
    evhttp_add_header(headers, "X-Accel-Buffering", "no");
    evhttp_add_header(headers, "Content-Type", mjpeg ? "multipart/x-mixed-replace; boundary=frame" : "video/mp4");
    auto* conn = evhttp_request_get_connection(req);
    int fd = bufferevent_getfd(evhttp_connection_get_bufferevent(conn)), one = 1, limit = 65536;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &limit, sizeof(limit));
    evhttp_connection_set_closecb(conn, [](evhttp_connection* c, void* arg) {
        static_cast<CamStream*>(arg)->detach(c);
    }, this);
    viewers_.push_back({conn, req, std::string(page), mjpeg});
    evhttp_send_reply_start(req, 200, nullptr);
    if (fd_ >= 0 && !mjpeg) request_keyframe();
    on_webrtc_change();
}

void CamStream::release(std::string_view page) {
    for (auto it = viewers_.begin(); it != viewers_.end();) {
        auto& viewer = *it++;
        if (viewer.page == page) evhttp_connection_free(viewer.conn);
    }
}

void CamStream::request_keyframe() {
    int ctl = local_socket(SOCK_DGRAM, CAM_CONTROL_SOCK);
    if (ctl >= 0) { send(ctl, "keyframe", 8, MSG_NOSIGNAL); close(ctl); }
}

size_t CamStream::total_viewers() const { return viewers_.size() + (webrtc_ ? webrtc_->size() : 0); }

bool CamStream::has_viewer() const { return !viewers_.empty() || (webrtc_ && webrtc_->has_connected_peer()); }

void CamStream::on_webrtc_change() {
    if (!has_viewer()) close_source();
    else if (fd_ < 0 && !evtimer_pending(retry_, nullptr)) open_source();
}

void CamStream::detach(evhttp_connection* conn) {
    auto it = std::find_if(viewers_.begin(), viewers_.end(), [conn](const Viewer& v) { return v.conn == conn; });
    if (it == viewers_.end()) return;
    if (!evhttp_request_get_connection(it->req)) evhttp_request_free(it->req);
    viewers_.erase(it);
    if (!has_viewer()) close_source();
}

void CamStream::open_source() {
    fd_ = local_socket(SOCK_SEQPACKET, CAM_STREAM_SOCK);
    if (fd_ < 0) { evtimer_add(retry_, &second); return; }
    read_ = event_new(base_, fd_, EV_READ | EV_PERSIST, [](int, short, void* arg) {
        static_cast<CamStream*>(arg)->read_source();
    }, this);
    event_add(read_, nullptr);
}

void CamStream::close_source() {
    evtimer_del(retry_);
    if (read_) event_free(read_);
    if (fd_ >= 0) close(fd_);
    if (ring_) munmap(ring_, CAM_RING_BYTES);
    read_ = nullptr; fd_ = -1; ring_ = nullptr;
    last_seq_ = 0;
    wait_keyframe_ = true;
    init_segment_.clear(); vps_.clear(); sps_.clear(); pps_.clear();
}

bool CamStream::map_ring() {
    CamStreamInit info{};
    iovec io{&info, sizeof(info)};
    alignas(cmsghdr) char control[CMSG_SPACE(sizeof(int))]{};
    msghdr msg{};
    msg.msg_iov = &io; msg.msg_iovlen = 1;
    msg.msg_control = control; msg.msg_controllen = sizeof(control);
    auto n = recvmsg(fd_, &msg, MSG_CMSG_CLOEXEC);
    if (n < 0) return errno == EAGAIN || errno == EINTR;
    auto* c = CMSG_FIRSTHDR(&msg);
    if (!c || c->cmsg_level != SOL_SOCKET || c->cmsg_type != SCM_RIGHTS) return false;
    auto* fds = reinterpret_cast<int*>(CMSG_DATA(c));
    auto count = (c->cmsg_len - CMSG_LEN(0)) / sizeof(int);
    struct stat st{};
    if (count == 1 && !(msg.msg_flags & (MSG_CTRUNC | MSG_TRUNC)) && n == sizeof(info) &&
        info.magic == CamStreamInit{}.magic && info.version == CamStreamInit{}.version && info.slot_count == CAM_RING_SLOTS &&
        info.slot_size == CAM_RING_SLOT_SIZE && fstat(fds[0], &st) == 0 && st.st_size >= off_t(CAM_RING_BYTES)) {
        auto* ptr = mmap(nullptr, CAM_RING_BYTES, PROT_READ, MAP_SHARED, fds[0], 0);
        if (ptr != MAP_FAILED) ring_ = static_cast<uint8_t*>(ptr);
    }
    for (size_t i = 0; i < count; ++i) close(fds[i]);
    return ring_ != nullptr;
}

bool CamStream::read_frames() {
    for (int i = 0; i < 8 && fd_ >= 0; ++i) {
        CamFrameDesc d{};
        auto n = recv(fd_, &d, sizeof(d), MSG_TRUNC);
        if (n < 0) return errno == EAGAIN || errno == EINTR;
        if (n != sizeof(d)) return false;
        if (d.slot >= CAM_RING_SLOTS || d.offset != d.slot * CAM_RING_SLOT_SIZE ||
            !d.size || d.size > CAM_RING_SLOT_SIZE) continue;
        payload_.resize(d.size);
        const bool current = cam_copy_slot(ring_, d, payload_.data());
        if (!current || d.seq != last_seq_ + 1) {
            if (!wait_keyframe_ && !(d.flags & CAM_FRAME_MJPEG)) request_keyframe();
            wait_keyframe_ = true;
        }
        if (!current || (wait_keyframe_ && !(d.flags & (CAM_FRAME_KEYFRAME | CAM_FRAME_MJPEG)))) continue;
        wait_keyframe_ = false;
        frame(d);
        last_seq_ = d.seq;
    }
    return true;
}

void CamStream::read_source() {
    if (ring_ ? read_frames() : map_ring()) return;
    if (webrtc_) webrtc_->on_source_closed();
    // A restarted daemon can reuse the previous generation number.
    close_source();
    for (auto& v : viewers_) {
        if (!v.started) continue;
        evhttp_connection_set_closecb(v.conn, nullptr, nullptr);
        evhttp_send_reply_end(v.req);
    }
    viewers_.remove_if([](const Viewer& v) { return v.started; });
    if (has_viewer()) evtimer_add(retry_, &second);
}

void CamStream::frame(const CamFrameDesc& d) {
    const uint8_t* p = payload_.data();
    if (webrtc_ && webrtc_->size()) webrtc_->on_frame(d, p);
    bool jpeg = d.flags & CAM_FRAME_MJPEG, h265 = d.flags & CAM_FRAME_H265, idr = false;
    unsigned codec = d.flags & (CAM_FRAME_MJPEG | CAM_FRAME_H265);
    bool switched = generation_ != d.generation || codec_ != codec;
    if (switched) { init_segment_.clear(); vps_.clear(); sps_.clear(); pps_.clear(); }
    generation_ = d.generation; codec_ = codec;
    if (viewers_.empty()) return;
    if (!jpeg) {
        sample_.clear();
        AnnexB units{p, p + d.size};
        const uint8_t* nal;
        size_t len;
        while (units.next(nal, len)) {
            if (h265 && len < 2) continue;
            int type = h265 ? (nal[0] >> 1) & 63 : nal[0] & 31;
            if (h265 ? type <= 31 : type == 1 || type == 5) {
                idr |= h265 ? type >= 19 && type <= 21 : type == 5;
                u32(sample_, len);
                sample_.insert(sample_.end(), nal, nal + len);
            } else if (len <= 65535 && (h265 ? type >= 32 && type <= 34 : type == 7 || type == 8)) {
                auto& bytes = type == 32 ? vps_ : type == 7 || type == 33 ? sps_ : pps_;
                if (!std::equal(bytes.begin(), bytes.end(), nal, nal + len)) {
                    bytes.assign(nal, nal + len); init_segment_.clear();
                }
            }
        }
        if (init_segment_.empty() && sps_.size() >= 4 && !pps_.empty() && (!h265 || !vps_.empty())) {
            init(init_segment_, d, vps_, sps_, pps_);
            for (auto& v : viewers_) { v.sent_init = false; v.need_keyframe = true; }
        }
    }
    for (auto it = viewers_.begin(); it != viewers_.end();) {
        auto current = it++;
        auto& v = *current;
        if (v.mjpeg != jpeg || (v.started && switched)) {
            evhttp_connection_set_closecb(v.conn, nullptr, nullptr);
            evhttp_send_reply_end(v.req);
            viewers_.erase(current);
            continue;
        }
        v.started = true;
        if (evbuffer_get_length(bufferevent_get_output(evhttp_connection_get_bufferevent(v.conn))) >= 262144) {
            v.need_keyframe = true; continue;
        }
        if (jpeg) {
            evbuffer_add_printf(chunk_, "--frame\r\nContent-Type: image/jpeg\r\nContent-Length: %u\r\n\r\n", d.size);
            evbuffer_add(chunk_, p, d.size); evbuffer_add(chunk_, "\r\n", 2);
        } else {
            if (d.seq != last_seq_ + 1) v.need_keyframe = true;
            if (sample_.empty()) continue;
            if (v.need_keyframe && (!idr || !(d.flags & CAM_FRAME_KEYFRAME) || init_segment_.empty())) continue;
            if (!v.sent_init) {
                evbuffer_add(chunk_, init_segment_.data(), init_segment_.size());
                v.sent_init = true;
            }
            if (!v.seq) v.base_pts_ns = d.pts_ns;
            v.need_keyframe = false;
            uint64_t ticks = d.pts_ns > v.base_pts_ns ? (d.pts_ns - v.base_pts_ns) * 9 / 100000 : 0;
            if (v.seq && ticks <= v.last_ticks) ticks = v.last_ticks + 1;
            // Use contiguous decode times, including after a skipped GOP.
            uint32_t dur = v.seq ? std::clamp<uint64_t>(ticks - v.last_ticks, 1500, 90000) : 3000;
            fragment(header_, ++v.seq, v.next_dts, dur, sample_.size(), idr);
            v.next_dts += dur; v.last_ticks = ticks;
            evbuffer_add(chunk_, header_.data(), header_.size()); evbuffer_add(chunk_, sample_.data(), sample_.size());
        }
        evhttp_send_reply_chunk(v.req, chunk_);
    }
    if (!has_viewer()) close_source();
}
