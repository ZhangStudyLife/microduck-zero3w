#include "cam_webrtc.hpp"
#include <arpa/inet.h>
#include <openssl/ec.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <openssl/err.h>
#include <srtp2/srtp.h>
#include <json-c/json.h>
#include <zlib.h>
#include <unistd.h>
#include <algorithm>
#include <chrono>
#include <cstring>
#include <sstream>
#include <stdexcept>
#include <strings.h>

namespace {
using Clock = std::chrono::steady_clock;
constexpr timeval second{1,0};
uint16_t word(const uint8_t* p) { return (p[0] << 8) | p[1]; }
void put16(uint8_t* p, unsigned v) { p[0] = v >> 8; p[1] = v; }
void put32(uint8_t* p, uint32_t v) { put16(p, v >> 16); put16(p + 2, v); }
std::string hex(const uint8_t* p, unsigned n, bool colon) {
    constexpr char digits[] = "0123456789ABCDEF";
    std::string out;
    for (unsigned i = 0; i < n; ++i) {
        if (i && colon) out += ':';
        out += digits[p[i] >> 4]; out += digits[p[i] & 15];
    }
    return out;
}
std::string fingerprint(X509* cert) {
    uint8_t digest[EVP_MAX_MD_SIZE]; unsigned len;
    return cert && X509_digest(cert, EVP_sha256(), digest, &len) ? hex(digest, len, true) : "";
}
struct Format {
    int pt = -1;
    std::string mid = "0", params, fingerprint;
};
Format negotiate(std::string_view sdp, bool hevc) {
    Format selected;
    bool session = true, video = false, matched[128]{};
    std::string fmtp[128], line;
    std::vector<int> offered;
    std::istringstream lines{std::string(sdp)};
    while (std::getline(lines, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.compare(0, 2, "m=") == 0) {
            if (video) break;
            session = false;
            video = line.compare(0, 8, "m=video ") == 0;
            if (video) {
                std::istringstream media(line.substr(8)); std::string port, proto;
                media >> port >> proto;
                for (int pt; media >> pt;) if (pt >= 0 && pt < 128) offered.push_back(pt);
            }
        }
        if ((session || video) && line.compare(0, 22, "a=fingerprint:sha-256 ") == 0)
            selected.fingerprint = line.substr(22);
        if (!video) continue;
        if (!line.compare(0, 6, "a=mid:")) selected.mid = line.substr(6);
        bool map = !line.compare(0, 9, "a=rtpmap:");
        if (!map && line.compare(0, 7, "a=fmtp:")) continue;
        std::istringstream attr(line.substr(map ? 9 : 7));
        int pt; std::string value;
        if (!(attr >> pt) || pt < 0 || pt >= 128 || !std::getline(attr >> std::ws, value)) continue;
        if (map) matched[pt] = !strcasecmp(value.c_str(), hevc ? "H265/90000" : "H264/90000");
        else fmtp[pt] = value;
    }
    for (int pt : offered) {
        if (!matched[pt]) continue;
        std::istringstream parameters(fmtp[pt]);
        std::string parameter;
        bool mode1 = false, main = false;
        while (std::getline(parameters, parameter, ';')) {
            parameter.erase(0, parameter.find_first_not_of(" \t"));
            parameter.erase(parameter.find_last_not_of(" \t") + 1);
            mode1 |= parameter == "packetization-mode=1";
            main |= !strncasecmp(parameter.c_str(), "profile-level-id=4d", 19);
        }
        if (!hevc && !mode1) continue;
        if (selected.pt < 0 || main) { selected.pt = pt; selected.params = fmtp[pt]; }
        if (hevc || main) break;
    }
    return selected;
}
bool binding(uint8_t* buf, int n, const std::string& pwd, sockaddr_in from, int fd) {
    if (n < 20 || word(buf) != 1 || word(buf+2) != n-20 || memcmp(buf+4, "\x21\x12\xa4\x42", 4) != 0) return false;
    for (int i = 20; i+4 <= n;) {
        int len = word(buf+i+2);
        if (i+4+len > n) break;
        if (word(buf+i) == 8 && len == 20) {
            uint8_t mac[20], reply[64]{};
            put16(buf+2, i+4);
            if (!HMAC(EVP_sha1(), pwd.data(), pwd.size(), buf, i, mac, nullptr) ||
                CRYPTO_memcmp(mac, buf+i+4, 20)) break;
            memcpy(reply, buf, 20); put16(reply, 0x101); put16(reply+2, 36);
            put16(reply+20, 0x20); put16(reply+22, 8); reply[25] = 1;
            put16(reply+26, ntohs(from.sin_port) ^ 0x2112);
            put32(reply+28, ntohl(from.sin_addr.s_addr) ^ 0x2112a442);
            put16(reply+32, 8); put16(reply+34, 20);
            if (!HMAC(EVP_sha1(), pwd.data(), pwd.size(), reply, 32, reply+36, nullptr)) break;
            put16(reply+2, 44); put16(reply+56, 0x8028); put16(reply+58, 4);
            put32(reply+60, crc32(0, reply, 56) ^ 0x5354554e);
            sendto(fd, reply, sizeof(reply), 0, reinterpret_cast<sockaddr*>(&from), sizeof(from));
            return true;
        }
        i += 4 + ((len+3) & ~3);
    }
    return false;
}
bool make_srtp(srtp_t& ctx, bool outbound, const uint8_t* km) {
    uint8_t key[30];
    memcpy(key, km + (outbound ? 16 : 0), 16); memcpy(key+16, km + (outbound ? 46 : 32), 14);
    srtp_policy_t policy{};
    srtp_crypto_policy_set_aes_cm_128_hmac_sha1_80(&policy.rtp);
    policy.rtcp = policy.rtp; policy.key = key;
    policy.ssrc.type = outbound ? ssrc_any_outbound : ssrc_any_inbound;
    return srtp_create(&ctx, &policy) == srtp_err_status_ok;
}
} // namespace

