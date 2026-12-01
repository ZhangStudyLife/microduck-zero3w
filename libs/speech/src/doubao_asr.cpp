#include <microduck/doubao_asr.hpp>
#include "audio_queue.hpp"
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <climits>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <future>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <netdb.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <strings.h>
#include <sys/eventfd.h>
#include <unistd.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <openssl/sha.h>
#include <openssl/ssl.h>
#include <zlib.h>

namespace {
using namespace std::chrono_literals;
using std::string;
constexpr char host[] = "openspeech.bytedance.com";
constexpr char config[] = R"({"user":{"uid":"microduck"},"audio":{"format":"pcm","codec":"raw","rate":16000,"bits":16,"channel":1},"request":{"model_name":"bigmodel","enable_itn":true,"enable_punc":true,"show_utterances":true,"end_window_size":800}})";
void require(bool ok, const char* why) { if (!ok) throw std::runtime_error(why); }
uint64_t number(const char* p, unsigned n) {
    uint64_t v = 0;
    while (n--) v = (v << 8) | static_cast<unsigned char>(*p++);
    return v;
}
void append_be(string& s, uint64_t v, int n) {
    while (n) s.push_back(static_cast<char>(v >> (8 * --n)));
}
string gzip(const void* data, size_t n, bool unpack = false) {
    z_stream z{};
    require(n <= UINT_MAX && (unpack ? inflateInit2(&z, 31) :
        deflateInit2(&z, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 31, 8, Z_DEFAULT_STRATEGY)) == Z_OK, "gzip init");
    auto end = unpack ? inflateEnd : deflateEnd;
    std::unique_ptr<z_stream, decltype(end)> cleanup(&z, end);
    z.next_in = const_cast<Bytef*>(static_cast<const Bytef*>(data)); z.avail_in = n;
    string out;
    int rc;
    do {
        unsigned char buf[8192];
        z.next_out = buf; z.avail_out = sizeof buf;
        rc = unpack ? inflate(&z, Z_NO_FLUSH) : deflate(&z, Z_FINISH);
        require(rc == Z_OK || rc == Z_STREAM_END, "invalid gzip");
        out.append(reinterpret_cast<char*>(buf), sizeof buf - z.avail_out);
    } while (rc != Z_STREAM_END);
    return out;
}
void random_bytes(unsigned char* p, int n) { require(RAND_bytes(p, n) == 1, "RAND_bytes"); }
string base64(const unsigned char* p, int n) {
    unsigned char buf[32];
    int len = EVP_EncodeBlock(buf, p, n);
    return string(reinterpret_cast<char*>(buf), len);
}
string uuid() {
    unsigned char b[16]; random_bytes(b, 16);
    b[6] = (b[6] & 15) | 64; b[8] = (b[8] & 63) | 128;
    string id;
    for (int i = 0; i < 16; ++i) {
        if (i == 4 || i == 6 || i == 8 || i == 10) id += '-';
        const char hex[] = "0123456789abcdef";
        id += hex[b[i] >> 4]; id += hex[b[i] & 15];
    }
    return id;
}
string frame(unsigned op, string payload) {
    unsigned char mask[4]; random_bytes(mask, 4);
    size_t n = payload.size();
    string s(1, static_cast<char>(0x80 | op));
    s += static_cast<char>(0x80 | (n < 126 ? n : n <= 65535 ? 126 : 127));
    if (n >= 126) append_be(s, n, n <= 65535 ? 2 : 8);
    s.append(reinterpret_cast<char*>(mask), 4);
    for (size_t i = 0; i < n; ++i) payload[i] ^= mask[i % 4];
    return s + payload;
}
string packet(unsigned type, const void* data, size_t n) {
    string body = gzip(data, n);
    string s{0x11, static_cast<char>(type), static_cast<char>(type == 0x10 ? 0x11 : 1), 0};
    require(body.size() <= UINT32_MAX, "packet too large");
    append_be(s, body.size(), 4);
    return frame(2, s + body);
}
string quoted(const string& s, size_t& i) {
    string out;
    auto hex4 = [&] {
        unsigned v = 0;
        for (int k = 0; k < 4; ++k) {
            char c = s.at(i++);
            unsigned d = c >= '0' && c <= '9' ? c-'0' : unsigned((c | 32)-'a') + 10;
            require(d < 16, "invalid unicode"); v = v * 16 + d;
        }
        return v;
    };
    for (++i; s.at(i) != '"';) {
        char c = s[i++];
        if (c != '\\') { out += c; continue; }
        c = s.at(i++);
        if (c != 'u') {
            const char* esc = "\"\\/bfnrt";
            const char* p = std::strchr(esc, c);
            require(p && c, "invalid escape"); out += "\"\\/\b\f\n\r\t"[p-esc]; continue;
        }
        unsigned v = hex4();
        if (v >= 0xd800 && v <= 0xdbff) {
            require(s.compare(i, 2, "\\u") == 0, "invalid surrogate"); i += 2;
            unsigned lo = hex4(); require(lo >= 0xdc00 && lo <= 0xdfff, "invalid surrogate");
            v = 0x10000 + ((v-0xd800) << 10) + lo-0xdc00;
        }
        int bits = v < 128 ? 0 : v < 2048 ? 6 : v < 65536 ? 12 : 18;
        out += static_cast<char>((bits == 0 ? 0 : bits == 6 ? 192 : bits == 12 ? 224 : 240) | (v >> bits));
        while (bits) { bits -= 6; out += static_cast<char>(128 | ((v >> bits) & 63)); }
    }
    ++i; return out;
}
DoubaoResult result(const string& s, bool final) {
    DoubaoResult r;
    r.is_final = final;
    int depth = 0;
    bool in_result = false, in_utterances = false, saw_utterance = false;
    bool u_def = false;
    string u_text;
    for (size_t i = 0; i < s.size();) {
        char c = s[i];
        if (c != '"') {
            if (c == '}' && depth == 4 && in_utterances) {
                saw_utterance = true;
                if (u_def) {
                    ++r.definite_count;
                    r.finalized = u_text;
                } else {
                    r.utterance = u_text;
                }
                u_text.clear();
                u_def = false;
            }
            if (c == ']' && depth == 3) in_utterances = false;
            if (c == '}' && depth == 2) in_result = false;
            depth += (c == '{' || c == '[') - (c == '}' || c == ']');
            ++i;
            continue;
        }
        string key = quoted(s, i);
        auto pos = s.find_first_not_of(" \t\r\n", i);
        if (pos == string::npos || s[pos] != ':') continue;
        i = s.find_first_not_of(" \t\r\n", pos + 1);
        if (depth == 1 && key == "result") in_result = s.at(i) == '{';
        if (in_result && depth == 2) {
            if (key == "text" && s.at(i) == '"') r.text = quoted(s, i);
            if (key == "utterances") in_utterances = s.at(i) == '[';
        } else if (in_utterances && depth == 4) {
            if (key == "text" && s.at(i) == '"') u_text = quoted(s, i);
            if (key == "definite") u_def = s.compare(i, 4, "true") == 0;
        }
    }
    if (!saw_utterance) {
        if (!final) r.utterance = r.text;
        else if (!r.text.empty()) {
            r.finalized = r.text;
            r.definite_count = 1;
        }
    }
    r.definite = r.definite_count > 0 && r.utterance.empty();
    return r;
}
bool response(const string& b, const DoubaoAsr::Callback& cb) {
    require(b.size() >= 4, "short response");
    size_t pos = (b[0] & 15) * 4;
    require(pos >= 4 && pos <= b.size(), "invalid header");
    auto word = [&] { require(b.size()-pos >= 4, "short field"); pos += 4; return number(b.data()+pos-4, 4); };
    unsigned type = static_cast<unsigned char>(b[1]) >> 4, flags = b[1] & 15;
    if (type == 15) {
        auto code = word(); string msg;
        if (b.size()-pos >= 4) { auto n = word(); msg = b.substr(pos, n); }
        throw std::runtime_error("server " + std::to_string(code) + " " + msg);
    }
    if (type != 9) return false;
    if (flags & 1) word();
    if (flags == 2 && b.size()-pos >= 4 && number(b.data()+pos,4) != b.size()-pos-4) word();
    auto n = word(); require(n <= b.size()-pos, "short payload");
    auto r = result(n && (b[2]&15)==1 ? gzip(b.data()+pos,n,true) : b.substr(pos,n), flags & 2);
    if (cb && (!r.text.empty() || r.is_final)) cb(r);
    return r.is_final;
}
} // namespace

