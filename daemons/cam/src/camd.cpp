#include "cam.hpp"
#include <microduck/ipc/cam_ipc.hpp>
#include <microduck/ipc/unix_address.hpp>
#include "mpp_enc.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <deque>
#include <fcntl.h>
#include <fstream>
#include <iostream>
#include <poll.h>
#include <sstream>
#include <stdexcept>
#include <sys/mman.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <vector>

namespace {
constexpr int64_t second = 1000000000;
// Leave time for the capture and encoder shutdown within the two-second idle budget.
constexpr int64_t idle_grace_ns = 1900 * (second / 1000);
constexpr char ok[] = R"({"ok":true})";
constexpr char invalid[] = R"({"ok":false,"error":"arguments"})";

int64_t now_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

void check(bool success, const char* op) {
    if (!success) throw std::runtime_error(std::string(op) + ": " + std::strerror(errno));
}

int endpoint(int type, const char* path) {
    sockaddr_un addr{};
    check(unix_address(addr, path), path);
    int fd = socket(AF_UNIX, type | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    check(fd >= 0, path);
    unlink(path);
    check(bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0, path);
    if (type == SOCK_SEQPACKET) check(listen(fd, 16) == 0, path);
    return fd;
}

void publish(std::vector<int>& clients, const void* data, size_t size) {
    clients.erase(std::remove_if(clients.begin(), clients.end(), [&](int fd) {
        if (send(fd, data, size, MSG_DONTWAIT) == ssize_t(size)) return false;
        close(fd);
        return true;
    }), clients.end());
}

bool handshake(int fd, int ring) {
    CamStreamInit init{};
    iovec io{&init, sizeof(init)};
    alignas(cmsghdr) char rights[CMSG_SPACE(sizeof(int))]{};
    msghdr msg{};
    msg.msg_iov = &io;
    msg.msg_iovlen = 1;
    msg.msg_control = rights;
    msg.msg_controllen = sizeof(rights);
    auto* header = CMSG_FIRSTHDR(&msg);
    header->cmsg_level = SOL_SOCKET;
    header->cmsg_type = SCM_RIGHTS;
    header->cmsg_len = CMSG_LEN(sizeof(int));
    std::memcpy(CMSG_DATA(header), &ring, sizeof(ring));
    return sendmsg(fd, &msg, MSG_DONTWAIT) == sizeof(init);
}

const char* codec_name(CamCodec codec) {
    if (codec == CamCodec::H264) return "h264";
    return codec == CamCodec::H265 ? "h265" : "mjpeg";
}

void load(MppEncConfig& config) {
    std::ifstream in(CAM_CONFIG);
    if (!in && errno == ENOENT) return;
    check(in.is_open(), CAM_CONFIG);
    std::string item;
    while (in >> item)
        if (!setting(config, item)) throw std::runtime_error("cam.conf: invalid setting " + item);
    if (!in.eof() || in.bad()) throw std::runtime_error("cam.conf: read failed");
}

bool save(const MppEncConfig& c) {
    const std::string tmp = std::string(CAM_CONFIG) + ".tmp";
    FILE* out = std::fopen(tmp.c_str(), "w");
    if (!out) return false;
    bool saved = std::fprintf(out, "width=%u\nheight=%u\nfps=%u\ncodec=%s\nbitrate_kbps=%u\n"
                              "quality=%u\ngop=%u\nhflip=%d\nvflip=%d\n", c.width, c.height,
                              c.fps, codec_name(c.codec), c.bitrate_kbps, c.quality, c.gop,
                              c.hflip, c.vflip) > 0 && std::fflush(out) == 0 && fsync(fileno(out)) == 0;
    if (std::fclose(out) == 0 && saved && rename(tmp.c_str(), CAM_CONFIG) == 0) return true;
    unlink(tmp.c_str());
    return false;
}

class CameraService {
public:
    void run(int signals);
private:
    bool start();
    void stop();
    bool failed(const char* op);
    void capture();
    void subscribe();
    void control();
    std::string execute(const std::string& command);
    std::string status();
    void trim(int64_t now);

    Cam cam_;
    MppEnc enc_;
    MppEncConfig config_{1920, 1080, 0, 0, 30, 2000, 75, 30, CamCodec::H264, false, false};
    int states_ = endpoint(SOCK_SEQPACKET, CAM_STATE_SOCK);
    int control_ = endpoint(SOCK_DGRAM, CAM_CONTROL_SOCK);
    int streams_ = endpoint(SOCK_SEQPACKET, CAM_STREAM_SOCK);
    int warm_ = endpoint(SOCK_SEQPACKET, CAM_WARM_SOCK);
    int ring_ = -1;
    uint8_t* data_{};
    std::vector<int> watchers_, viewers_, warmers_;
    std::string state_ = "idle", error_ = "-";
    bool changed_ = true;
    uint32_t generation_ = 1;
    uint64_t seq_ = 0, dropped_ = 0;
    int64_t idle_at_ = 0, next_encode_ = 0, last_frame_ = 0;
    struct Sample { int64_t time; uint32_t bytes; };
    std::deque<Sample> window_;
};

void CameraService::stop() {
    enc_.close();
    cam_.close();
    window_.clear();
    next_encode_ = last_frame_ = idle_at_ = 0;
    state_ = "idle";
    error_ = "-";
    changed_ = true;
}

bool CameraService::failed(const char* op) {
    const int code = errno;
    stop();
    state_ = code == ENOENT || code == ENODEV ? "offline" : "error";
    error_ = std::string(op) + ": " + std::strerror(code);
    std::cerr << "camd: " << error_ << '\n';
    for (int fd : viewers_) close(fd);
    viewers_.clear();
    for (int fd : warmers_) close(fd);
    warmers_.clear();
    return false;
}

bool CameraService::start() {
    if (!cam_.open()) return failed("open");
    if (!cam_.configure({config_.width, config_.height})) return failed("configure");
    const auto& active = cam_.active_config();
    auto c = config_;
    c.width = active.width;
    c.height = active.height;
    c.hor_stride = active.hor_stride;
    c.ver_stride = active.ver_stride;
    if (!enc_.open(c)) return failed("MPP open");
    for (unsigned i = 0; i < cam_.buffer_count(); ++i) {
        const auto& b = cam_.buffer(i);
        if (!enc_.import_dmabuf(i, b.dmabuf_fd, b.size)) return failed("MPP import");
    }
    if (!cam_.start()) return failed("stream on");
    state_ = "warming";
    error_ = "-";
    changed_ = true;
    return true;
}

void CameraService::subscribe() {
    int fd = accept4(streams_, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
    if (fd < 0) return;
    constexpr int bytes = 16384;
    if (viewers_.size() >= 16 || setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &bytes, sizeof(bytes)) < 0) {
        close(fd);
        return;
    }
    bool ready = cam_.native_handle() < 0 ? start() : enc_.request_keyframe();
    if (ready && handshake(fd, ring_)) {
        viewers_.push_back(fd);
        idle_at_ = 0;
        changed_ = true;
    } else close(fd);
}

void CameraService::trim(int64_t now) {
    while (!window_.empty() && window_.front().time <= now - second) window_.pop_front();
}

void CameraService::capture() {
    CamFrame frame;
    if (!cam_.grab(frame, 0)) {
        if (errno != EAGAIN && errno != EINTR) failed("grab");
        return;
    }
    const auto now = now_ns();
    if (!frame.damaged && state_ == "warming") {
        state_ = "ready";
        changed_ = true;
    }
    if (frame.damaged || viewers_.empty() || (config_.fps < 30 && now < next_encode_)) {
        if (frame.damaged) ++dropped_;
        if (!cam_.release(frame)) failed("release");
        return;
    }
    if (config_.fps < 30) {
        const auto period = second / config_.fps;
        if (!next_encode_) next_encode_ = now;
        next_encode_ += ((now - next_encode_) / period + 1) * period;
    }
    const uint32_t slot = seq_ % CAM_RING_SLOTS, offset = slot * CAM_RING_SLOT_SIZE;
    size_t size{};
    bool key{};
    cam_begin_slot(data_, slot);
    const bool encoded = enc_.encode(frame.index, frame.pts_ns, data_ + offset, CAM_RING_SLOT_SIZE,
                                     size, key);
    if (!encoded) {
        ++dropped_;
        if (errno != EMSGSIZE) { failed("encode"); return; }
    }
    if (!cam_.release(frame)) { failed("release"); return; }
    if (!encoded) {
        if (!enc_.request_keyframe()) failed("keyframe");
        return;
    }
    uint32_t flags = key ? uint32_t(CAM_FRAME_KEYFRAME) : 0;
    if (config_.codec == CamCodec::H265) flags |= CAM_FRAME_H265;
    if (config_.codec == CamCodec::Mjpeg) flags |= CAM_FRAME_MJPEG;
    const auto& c = cam_.active_config();
    CamFrameDesc desc{++seq_, frame.pts_ns, slot, offset, uint32_t(size), flags,
                      uint16_t(c.width), uint16_t(c.height), generation_};
    cam_publish_slot(data_, slot, desc.seq);
    last_frame_ = now_ns();
    trim(last_frame_);
    window_.push_back({last_frame_, desc.size});
    publish(viewers_, &desc, sizeof(desc));
}

std::string CameraService::status() {
    const auto now = now_ns();
    trim(now);
    uint64_t bytes = 0;
    for (auto sample : window_) bytes += sample.bytes;
    const bool running = cam_.native_handle() >= 0;
    const auto& c = config_;
    std::ostringstream out;
    const bool streaming = running && !viewers_.empty();
    out << std::boolalpha << "{\"online\":" << (state_ == "idle" || running)
        << ",\"capturing\":" << running << ",\"warmers\":" << warmers_.size()
        << ",\"streaming\":" << streaming << ",\"state\":\"" << (streaming && state_ == "ready" ? "streaming" : state_)
        << "\",\"error\":\"" << error_
        << R"(","device":"/dev/video-camera0","sensor":"IMX219")"
        << ",\"width\":" << (running ? cam_.active_config().width : c.width)
        << ",\"height\":" << (running ? cam_.active_config().height : c.height)
        << ",\"fps\":" << c.fps << ",\"codec\":\"" << codec_name(c.codec)
        << "\",\"bitrate_kbps\":" << c.bitrate_kbps << ",\"quality\":" << c.quality
        << ",\"gop\":" << c.gop << ",\"hflip\":" << c.hflip << ",\"vflip\":" << c.vflip
        << ",\"actual_fps\":" << window_.size() << ",\"actual_kbps\":" << bytes * 8 / 1000.0
        << ",\"frame_seq\":" << seq_ << ",\"dropped\":" << dropped_ << ",\"viewers\":" << viewers_.size()
        << ",\"generation\":" << generation_ << ",\"age_ms\":" << (last_frame_ ? (now - last_frame_) / 1000000 : -1)
        << R"(,"presets":["1920x1080","1280x720","800x600","640x480","640x360"]})";
    return out.str();
}

std::string CameraService::execute(const std::string& command) {
    if (command == "keyframe") return cam_.native_handle() < 0 || enc_.request_keyframe()
        ? ok : R"({"ok":false,"error":"keyframe"})";
    if (command == "save") return save(config_) ? ok : R"({"ok":false,"error":"save"})";
    if (command != "status") {
        std::istringstream in(command);
        std::string op, item;
        if (!(in >> op >> item) || op != "set") return invalid;
        auto next = config_;
        do { if (!setting(next, item)) return invalid; } while (in >> item);
        const bool running = cam_.native_handle() >= 0;
        const auto deadline = idle_at_;
        stop();
        config_ = next;
        ++generation_;
        if (running && !start()) return "{\"ok\":false,\"error\":\"" + error_ + "\"}";
        idle_at_ = deadline;
    }
    return "{\"ok\":true,\"status\":" + status() + "}";
}

void CameraService::control() {
    char buf[512];
    sockaddr_un peer{};
    socklen_t len = sizeof(peer);
    auto addr = reinterpret_cast<sockaddr*>(&peer);
    auto n = recvfrom(control_, buf, sizeof(buf), MSG_TRUNC, addr, &len);
    if (n < 0 || len <= offsetof(sockaddr_un, sun_path)) return;
    auto reply = n <= ssize_t(sizeof(buf)) ? execute({buf, size_t(n)}) : invalid;
    sendto(control_, reply.data(), reply.size(), MSG_DONTWAIT, addr, len);
}

void CameraService::run(int signals) {
    load(config_);
    ring_ = memfd_create("cam", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    check(ring_ >= 0 && ftruncate(ring_, CAM_RING_BYTES) == 0, "memfd");
    data_ = static_cast<uint8_t*>(mmap(nullptr, CAM_RING_BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, ring_, 0));
    check(data_ != MAP_FAILED, "mmap");
    check(fcntl(ring_, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_FUTURE_WRITE | F_SEAL_SEAL) == 0, "seal");
    int64_t next_state = 0;
    std::vector<pollfd> fds;
    for (;;) {
        fds.assign({{signals, POLLIN, 0}, {states_, POLLIN, 0}, {streams_, POLLIN, 0},
                    {control_, POLLIN, 0}, {cam_.native_handle(), POLLIN, 0}, {warm_, POLLIN, 0}});
        const auto client_start = fds.size();
        for (auto* clients : {&watchers_, &viewers_, &warmers_})
            for (int fd : *clients) fds.push_back({fd, POLLIN, 0});
        int64_t deadline = idle_at_;
        if (!watchers_.empty() && (!deadline || next_state < deadline)) deadline = next_state;
        int timeout = deadline ? std::max<int64_t>(0, (deadline - now_ns() + 999999) / 1000000) : -1;
        if (poll(fds.data(), fds.size(), timeout) < 0) {
            if (errno == EINTR) continue;
            check(false, "poll");
        }
        if (fds[0].revents) break;
        const auto count = viewers_.size();
        const auto warm_count = warmers_.size();
        size_t i = client_start;
        for (auto* clients : {&watchers_, &viewers_, &warmers_}) {
            clients->erase(std::remove_if(clients->begin(), clients->end(), [&](int fd) {
                if (!fds[i++].revents) return false;
                close(fd);
                return true;
            }), clients->end());
        }
        if (fds[4].revents & (POLLERR | POLLHUP | POLLNVAL)) { errno = EIO; failed("camera poll"); }
        else if (fds[4].revents & POLLIN) capture();
        if (fds[3].revents & POLLIN) control();
        if (fds[2].revents & POLLIN) subscribe();
        if (fds[5].revents & POLLIN) {
            // A warm connection owns capture only. No memfd, encoded frames or viewer slot.
            const int fd = accept4(warm_, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
            if (fd >= 0) {
                if (warmers_.size() < 16 && (cam_.native_handle() >= 0 || start())) {
                    warmers_.push_back(fd);
                    idle_at_ = 0;
                } else close(fd);
            }
        }
        if (fds[1].revents & POLLIN) {
            int fd = accept4(states_, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
            if (fd >= 0) {
                constexpr int bytes = 16384;
                if (watchers_.size() < 16 && setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &bytes, sizeof(bytes)) == 0) {
                    watchers_.push_back(fd);
                    changed_ = true;
                } else close(fd);
            }
        }
        const auto now = now_ns();
        if (cam_.native_handle() >= 0 && viewers_.empty() && warmers_.empty()) {
            if (!idle_at_) idle_at_ = now + idle_grace_ns;
            if (now >= idle_at_) stop();
        }
        if (!watchers_.empty() && (changed_ || count != viewers_.size() || warm_count != warmers_.size() ||
                                  now >= next_state)) {
            auto json = status();
            publish(watchers_, json.data(), json.size());
            next_state = now + second / 2;
        }
        changed_ = false;
    }
    stop();
    munmap(data_, CAM_RING_BYTES);
    close(ring_);
}
} // namespace

int main() {
    try {
        signal(SIGPIPE, SIG_IGN);
        sigset_t mask;
        sigemptyset(&mask);
        sigaddset(&mask, SIGTERM);
        sigaddset(&mask, SIGINT);
        check(sigprocmask(SIG_BLOCK, &mask, nullptr) == 0, "sigprocmask");
        int fd = signalfd(-1, &mask, SFD_CLOEXEC);
        check(fd >= 0, "signalfd");
        CameraService service;
        service.run(fd);
        close(fd);
    } catch (const std::exception& error) {
        std::cerr << "camd: " << error.what() << '\n';
        return 1;
    }
}