struct CamWebRtc::Peer {
    CamWebRtc& rtc;
    int fd = -1, pt = 0;
    event* read = nullptr;
    sockaddr_in remote{};
    SSL* ssl = nullptr;
    srtp_t out = nullptr, in = nullptr;
    uint32_t ssrc = 0, generation = 0;
    uint16_t seq = 0;
    uint64_t base_pts = 0;
    bool hevc = false, started = false, dtls_done = false;
    std::string pwd, expected_fp, session, page;
    Clock::time_point last_seen = Clock::now();
    explicit Peer(CamWebRtc& owner) : rtc(owner) {}
    ~Peer() {
        if (read) event_free(read);
        if (dtls_done) { SSL_shutdown(ssl); flush(); }
        SSL_free(ssl);
        if (in) srtp_dealloc(in);
        if (out) srtp_dealloc(out);
        if (fd >= 0) close(fd);
    }
    void send(const uint8_t* data, int n) {
        sendto(fd, data, n, 0, reinterpret_cast<sockaddr*>(&remote), sizeof(remote));
    }
    void flush() {
        // Each DTLS record can travel in its own datagram; a memory BIO coalesces flights.
        BIO* bio = SSL_get_wbio(ssl);
        char* raw;
        long n = BIO_get_mem_data(bio, &raw);
        auto p = reinterpret_cast<uint8_t*>(raw);
        while (n >= 13) {
            int record = 13 + word(p+11);
            if (record > n) break;
            send(p, record); p += record; n -= record;
        }
        BIO_reset(bio);
    }
    bool receive() {
        alignas(4) uint8_t buf[65536]; sockaddr_in from{}; socklen_t length = sizeof(from);
        int n = recvfrom(fd, buf, sizeof(buf), 0, reinterpret_cast<sockaddr*>(&from), &length);
        if (n <= 0) return true;
        if (buf[0] < 2 && binding(buf, n, pwd, from, fd)) {
            remote = from; last_seen = Clock::now(); return true;
        }
        if (remote.sin_port != from.sin_port || remote.sin_addr.s_addr != from.sin_addr.s_addr) return true;
        if (buf[0] >= 20 && buf[0] <= 63) {
            last_seen = Clock::now();
            ERR_clear_error();
            BIO_write(SSL_get_rbio(ssl), buf, n);
            int rc = dtls_done ? SSL_read(ssl, buf, sizeof(buf)) : SSL_do_handshake(ssl);
            int err = SSL_get_error(ssl, rc);
            flush();
            if (rc <= 0 && err != SSL_ERROR_WANT_READ && err != SSL_ERROR_WANT_WRITE) return false;
            if (!dtls_done && SSL_is_init_finished(ssl)) {
                uint8_t km[60];
                auto fp = fingerprint(SSL_get0_peer_certificate(ssl));
                if (fp.empty() || strcasecmp(fp.c_str(), expected_fp.c_str()) != 0 ||
                    !SSL_get_selected_srtp_profile(ssl) ||
                    !SSL_export_keying_material(ssl, km, 60, "EXTRACTOR-dtls_srtp", 19, nullptr, 0, 0) ||
                    !make_srtp(out, true, km) || !make_srtp(in, false, km)) return false;
                dtls_done = true;
                rtc.stream_.on_webrtc_change();
                rtc.stream_.request_keyframe();
            }
            return !(SSL_get_shutdown(ssl) & SSL_RECEIVED_SHUTDOWN);
        }
        if (buf[0] >= 128 && buf[0] <= 191 && in && srtp_unprotect_rtcp(in, buf, &n) == srtp_err_status_ok) {
            last_seen = Clock::now();
            for (int i = 0; i+4 <= n;) {
                int size = (word(buf+i+2)+1)*4, fmt = buf[i]&31;
                if (i+size > n) break;
                if (buf[i+1] == 206 && (fmt == 1 || fmt == 4)) { rtc.stream_.request_keyframe(); break; }
                i += size;
            }
        }
        return true;
    }
    void nal(const uint8_t* data, size_t len, uint32_t ts, bool marker) {
        alignas(4) uint8_t pkt[12+1200+16];
        pkt[0] = 0x80; put32(pkt+4, ts); put32(pkt+8, ssrc);
        bool fu = len > 1200;
        size_t start = fu ? (hevc ? 2 : 1) : 0;
        for (size_t pos = start; pos < len;) {
            int hdr = fu ? (hevc ? 3 : 2) : 0;
            size_t chunk = std::min(len-pos, size_t(1200-hdr));
            bool last = pos+chunk == len;
            if (fu) {
                pkt[12] = hevc ? (data[0]&0x81) | (49<<1) : (data[0]&0xe0) | 28;
                if (hevc) pkt[13] = data[1];
                pkt[11+hdr] = (pos == start ? 128 : 0) | (last ? 64 : 0) |
                              (hevc ? (data[0]>>1)&63 : data[0]&31);
            }
            pkt[1] = pt | (last && marker ? 128 : 0); put16(pkt+2, seq++);
            memcpy(pkt+12+hdr, data+pos, chunk); pos += chunk;
            int n = 12+hdr+chunk;
            if (srtp_protect(out, pkt, &n) == srtp_err_status_ok) send(pkt, n);
        }
    }
};