struct DoubaoAsr::Impl {
    int wake = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC), fd = -1;
    SSL_CTX* ctx = nullptr; SSL* ssl = nullptr;
    std::thread worker;
    std::mutex mutex;
    std::condition_variable changed;
    microduck::speech::AudioSendQueue queue;
    std::atomic<bool> stop{false};
    bool active = false, last = false, final = false;
    ~Impl() { if (wake >= 0) ::close(wake); }
    void signal() { while (eventfd_write(wake, 1) < 0 && errno == EINTR) {} }
    bool wait(short events, int timeout = 10000) {
        pollfd p[] = {{fd,events,0},{wake,POLLIN,0}};
        int rc;
        do { rc = poll(p,2,timeout); } while (rc < 0 && errno == EINTR);
        if (!rc && timeout == 0) return false;
        require(rc > 0, "socket poll timeout/error");
        if (p[1].revents) { eventfd_t v; eventfd_read(wake,&v); }
        require(!stop, "closed"); return p[0].revents != 0;
    }
    void retry(int rc) {
        int e = SSL_get_error(ssl,rc);
        require(e == SSL_ERROR_WANT_READ || e == SSL_ERROR_WANT_WRITE, "TLS connection failed");
        while (!wait(e == SSL_ERROR_WANT_READ ? POLLIN : POLLOUT)) {}
    }
    void io(char* p, size_t n, bool send) {
        while (n) {
            int k = static_cast<int>(std::min(n,size_t(INT_MAX)));
            int rc = send ? SSL_write(ssl,p,k) : SSL_read(ssl,p,k);
            if (rc <= 0) retry(rc); else { p += rc; n -= rc; }
        }
    }
    void write(string s) { io(s.data(),s.size(),true); }
    void connect_ws(const string& key, const string& resource) {
        addrinfo hints{}, *list = nullptr; hints.ai_socktype = SOCK_STREAM;
        require(wake >= 0 && !getaddrinfo(host,"443",&hints,&list), "address lookup/eventfd");
        std::unique_ptr<addrinfo,decltype(&freeaddrinfo)> addresses(list,freeaddrinfo);
        for (auto a = list; a; a = a->ai_next) {
            fd = socket(a->ai_family,SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC,a->ai_protocol);
            if (fd < 0) continue;
            if (!::connect(fd,a->ai_addr,a->ai_addrlen)) break;
            if (errno == EINPROGRESS) {
                while (!wait(POLLOUT)) {}
                int err; socklen_t len = sizeof err;
                if (!getsockopt(fd,SOL_SOCKET,SO_ERROR,&err,&len) && !err) break;
            }
            ::close(fd); fd = -1;
        }
        require(fd >= 0 && (ctx = SSL_CTX_new(TLS_client_method())), "connect/TLS context");
        SSL_CTX_set_verify(ctx,SSL_VERIFY_PEER,nullptr);
        require(SSL_CTX_set_default_verify_paths(ctx) && (ssl = SSL_new(ctx)) && SSL_set_fd(ssl,fd)
                && SSL_set_tlsext_host_name(ssl,host) && SSL_set1_host(ssl,host), "TLS setup");
        int rc; while ((rc = SSL_connect(ssl)) != 1) retry(rc);
        unsigned char nonce[16], digest[SHA_DIGEST_LENGTH]; random_bytes(nonce,16);
        string ws = base64(nonce,16), seed = ws + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
        SHA1(reinterpret_cast<const unsigned char*>(seed.data()),seed.size(),digest);
        write("GET /api/v3/sauc/bigmodel_async HTTP/1.1\r\nHost: " + string(host) +
              "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 13\r\nSec-WebSocket-Key: " +
              ws + "\r\nX-Api-Key: " + key + "\r\nX-Api-Resource-Id: " + resource + "\r\nX-Api-Connect-Id: " + uuid() + "\r\n\r\n");
        bool accepted = false;
        for (bool first = true;; first = false) {
            string line; char c;
            do { io(&c,1,false); line += c; } while (c != '\n');
            if (first) require(line.compare(0,12,"HTTP/1.1 101")==0 && (line.at(12)==' ' || line[12]=='\r'), "WebSocket upgrade rejected");
            if (line == "\r\n") break;
            if (!strncasecmp(line.c_str(),"Sec-WebSocket-Accept:",21)) {
                auto start = line.find_first_not_of(" \t",21), end = line.find_last_not_of(" \t\r\n");
                accepted = line.substr(start,end-start+1) == base64(digest,sizeof digest);
            }
        }
        require(accepted,"WebSocket accept mismatch"); write(packet(0x10,config,sizeof config-1));
    }
    bool loop(const Callback& cb) {
        string message; bool fragmented = false;
        while (!stop) {
            size_t count;
            { std::lock_guard lock(mutex); count = queue.size(); }
            while (count--) {
                microduck::speech::AudioSendQueue::Packet next;
                { std::lock_guard lock(mutex); next = queue.take(); }
                write(std::move(next.bytes));
                std::lock_guard lock(mutex);
                queue.sent(next.frames);
            }
            // TLS writes can consume the eventfd notification for the next batch.
            bool queued;
            { std::lock_guard lock(mutex); queued = !queue.empty(); }
            if (!SSL_pending(ssl) && !SSL_has_pending(ssl) && !wait(POLLIN, queued ? 0 : -1)) continue;
            char h[8]; int got = SSL_read(ssl,h,1);
            if (got <= 0) {
                if (SSL_get_error(ssl,got) == SSL_ERROR_WANT_READ) continue;
                retry(got); continue;
            }
            io(h+1,1,false);
            bool fin = h[0]&128; unsigned op = h[0]&15, size = h[1]&127;
            require(!(h[0]&112) && !(h[1]&128), "invalid WebSocket frame");
            uint64_t n = size;
            if (size >= 126) { unsigned k = size == 126 ? 2 : 8; io(h,k,false); n = number(h,k); }
            require(op < 8 || (fin && n <= 125), "invalid control frame");
            string part(n,'\0'); io(part.data(),n,false);
            if (op == 8) { write(frame(8,part)); break; }
            if (op == 9) { write(frame(10,part)); continue; }
            if (op == 10) continue;
            require(op == (fragmented ? 0u : 2u), "unexpected WebSocket opcode");
            message += part; fragmented = !fin;
            if (fin) { if (response(message,cb)) return true; message.clear(); }
        }
        return false;
    }
    bool enqueue(const int16_t* pcm, size_t frames, bool end) {
        if (!active || last || stop || (frames && !pcm)) return false;
        if (!queue.fits(frames)) { errno = ENOBUFS; return false; }
        if (!frames && !end) return true;
        try { queue.push(packet(end ? 0x22 : 0x20,pcm,frames*2), frames); }
        catch (const std::exception& e) { std::fprintf(stderr,"[DOUBAO] %s\n",e.what()); return false; }
        last = end; signal(); return true;
    }
};
DoubaoAsr::DoubaoAsr() : impl_(std::make_unique<Impl>()) {}
DoubaoAsr::~DoubaoAsr() { close(); }
bool DoubaoAsr::open(Callback cb, const char* api_key, const char* resource_id) {
    close();
    if (!api_key || !*api_key) api_key = std::getenv("DOUBAO_API_KEY");
    if (!api_key || !*api_key) { std::fputs("DOUBAO_API_KEY not set\n",stderr); return false; }
    if (!resource_id || std::strpbrk(api_key,"\r\n") || std::strpbrk(resource_id,"\r\n")) return false;
    auto& p = *impl_; p.stop = false;
    { std::lock_guard lock(p.mutex); p.queue = {}; p.last = p.final = false; }
    std::promise<bool> opening; auto ready = opening.get_future();
    p.worker = std::thread([&p, cb=std::move(cb), key=string(api_key), resource=string(resource_id), opening=std::move(opening)]() mutable {
        sigset_t mask; sigemptyset(&mask); sigaddset(&mask,SIGPIPE); pthread_sigmask(SIG_BLOCK,&mask,nullptr);
        bool opened = false, final = false;
        try {
            p.connect_ws(key,resource);
            { std::lock_guard lock(p.mutex); p.active = true; }
            opened = true; opening.set_value(true); final = p.loop(cb);
        } catch (const std::exception& e) { if (!p.stop) std::fprintf(stderr,"[DOUBAO] %s\n",e.what()); }
        SSL_free(p.ssl); p.ssl = nullptr; SSL_CTX_free(p.ctx); p.ctx = nullptr;
        if (p.fd >= 0) { ::close(p.fd); p.fd = -1; }
        { std::lock_guard lock(p.mutex); p.active = false; p.final = final; }
        p.changed.notify_all(); if (!opened) opening.set_value(false);
    });
    return ready.get();
}
bool DoubaoAsr::feed(const int16_t* pcm, size_t frames, bool last) {
    std::lock_guard lock(impl_->mutex); return impl_->enqueue(pcm,frames,last);
}
bool DoubaoAsr::finish() {
    auto& p = *impl_; std::unique_lock lock(p.mutex);
    if (p.final) return true;
    if (!p.last && !p.enqueue(nullptr,0,true)) return false;
    return p.changed.wait_for(lock,6s,[&]{ return !p.active; }) && p.final;
}
void DoubaoAsr::close() {
    auto& p = *impl_;
    if (p.worker.joinable()) {
        p.stop = true; p.signal();
        if (p.worker.get_id() != std::this_thread::get_id()) p.worker.join();
    }
}

#ifdef DOUBAO_ASR_CLI
#include <microduck/mic.hpp>
#include <cmath>
#include <fstream>
#include <sys/ioctl.h>
#include <vector>

namespace {
using Clock = std::chrono::steady_clock;
using Samples = std::vector<int16_t>;
volatile sig_atomic_t stopping = 0;
void interrupt(int) { stopping = 1; }
long long ms(Clock::time_point a, Clock::time_point b) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(b-a).count();
}
Samples wav(const char* path) {
    std::ifstream f(path,std::ios::binary);
    auto read = [&](char* p, size_t n) { require(bool(f.read(p,n)), "invalid WAV"); };
    auto le = [&](int n) { unsigned char b[4]{}; read(reinterpret_cast<char*>(b),n);
        return unsigned(b[0]) | unsigned(b[1])<<8 | unsigned(b[2])<<16 | unsigned(b[3])<<24; };
    char id[4]; read(id,4); require(!memcmp(id,"RIFF",4),"expected RIFF");
    uint64_t left = le(4); read(id,4); require(left >= 4 && !memcmp(id,"WAVE",4),"expected WAVE");
    left -= 4; unsigned channels = 0, rate = 0, bytes = 0; std::streampos data = -1;
    while (left >= 8 && (!channels || data == std::streampos(-1))) {
        read(id,4); unsigned n = le(4); uint64_t padded = uint64_t(n) + (n&1);
        require(padded <= left-8,"invalid WAV chunk"); auto start = f.tellg();
        if (!memcmp(id,"fmt ",4)) {
            require(n >= 16 && le(2)==1,"expected PCM WAV"); channels = le(2); rate = le(4);
            le(4); le(2); require((channels==1 || channels==2) && rate && le(2)==16,"expected mono/stereo PCM16");
        } else if (!memcmp(id,"data",4)) { data = start; bytes = n; }
        f.seekg(start + std::streamoff(padded)); left -= 8+padded;
    }
    require(channels && data != std::streampos(-1) && bytes && bytes%(2*channels)==0,"missing/invalid WAV data");
    Samples mono(bytes/2); f.seekg(data); read(reinterpret_cast<char*>(mono.data()),bytes);
    if (channels==2) {
        for (size_t i=0; i<mono.size()/2; ++i) mono[i] = (int(mono[2*i])+mono[2*i+1])/2;
        mono.resize(mono.size()/2);
    }
    if (rate == DoubaoAsr::RATE) return mono;
    Samples out(std::max<uint64_t>(1,(mono.size()*uint64_t(DoubaoAsr::RATE)+rate/2)/rate));
    for (size_t i=0; i<out.size(); ++i) {
        uint64_t pos = i*uint64_t(rate); size_t j = pos/DoubaoAsr::RATE;
        size_t k = std::min(j+1,mono.size()-1);
        if (rate==48000) out[i] = (int(mono[j])+mono[k]+mono[std::min(j+2,mono.size()-1)])/3;
        else out[i] = std::lround(mono[j]+(mono[k]-mono[j])*double(pos%DoubaoAsr::RATE)/DoubaoAsr::RATE);
    }
    return out;
}
double peak_mb() {
    std::ifstream status("/proc/self/status"); string line;
    while (std::getline(status,line)) if (line.compare(0,6,"VmHWM:")==0) return std::atol(line.c_str()+6)/1024.;
    return 0;
}
int file_run(const char* path, int pace) {
    Samples pcm = wav(path); string text; long long ttft = -1;
    std::mutex mutex; Clock::time_point first{}; DoubaoAsr asr; auto start = Clock::now();
    if (!asr.open([&](const DoubaoResult& r) {
        std::lock_guard lock(mutex);
        if (!r.text.empty()) {
            text = r.text;
            if (ttft < 0 && first != Clock::time_point{}) ttft = ms(first,Clock::now());
        }
    })) return 1;
    auto connected = Clock::now();
    { std::lock_guard lock(mutex); first = Clock::now(); }
    for (size_t i=0; i<pcm.size();) {
        size_t n = std::min(asr.CHUNK_FRAMES,pcm.size()-i); bool last = i+n==pcm.size();
        if (!asr.feed(pcm.data()+i,n,last)) return 1;
        i += n; if (!last) std::this_thread::sleep_for(std::chrono::milliseconds(pace));
    }
    bool ok = asr.finish(); auto total = ms(start,Clock::now()); asr.close();
    double dur = double(pcm.size())/asr.RATE;
    std::printf("TEXT: %s\nSTATS: dur=%.3fs connect=%lldms ttft=%lldms total=%lldms rtf=%.3f peak_mb=%.2f\n",
                text.c_str(),dur,ms(start,connected),ttft,total,total/(1000*dur),peak_mb());
    return ok ? 0 : 1;
}
int wrap_rows(const string& line) {
    winsize ws{};
    ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws);
    int cols = ws.ws_col > 0 ? ws.ws_col : 80;
    int width = 0;
    for (unsigned char c : line) {
        if (c < 0x80) ++width;
        else if (c >= 0xc0) width += 2;
    }
    return std::max(1, (width + cols - 1) / cols);
}
int live(float gain) {
    int prev_rows = 0, printed_count = 0;
    string last_live;
    DoubaoAsr asr; Microphone mic;
    if (!mic.open("MicroDuck")) return 1;
    if (!asr.open([&](const DoubaoResult& r) {
        if (r.definite_count <= printed_count && r.utterance == last_live && !r.is_final) return;
        if (prev_rows > 1) std::printf("\x1b[%dA", prev_rows - 1);
        if (prev_rows > 0) std::printf("\r\x1b[J");
        prev_rows = 0;
        last_live.clear();
        if (r.definite_count > printed_count) {
            std::printf("[FINAL] %s\n", r.finalized.c_str());
            printed_count = r.definite_count;
        } else if (r.is_final && !r.utterance.empty()) {
            std::printf("[FINAL] %s\n", r.utterance.c_str());
        }
        if (!r.is_final && !r.utterance.empty()) {
            string line = "[LIVE] " + r.utterance;
            std::printf("%s", line.c_str());
            prev_rows = wrap_rows(line);
            last_live = r.utterance;
        }
        std::fflush(stdout);
    })) return 1;
    struct sigaction sa{}; sa.sa_handler = interrupt; sigemptyset(&sa.sa_mask);
    sigaction(SIGINT,&sa,nullptr); sigaction(SIGTERM,&sa,nullptr);
    std::printf("[DOUBAO] ready: rate=16000 gain=%gx (Ctrl+C to stop)\n",gain); std::fflush(stdout);
    float in[4800]; int16_t pcm[1600];
    while (!stopping && mic.read(in,4800)) {
        for (int i=0; i<1600; ++i) {
            float v = (in[3*i]+in[3*i+1]+in[3*i+2])*(gain/3.0f);
            pcm[i] = static_cast<int16_t>(std::clamp(v,-1.0f,1.0f)*32767.0f);
        }
        if (!asr.feed(pcm,1600)) break;
    }
    asr.finish(); asr.close(); if (prev_rows > 0) std::putchar('\n');
    return stopping ? 0 : 1;
}
}
int main(int argc, char** argv) {
    try {
        if ((argc==3 || argc==4) && !strcmp(argv[1],"wav")) return file_run(argv[2],argc==4 ? std::stoi(argv[3]) : 20);
        if ((argc==2 || argc==3) && !strcmp(argv[1],"live")) return live(argc==3 ? std::stof(argv[2]) : 16);
    } catch (const std::exception& e) { std::fprintf(stderr,"%s\n",e.what()); return 1; }
    std::fputs("usage: doubao_asrctl wav <file.wav> [pace_ms] | live [gain]\n",stderr); return 1;
}
#endif