CamWebRtc::CamWebRtc(event_base* base, CamStream& stream)
    : base_(base), stream_(stream), ctx_(SSL_CTX_new(DTLS_server_method())) {
    EVP_PKEY* key = EVP_EC_gen("P-256");
    X509* cert = X509_new();
    bool ok = ctx_ && key && cert && X509_set_version(cert, 2) &&
        ASN1_INTEGER_set(X509_get_serialNumber(cert), 1) &&
        X509_gmtime_adj(X509_getm_notBefore(cert), -60) && X509_gmtime_adj(X509_getm_notAfter(cert), 31536000) &&
        X509_NAME_add_entry_by_txt(X509_get_subject_name(cert), "CN", MBSTRING_ASC,
                                   reinterpret_cast<const uint8_t*>("microduck"), -1, -1, 0) &&
        X509_set_issuer_name(cert, X509_get_subject_name(cert)) && X509_set_pubkey(cert, key) &&
        X509_sign(cert, key, EVP_sha256()) > 0 && SSL_CTX_use_certificate(ctx_, cert) &&
        SSL_CTX_use_PrivateKey(ctx_, key) && !SSL_CTX_set_tlsext_use_srtp(ctx_, "SRTP_AES128_CM_SHA1_80");
    fingerprint_ = fingerprint(cert); X509_free(cert); EVP_PKEY_free(key);
    if (!ok || fingerprint_.empty() || srtp_init() != srtp_err_status_ok)
        throw std::runtime_error("WebRTC DTLS-SRTP initialization failed");
    SSL_CTX_set_verify(ctx_, SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT,
                       [](int, X509_STORE_CTX*) { return 1; });
    timer_ = event_new(base_, -1, EV_PERSIST, [](int, short, void* arg) {
        auto& rtc = *static_cast<CamWebRtc*>(arg);
        for (auto it = rtc.peers_.begin(); it != rtc.peers_.end();) {
            auto& peer = *it++;
            if (Clock::now()-peer.last_seen > std::chrono::seconds(12)) rtc.drop(peer);
            else if (!peer.dtls_done && peer.remote.sin_port) { DTLSv1_handle_timeout(peer.ssl); peer.flush(); }
        }
    }, this);
    if (!timer_) throw std::runtime_error("WebRTC timer allocation failed");
}
CamWebRtc::~CamWebRtc() {
    stream_.set_webrtc(nullptr); peers_.clear(); event_free(timer_); SSL_CTX_free(ctx_); srtp_shutdown();
}
size_t CamWebRtc::size() const { return peers_.size(); }
bool CamWebRtc::has_connected_peer() const {
    return std::any_of(peers_.begin(), peers_.end(), [](const Peer& peer) { return peer.dtls_done; });
}
void CamWebRtc::drop(Peer& peer) {
    peers_.remove_if([&](const Peer& p) { return &p == &peer; });
    if (peers_.empty()) event_del(timer_);
    stream_.on_webrtc_change();
}
void CamWebRtc::close_session(std::string_view session) {
    auto peer = std::find_if(peers_.begin(), peers_.end(), [&](const Peer& p) { return p.session == session; });
    if (peer != peers_.end()) drop(*peer);
}
void CamWebRtc::release(std::string_view page) {
    for (auto it = peers_.begin(); it != peers_.end();) {
        auto& peer = *it++;
        if (peer.page == page) drop(peer);
    }
}
std::string CamWebRtc::offer(std::string_view sdp, std::string_view ip, std::string_view codec, int& code,
                             std::string_view page) {
    code = 422;
    if (codec != "h264" && codec != "h265") return R"({"ok":false,"error":"webrtc_codec"})";
    if (stream_.total_viewers() >= 6) { code = 503; return R"({"ok":false,"error":"viewers"})"; }
    bool hevc = codec == "h265";
    auto fmt = negotiate(sdp, hevc);
    if (fmt.pt < 0) return hevc ? R"({"ok":false,"error":"browser_no_h265"})" : R"({"ok":false,"error":"webrtc_sdp"})";
    if (fmt.fingerprint.size() != 95 || fmt.mid.find_first_of(" \r\n\t") != std::string::npos)
        return R"({"ok":false,"error":"webrtc_sdp"})";
    auto& p = peers_.emplace_back(*this);
    auto failed = [&]() { peers_.pop_back(); code = 503; return R"({"ok":false,"error":"webrtc_setup"})"; };
    p.fd = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    sockaddr_in local{}; local.sin_family = AF_INET;
    socklen_t len = sizeof(local); int sndbuf = 262144;
    if (p.fd < 0 || inet_pton(AF_INET, std::string(ip).c_str(), &local.sin_addr) != 1 ||
        bind(p.fd, reinterpret_cast<sockaddr*>(&local), len) < 0 ||
        getsockname(p.fd, reinterpret_cast<sockaddr*>(&local), &len) < 0) return failed();
    setsockopt(p.fd, SOL_SOCKET, SO_SNDBUF, &sndbuf, sizeof(sndbuf));
    uint8_t random[38];
    if (RAND_bytes(random, sizeof(random)) != 1) return failed();
    auto ufrag = hex(random, 4, false); p.pwd = hex(random+4, 12, false);
    memcpy(&p.ssrc, random+16, 4); memcpy(&p.seq, random+20, 2);
    p.session = hex(random+22, 16, false);
    p.page = page;
    p.pt = fmt.pt; p.hevc = hevc; p.expected_fp = fmt.fingerprint;
    p.ssl = SSL_new(ctx_);
    auto* rbio = BIO_new(BIO_s_mem()); auto* wbio = BIO_new(BIO_s_mem());
    if (!p.ssl || !rbio || !wbio) { BIO_free(rbio); BIO_free(wbio); return failed(); }
    BIO_set_mem_eof_return(rbio, -1); BIO_set_mem_eof_return(wbio, -1);
    SSL_set_bio(p.ssl, rbio, wbio); SSL_set_accept_state(p.ssl);
    SSL_set_options(p.ssl, SSL_OP_NO_QUERY_MTU); SSL_set_mtu(p.ssl, 1200);
    p.read = event_new(base_, p.fd, EV_READ | EV_PERSIST, [](int, short, void* arg) {
        auto& peer = *static_cast<Peer*>(arg);
        if (!peer.receive()) peer.rtc.drop(peer);
    }, &p);
    if (!p.read || event_add(p.read, nullptr) || (size() == 1 && event_add(timer_, &second))) return failed();
    unsigned port = ntohs(local.sin_port);
    std::ostringstream answer;
    answer << "v=0\r\no=- " << p.ssrc << " 1 IN IP4 " << ip << "\r\ns=-\r\nt=0 0\r\na=ice-lite\r\na=group:BUNDLE "
           << fmt.mid << "\r\nm=video " << port << " UDP/TLS/RTP/SAVPF " << p.pt << "\r\nc=IN IP4 " << ip
           << "\r\na=rtcp-mux\r\na=mid:" << fmt.mid << "\r\na=sendonly\r\na=ice-ufrag:" << ufrag
           << "\r\na=ice-pwd:" << p.pwd << "\r\na=fingerprint:sha-256 " << fingerprint_
           << "\r\na=setup:passive\r\na=rtpmap:" << p.pt << (hevc ? " H265/90000\r\n" : " H264/90000\r\n");
    if (!fmt.params.empty()) answer << "a=fmtp:" << p.pt << ' ' << fmt.params << "\r\n";
    answer << "a=rtcp-fb:" << p.pt << " nack pli\r\na=ssrc:" << p.ssrc << " cname:microduck\r\na=candidate:1 1 udp 2130706431 "
           << ip << ' ' << port << " typ host\r\na=end-of-candidates\r\n";
    auto* json = json_object_new_object();
    json_object_object_add(json, "ok", json_object_new_boolean(true));
    json_object_object_add(json, "sdp", json_object_new_string(answer.str().c_str()));
    json_object_object_add(json, "session", json_object_new_string(p.session.c_str()));
    std::string result = json_object_to_json_string_ext(json, JSON_C_TO_STRING_PLAIN);
    json_object_put(json); code = 200; return result;
}
void CamWebRtc::on_source_closed() {
    for (auto it = peers_.begin(); it != peers_.end();) {
        auto& peer = *it++;
        if (peer.started) drop(peer);
    }
}
void CamWebRtc::on_frame(const CamFrameDesc& d, const uint8_t* payload) {
    bool hevc = d.flags & CAM_FRAME_H265, jpeg = d.flags & CAM_FRAME_MJPEG, idr = false;
    std::vector<std::pair<const uint8_t*, size_t>> nals;
    AnnexB units{payload, payload+d.size};
    const uint8_t* nal; size_t len;
    while (!jpeg && units.next(nal, len)) {
        if (hevc && len < 2) continue;
        int type = hevc ? (nal[0]>>1)&63 : nal[0]&31;
        if (hevc ? type > 34 : type != 1 && type != 5 && type != 7 && type != 8) continue;
        idr |= hevc ? type >= 19 && type <= 21 : type == 5;
        nals.emplace_back(nal, len);
    }
    for (auto it = peers_.begin(); it != peers_.end();) {
        auto& p = *it++;
        if (!p.dtls_done) continue;
        if (jpeg || p.hevc != hevc || (p.started && p.generation != d.generation)) { drop(p); continue; }
        if (!p.started) {
            if (!idr || !(d.flags & CAM_FRAME_KEYFRAME)) continue;
            p.started = true; p.generation = d.generation; p.base_pts = d.pts_ns;
        }
        uint32_t ts = (d.pts_ns-p.base_pts)*9/100000;
        for (auto& unit : nals) p.nal(unit.first, unit.second, ts, &unit == &nals.back());
    }
}
