#include <microduck/asr.hpp>
#include "audio_queue.hpp"
#include "c-api.h"
#include <cctype>
#include <charconv>
#include <openssl/rand.h>
#include <openssl/sha.h>
#include <openssl/ssl.h>
#include <zlib.h>
#include <poll.h>
#include <signal.h>
#include <sys/eventfd.h>
#include <unistd.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

namespace {
using std::string;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

constexpr const char* profiles[] = {"cpu-zipformer-small", "cpu-zipformer", "cpu-paraformer",
    "rknn-paraformer", "rknn-sensevoice", "vad-sensevoice", "vad-paraformer", "cloud-aliyun", "cloud-doubao"};
int scheme(const string& p) {
    auto i = std::find(std::begin(profiles), std::end(profiles), p) - std::begin(profiles);
    return i < 3 ? 1 : i < 5 ? 2 : i < 7 ? 3 : i < 9 ? 4 : 0;
}
string env(const char* name, const char* fallback = "") {
    const char* value = std::getenv(name);
    return value && *value ? value : fallback;
}
void require(bool ok, const string& message) { if (!ok) throw std::runtime_error(message); }

string json_escape(const string& s) {
    constexpr char hex[] = "0123456789abcdef";
    string out;
    for (unsigned char c : s) {
        if (c < 32) { out += "\\u00"; out += hex[c >> 4]; out += hex[c & 15]; }
        else { if (c == '"' || c == '\\') out += '\\'; out += char(c); }
    }
    return out;
}

// Prefer the aggregate result text over text nested in individual utterances.
size_t json_value(const string& json, const string& key, bool boolean) {
    size_t best = string::npos, best_depth = string::npos, depth = 0;
    for (size_t i = 0; i < json.size(); ++i) {
        char c = json[i];
        if (c == '{' || c == '[') ++depth;
        if ((c == '}' || c == ']') && depth) --depth;
        if (c != '"') continue;
        size_t begin = ++i;
        while (i < json.size() && json[i] != '"') {
            if (json[i] == '\\') ++i;
            ++i;
        }
        if (i >= json.size()) break;
        if (json.compare(begin, i - begin, key) != 0) continue;
        size_t p = json.find_first_not_of(" \r\n\t", i + 1);
        if (p == string::npos || json[p] != ':') continue;
        p = json.find_first_not_of(" \r\n\t", p + 1);
        if (p == string::npos) continue;
        if (boolean && json.compare(p, 4, "true") == 0) return p;
        if (!boolean && json[p] == '"' && depth < best_depth) { best = p; best_depth = depth; }
    }
    return best;
}

bool json_bool(const string& json, const string& key) {
    return json_value(json, key, true) != string::npos;
}
string json_str(const string& json, const string& key) {
    size_t p = json_value(json, key, false);
    if (p == string::npos) return {};
    string out;
    while (++p < json.size()) {
        char c = json[p];
        if (c == '"') return out;
        if (c != '\\') { out += c; continue; }
        if (++p == json.size()) break;
        c = json[p];
        if (c != 'u') {
            constexpr char escapes[] = "\"\\/nrtbf";
            const char* match = std::strchr(escapes, c);
            if (!match || !c) return {};
            out += "\"\\/\n\r\t\b\f"[match - escapes];
            continue;
        }
        if (json.size() - p <= 4) return {};
        unsigned cp = 0;
        const char* end = json.data() + p + 5;
        auto r = std::from_chars(end - 4, end, cp, 16);
        if (r.ec != std::errc{} || r.ptr != end) return {};
        p += 4;
        if (cp >= 0xd800 && cp <= 0xdfff) cp = 0xfffd;
        if (cp >= 0x800) { out += char(0xe0 | (cp >> 12)); out += char(0x80 | ((cp >> 6) & 63)); }
        else if (cp >= 0x80) out += char(0xc0 | (cp >> 6));
        out += cp < 0x80 ? char(cp) : char(0x80 | (cp & 63));
    }
    return {};
}

struct Models {
    string encoder, predictor, decoder, joiner, tokens, model, silero;
    explicit Models(const AsrConfig& c) {
        string dir = c.models_dir + "/" + c.profile + "/";
        string ext = scheme(c.profile) == 2 ? ".rknn" : ".onnx";
        tokens = dir + "tokens.txt";
        if (scheme(c.profile) == 2 || scheme(c.profile) == 3) {
            silero = c.models_dir + "/silero_vad" + ext;
            if (c.profile == "rknn-paraformer") {
                encoder = dir + "encoder.rknn";
                predictor = dir + "predictor.rknn";
                decoder = dir + "decoder.rknn";
            } else model = dir + "model" + ext;
        }
        else {
            encoder = dir + "encoder" + ext; decoder = dir + "decoder" + ext;
            if (c.profile != "cpu-paraformer") joiner = dir + "joiner" + ext;
        }
    }
};
string missing(const AsrConfig& c, const Models& m) {
    if (!scheme(c.profile)) return "unknown profile: " + c.profile;
    if (scheme(c.profile) == 4) {
        for (auto k : {"DASHSCOPE_API_KEY", "DOUBAO_APP_KEY", "DOUBAO_ACCESS_KEY"})
            if ((c.profile == "cloud-aliyun") == (*k == 'D' && k[1] == 'A') && env(k).empty()) return k;
    } else for (auto f : {&m.encoder,&m.predictor,&m.decoder,&m.joiner,&m.tokens,&m.model,&m.silero})
        if (!f->empty() && access(f->c_str(), R_OK)) return *f;
    return {};
}
template<class T, auto Free> struct Release { void operator()(T* p) const { Free(p); } };
template<class T, auto Free> using Owned = std::unique_ptr<T, Release<T, Free>>;
#define SHERPA_HANDLE(T) Owned<const SherpaOnnx##T, SherpaOnnxDestroy##T>

string random_bytes(size_t n) {
    string s(n, '\0'); require(RAND_bytes(reinterpret_cast<unsigned char*>(s.data()), n) == 1, "RAND_bytes failed"); return s;
}
string uuid() {
    auto bytes = random_bytes(16); bytes[6] = (bytes[6] & 15) | 64; bytes[8] = (bytes[8] & 63) | 128;
    string id;
    for (unsigned char b : bytes) {
        if (id.size()==8 || id.size()==13 || id.size()==18 || id.size()==23) id += '-';
        const char hex[] = "0123456789abcdef"; id += hex[b >> 4]; id += hex[b & 15];
    }
    return id;
}
string base64(const string& data) {
    string out(4*((data.size()+2)/3)+1, '\0');
    out.resize(EVP_EncodeBlock(reinterpret_cast<unsigned char*>(out.data()),
                               reinterpret_cast<const unsigned char*>(data.data()), data.size())); return out;
}
string be(uint64_t n, int bytes) {
    string out(bytes, '\0'); while (bytes) { out[--bytes] = char(n); n >>= 8; } return out;
}
uint64_t number(const string& s, size_t pos, size_t n) {
    uint64_t v = 0; while (n--) v = (v << 8) | static_cast<unsigned char>(s.at(pos++)); return v;
}
string gzip(const string& input, bool encode) {
    z_stream z{};
    int rc = encode ? deflateInit2(&z, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 31, 8, Z_DEFAULT_STRATEGY) : inflateInit2(&z,31);
    require(rc == Z_OK, "gzip init failed");
    auto end = encode ? deflateEnd : inflateEnd;
    std::unique_ptr<z_stream, decltype(end)> cleanup(&z, end);
    z.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(input.data())); z.avail_in = input.size();
    string out;
    do {
        unsigned char buf[8192]; z.next_out = buf; z.avail_out = sizeof(buf);
        rc = encode ? deflate(&z,Z_FINISH) : inflate(&z,Z_NO_FLUSH);
        require(rc == Z_OK || rc == Z_STREAM_END, "invalid gzip payload");
        out.append(reinterpret_cast<char*>(buf), sizeof(buf)-z.avail_out);
        require(out.size() <= 16*1024*1024, "gzip payload too large");
    } while (rc != Z_STREAM_END);
    return out;
}
string packet(int type, const string& body) {
    return string{0x11,char(type),char(type == 0x10 ? 0x11 : 0),0} + be(body.size(),4) + body;
}
string frame(int op, string body) {
    size_t n = body.size(); auto mask = random_bytes(4);
    string head{char(0x80|op), char(0x80|(n<126 ? n : n<=65535 ? 126 : 127))};
    if (n>=126) head += be(n,n<=65535 ? 2 : 8);
    for (size_t i=0;i<n;++i) body[i] ^= mask[i%4];
    return head + mask + body;
}

struct Cloud {
    bool aliyun, started = false, done = false, finishing = false, success = false;
    std::atomic<bool> stop{false};
    Asr::Callback callback;
    string id = uuid(), input, message;
    int fragmented = 0, wake = eventfd(0,EFD_NONBLOCK|EFD_CLOEXEC), sock = -1;
    std::mutex mutex;
    std::condition_variable changed;
    microduck::speech::AudioSendQueue queue;
    Owned<SSL_CTX,SSL_CTX_free> ctx;
    Owned<BIO,BIO_free_all> bio;
    SSL* ssl = nullptr;
    std::thread worker;

    Cloud(bool a, Asr::Callback cb) : aliyun(a), callback(std::move(cb)) {}
    ~Cloud() {
        stop = true; if (worker.joinable()) { eventfd_write(wake,1); worker.join(); }
        if (wake >= 0) ::close(wake);
    }
    void retry(Clock::time_point deadline) {
        require(BIO_should_retry(bio.get()) && !stop, "TLS connection failed");
        BIO_get_fd(bio.get(), &sock);
        pollfd fds[] = {{sock, short(BIO_should_read(bio.get()) ? POLLIN : POLLOUT), 0},
                        {wake, POLLIN, 0}};
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(deadline-Clock::now()).count();
        require(ms > 0 && poll(fds,2,ms)>0, "TLS timeout");
        if (fds[1].revents) { eventfd_t count; eventfd_read(wake,&count); }
        require(!stop, "closed");
    }
    void send(const string& data) {
        auto deadline = Clock::now()+5s;
        for (size_t i=0;i<data.size();) {
            int n = BIO_write(bio.get(),data.data()+i,data.size()-i);
            if (n>0) i+=n; else retry(deadline);
        }
    }
    void connect() {
        const char* host = aliyun ? "dashscope.aliyuncs.com" : "openspeech.bytedance.com";
        string path = aliyun ? "/api-ws/v1/inference" : "/api/v3/sauc/bigmodel";
        string headers = aliyun ? "Authorization: Bearer "+env("DASHSCOPE_API_KEY") :
            "X-Api-App-Key: "+env("DOUBAO_APP_KEY")+"\r\nX-Api-Access-Key: "+env("DOUBAO_ACCESS_KEY")+
            "\r\nX-Api-Resource-Id: "+env("DOUBAO_RESOURCE_ID","volc.bigasr.sauc.duration")+"\r\nX-Api-Connect-Id: "+id;
        ctx.reset(SSL_CTX_new(TLS_client_method()));
        require(ctx && SSL_CTX_set_default_verify_paths(ctx.get()), "TLS trust store unavailable");
        SSL_CTX_set_verify(ctx.get(),SSL_VERIFY_PEER,nullptr);
        bio.reset(BIO_new_ssl_connect(ctx.get())); require(bool(bio),"TLS init failed");
        BIO_get_ssl(bio.get(),&ssl);
        require(SSL_set1_host(ssl,host) && SSL_set_tlsext_host_name(ssl,host),"TLS hostname setup failed");
        BIO_set_conn_hostname(bio.get(),host); BIO_set_conn_port(bio.get(),"443"); BIO_set_nbio(bio.get(),1);
        auto deadline = Clock::now()+5s;
        while (BIO_do_connect(bio.get())<=0) retry(deadline);
        BIO_get_fd(bio.get(),&sock);
        string key = base64(random_bytes(16)), nonce = key+"258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
        unsigned char hash[SHA_DIGEST_LENGTH]; SHA1(reinterpret_cast<const unsigned char*>(nonce.data()),nonce.size(),hash);
        send("GET "+path+" HTTP/1.1\r\nHost: "+host+"\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Version: 13\r\nSec-WebSocket-Key: "+key+"\r\n"+headers+"\r\n\r\n");
        string line; bool status=false, accept=false;
        for (size_t count=0;;) {
            char c; if (BIO_read(bio.get(),&c,1)<=0) { retry(deadline); continue; }
            require(++count<=16384,"oversized upgrade response");
            if (c!='\n') { if (c!='\r') line+=c; continue; }
            if (!status) { require(line.compare(0,13,"HTTP/1.1 101 ")==0,"WebSocket upgrade rejected"); status=true; }
            else if (line.empty()) break;
            else if (!strncasecmp(line.c_str(),"Sec-WebSocket-Accept:",21))
                accept = line.substr(line.find_first_not_of(" \t",21))==base64(string(reinterpret_cast<char*>(hash),sizeof(hash)));
            line.clear();
        }
        require(accept,"invalid WebSocket accept key");
    }
    string command(bool finish) const {
        string msg = R"({"header":{"action":")";
        msg += finish ? "finish-task" : "run-task";
        msg += R"(","task_id":")" + json_escape(id) + R"(","streaming":"duplex"},"payload":{"input":{})";
        if (!finish) msg += R"(,"task_group":"audio","task":"asr","function":"recognition","model":")" +
            json_escape(env("DASHSCOPE_MODEL","paraformer-realtime-v2")) +
            R"(","parameters":{"format":"pcm","sample_rate":16000,"semantic_punctuation_enabled":true,"language_hints":["zh","en"]})";
        return msg + "}}";
    }
    bool receive(const string& data) {
        if (aliyun) {
            string event=json_str(data,"event");
            if (event=="task-started") { std::lock_guard lock(mutex); started=true; changed.notify_all(); }
            if (event=="result-generated") {
                string t=json_str(data,"text");
                if (!t.empty()) callback({t,json_bool(data,"sentence_end")});
            }
            if (event=="task-failed") {
                string error=json_str(data,"error_message");
                throw std::runtime_error(error.empty() ? "Aliyun task failed" : error);
            }
            return event=="task-finished";
        }
        if (data.empty()) return false;
        int type=number(data,1,1)>>4, flags=data[1]&15;
        require(type!=15,"Doubao ASR error "+std::to_string(type==15 ? number(data,4,4) : 0));
        if (type!=9) return false;
        size_t pos=4*(data.at(0)&15)+((flags&1)?4:0);
        // Some servers include a sequence on the last response even with flag 2.
        if (flags==2 && pos+4+number(data,pos,4)!=data.size()) pos+=4;
        require(pos+4+number(data,pos,4)==data.size(),"invalid Doubao payload length");
        string body=data.substr(pos+4);
        if (!body.empty() && (data[2]&15)==1) body=gzip(body,false);
        string t=json_str(body,"text");
        if (!t.empty()) callback({t,bool(flags&2) || json_bool(body,"definite")});
        return flags&2;
    }
    bool frames() {
        while (input.size()>=2) {
            int op=input[0]&15; bool fin=input[0]&128; size_t n=input[1]&127, h=n==126?4:n==127?10:2;
            require(!(input[0]&112) && !(input[1]&128),"invalid server frame");
            if (input.size()<h) break;
            if (h>2) n=number(input,2,h-2);
            require(n<=16*1024*1024 && (op<8 || (fin && n<=125)),"invalid WebSocket length");
            if (input.size()<h+n) break;
            string body=input.substr(h,n); input.erase(0,h+n);
            if (op==8) { send(frame(8,body)); std::lock_guard lock(mutex); require(!aliyun && finishing,"server closed session"); return true; }
            if (op==9) { send(frame(10,body)); continue; }
            if (op==10) continue;
            require(fragmented ? op==0 : op==(aliyun?1:2),"unexpected WebSocket opcode");
            message+=body; require(message.size()<=16*1024*1024,"WebSocket message too large");
            if (!fin) { if (op) fragmented=op; continue; }
            fragmented=0; if (receive(message)) return true; message.clear();
        }
        return false;
    }
    void run() {
        sigset_t set; sigemptyset(&set); sigaddset(&set,SIGPIPE); pthread_sigmask(SIG_BLOCK,&set,nullptr);
        bool complete=false;
        try {
            connect();
            if (aliyun) send(frame(1,command(false)));
            else {
                string config=R"({"user":{"uid":")" + json_escape(id) +
                    R"("},"audio":{"format":"pcm","rate":16000,"bits":16,"channel":1,"codec":"raw"},)"
                    R"("request":{"model_name":"bigmodel","enable_punc":true,"show_utterances":true,"result_type":"full"}})";
                send(frame(2,packet(0x10,gzip(config,true))));
                std::lock_guard lock(mutex); started=true; changed.notify_all();
            }
            while (!stop && !complete) {
                bool queued; { std::lock_guard lock(mutex); queued=!queue.empty(); }
                pollfd fds[]={{sock,POLLIN,0},{wake,POLLIN,0}};
                int rc=poll(fds,2,(queued || SSL_pending(ssl)) ? 0 : -1);
                if (rc<0 && errno==EINTR) continue;
                require(rc>=0,"WebSocket poll failed");
                if (fds[1].revents) { eventfd_t count; eventfd_read(wake,&count); }
                if (stop) break;
                if (fds[0].revents || SSL_pending(ssl)) {
                    char buf[16384]; int n=BIO_read(bio.get(),buf,sizeof(buf));
                    if (n>0) { input.append(buf,n); complete=frames(); }
                    else require(BIO_should_retry(bio.get()),"TLS connection closed");
                }
                microduck::speech::AudioSendQueue::Packet next{};
                { std::lock_guard lock(mutex); if (!queue.empty()) next = queue.take(); }
                if (!complete && !next.bytes.empty()) {
                    send(next.bytes);
                    std::lock_guard lock(mutex);
                    queue.sent(next.frames);
                }
            }
        } catch (const std::exception& e) { if (!stop) std::fprintf(stderr,"ASR: %s\n",e.what()); }
        std::lock_guard lock(mutex); success=complete; done=true; changed.notify_all();
    }
    bool start() {
        require(wake>=0,"eventfd failed"); worker=std::thread(&Cloud::run,this);
        std::unique_lock lock(mutex);
        require(changed.wait_for(lock,5s,[&]{return started || done;}),"cloud startup timed out"); return started && !done;
    }
    bool enqueue(string data, size_t frames, bool finish=false) {
        std::lock_guard lock(mutex); if (done || finishing) return false;
        if (!queue.fits(frames)) { errno = ENOBUFS; return false; }
        if (!frames && !finish) return true;
        queue.push(std::move(data), frames);
        finishing=finish; eventfd_write(wake,1); return true;
    }
    void flush() {
        enqueue(aliyun ? frame(1,command(true)) : frame(2,packet(0x22,{})),0,true);
        std::unique_lock lock(mutex);
        if (!changed.wait_for(lock,5s,[&]{return done;})) { stop=true; eventfd_write(wake,1); throw std::runtime_error("cloud finish timed out"); }
        require(success,"cloud recognition failed");
    }
};
} // namespace
struct Asr::Impl {
    Callback emit;
    SHERPA_HANDLE(OnlineRecognizer) online;
    SHERPA_HANDLE(OnlineStream) stream;
    SHERPA_HANDLE(OfflineRecognizer) offline;
    SHERPA_HANDLE(VoiceActivityDetector) vad;
    std::array<float,512> window{};
    size_t used=0;
    string partial;
    std::unique_ptr<Cloud> cloud;

    bool open(const AsrConfig& c) {
        Models m(c); string absent=missing(c,m); require(absent.empty(),"missing: "+absent);
        int mode=scheme(c.profile);
        if (mode==4) { cloud=std::make_unique<Cloud>(c.profile=="cloud-aliyun",emit); return cloud->start(); }
        if (mode==2 || mode==3) {
            const bool rknn=mode==2;
            SherpaOnnxOfflineRecognizerConfig cfg{}; cfg.feat_config={RATE,80}; cfg.decoding_method="greedy_search";
            auto& model=cfg.model_config; model.provider=rknn?"rknn":"cpu"; model.num_threads=rknn?1:c.threads; model.tokens=m.tokens.c_str();
            if (!m.predictor.empty()) m.model=m.encoder+","+m.predictor+","+m.decoder;
            if (c.profile=="vad-sensevoice" || c.profile=="rknn-sensevoice") model.sense_voice={m.model.c_str(),"auto",1};
            else model.paraformer.model=m.model.c_str();
            offline.reset(SherpaOnnxCreateOfflineRecognizer(&cfg)); if (!offline) return false;
            SherpaOnnxVadModelConfig v{}; v.silero_vad={m.silero.c_str(),0.5f,0.5f,0.25f,512,rknn?9.5f:15.0f};
            v.sample_rate=RATE; v.num_threads=1; v.provider=model.provider;
            vad.reset(SherpaOnnxCreateVoiceActivityDetector(&v,30.0f)); return bool(vad);
        }
        SherpaOnnxOnlineRecognizerConfig cfg{}; cfg.feat_config={RATE,80}; cfg.decoding_method="greedy_search";
        cfg.enable_endpoint=1; cfg.rule1_min_trailing_silence=2.4f; cfg.rule2_min_trailing_silence=0.8f; cfg.rule3_min_utterance_length=20;
        auto& model=cfg.model_config; model.provider="cpu"; model.num_threads=c.threads; model.tokens=m.tokens.c_str();
        if (m.joiner.empty()) model.paraformer={m.encoder.c_str(),m.decoder.c_str()};
        else model.transducer={m.encoder.c_str(),m.decoder.c_str(),m.joiner.c_str()};
        online.reset(SherpaOnnxCreateOnlineRecognizer(&cfg)); if (!online) return false;
        stream.reset(SherpaOnnxCreateOnlineStream(online.get())); return bool(stream);
    }
    void decode(bool finish) {
        auto r=online.get(); auto s=stream.get();
        while (SherpaOnnxIsOnlineStreamReady(r,s)) SherpaOnnxDecodeOnlineStream(r,s);
        SHERPA_HANDLE(OnlineRecognizerResult) result(SherpaOnnxGetOnlineStreamResult(r,s));
        string text=result->text;
        if (!finish && !text.empty() && text!=partial) emit({text,false});
        partial=text;
        if (finish || SherpaOnnxOnlineStreamIsEndpoint(r,s)) {
            if (!text.empty()) emit({text,true});
            partial.clear();
            if (finish) stream.reset(SherpaOnnxCreateOnlineStream(r));
            else SherpaOnnxOnlineStreamReset(r,s);
        }
    }
    void drain() {
        while (!SherpaOnnxVoiceActivityDetectorEmpty(vad.get())) {
            SHERPA_HANDLE(SpeechSegment) seg(SherpaOnnxVoiceActivityDetectorFront(vad.get()));
            SHERPA_HANDLE(OfflineStream) s(SherpaOnnxCreateOfflineStream(offline.get()));
            SherpaOnnxAcceptWaveformOffline(s.get(),RATE,seg->samples,seg->n);
            SherpaOnnxDecodeOfflineStream(offline.get(),s.get());
            SHERPA_HANDLE(OfflineRecognizerResult) result(SherpaOnnxGetOfflineStreamResult(s.get()));
            string text=result->text; auto first=text.find_first_not_of(" \t\r\n");
            if (first!=string::npos) emit({text.substr(first,text.find_last_not_of(" \t\r\n")-first+1),true});
            seg.reset(); SherpaOnnxVoiceActivityDetectorPop(vad.get());
        }
    }
};
Asr::Asr()=default;
Asr::~Asr()=default;
void Asr::close() { impl_.reset(); }
bool Asr::open(const AsrConfig& cfg, Callback on_event) {
    close(); auto impl=std::make_unique<Impl>(); impl->emit=std::move(on_event);
    try { if (!impl->open(cfg)) return false; }
    catch (const std::exception& e) { std::fprintf(stderr,"ASR: %s\n",e.what()); return false; }
    impl_=std::move(impl); return true;
}
bool Asr::feed(const float* pcm, size_t frames) {
    if (!impl_) return false;
    auto& i=*impl_;
    if (i.cloud) {
        if (frames > microduck::speech::max_audio_frames) { errno = ENOBUFS; return false; }
        string data(2*frames,'\0');
        for (size_t j=0;j<frames;++j) {
            auto sample=uint16_t(int(std::clamp(pcm[j]*32768.0f,-32768.0f,32767.0f)));
            data[2*j]=char(sample); data[2*j+1]=char(sample>>8);
        }
        return i.cloud->enqueue(frame(2,i.cloud->aliyun ? std::move(data) : packet(0x20,data)), frames);
    }
    while (frames) {
        size_t n=std::min<size_t>(frames,i.vad ? i.window.size()-i.used : INT32_MAX);
        if (i.vad) {
            std::copy_n(pcm,n,i.window.data()+i.used); i.used+=n;
            if (i.used==i.window.size()) { SherpaOnnxVoiceActivityDetectorAcceptWaveform(i.vad.get(),i.window.data(),512); i.used=0; i.drain(); }
        } else { SherpaOnnxOnlineStreamAcceptWaveform(i.stream.get(),RATE,pcm,n); i.decode(false); }
        pcm+=n; frames-=n;
    }
    return true;
}
void Asr::flush() {
    if (!impl_) return;
    auto& i=*impl_;
    if (i.cloud) {
        try { i.cloud->flush(); }
        catch (const std::exception& e) { std::fprintf(stderr,"ASR: %s\n",e.what()); }
        return;
    }
    if (i.vad) {
        if (i.used) {
            std::fill(i.window.begin()+i.used,i.window.end(),0);
            SherpaOnnxVoiceActivityDetectorAcceptWaveform(i.vad.get(),i.window.data(),512); i.used=0;
        }
        SherpaOnnxVoiceActivityDetectorFlush(i.vad.get()); i.drain();
        SherpaOnnxVoiceActivityDetectorReset(i.vad.get());
    } else {
        static constexpr float tail[6400]{};
        SherpaOnnxOnlineStreamAcceptWaveform(i.stream.get(),RATE,tail,6400);
        SherpaOnnxOnlineStreamInputFinished(i.stream.get()); i.decode(true);
    }
}
void Asr::reset() {
    if (!impl_) return;
    auto& i=*impl_;
    if (i.cloud) return;
    if (i.vad) {
        i.used=0;
        SherpaOnnxVoiceActivityDetectorReset(i.vad.get());
    } else if (i.online) {
        i.partial.clear();
        i.stream.reset(SherpaOnnxCreateOnlineStream(i.online.get()));
    }
}

#ifdef ASR_CLI
#include <microduck/mic.hpp>
namespace {
volatile sig_atomic_t stopping=0;
void interrupted(int) { stopping=1; }
struct Decimator {
    std::array<float,8> history{};
    void convert(const float* in, size_t n, float* out) {
        constexpr float taps[]={-0.00581776f,0,0.07821036f,0.25155004f,0.35211472f};
        for (size_t i=0;i<n;i+=3) {
            auto at=[&](int lag){ return i>=size_t(lag) ? in[i-lag] : history[8+i-lag]; };
            float v=taps[4]*at(4);
            for (int k=0;k<4;++k) v+=taps[k]*(at(k)+at(8-k));
            *out++=v;
        }
        if (n<8) std::move(history.begin()+n,history.end(),history.begin());
        size_t keep=std::min<size_t>(8,n); std::copy_n(in+n-keep,keep,history.end()-keep);
    }
};
std::vector<float> wav(const char* path, double& duration) {
    Owned<const SherpaOnnxMultiChannelWave,SherpaOnnxFreeMultiChannelWave> w(SherpaOnnxReadWaveMultiChannel(path));
    require(w && w->num_samples>0 && w->sample_rate>0 && (w->num_channels==1 || w->num_channels==2),"expected mono or stereo PCM16 WAV");
    size_t n=w->num_samples; int rate=w->sample_rate; duration=double(n)/rate;
    std::vector<float> mono(w->samples[0],w->samples[0]+n);
    if (w->num_channels==2) for (size_t i=0;i<n;++i) mono[i]=(mono[i]+w->samples[1][i])*0.5f;
    if (rate==Asr::RATE) return mono;
    std::vector<float> out((n*Asr::RATE+rate-1)/rate);
    if (rate==48000) Decimator{}.convert(mono.data(),n,out.data());
    else for (size_t i=0;i<out.size();++i) {
        double pos=double(i)*rate/Asr::RATE; size_t a=size_t(pos);
        out[i]=mono[a]+(pos-a)*(mono[std::min(a+1,n-1)]-mono[a]);
    }
    return out;
}
double ms(Clock::duration d) { return std::chrono::duration<double,std::milli>(d).count(); }
double peak_mb() {
    std::ifstream status("/proc/self/status");
    for (string line;std::getline(status,line);)
        if (line.compare(0,6,"VmHWM:")==0) return std::stod(line.substr(6))/1024;
    return 0;
}
int benchmark(const AsrConfig& cfg, char** paths, int count, bool batch) {
    string transcript,partial;
    Clock::time_point first{};
    Asr asr;
    auto collect=[&](const AsrEvent& e){
        if (first==Clock::time_point{}) first=Clock::now();
        if (cfg.profile=="cloud-doubao") transcript=e.text;
        else if (e.is_final) {
            auto ascii_alnum=[](unsigned char c){ return c < 128 && std::isalnum(c); };
            if (!transcript.empty() && !e.text.empty() && ascii_alnum(transcript.back()) && ascii_alnum(e.text.front()))
                transcript+=' ';
            transcript+=e.text; partial.clear();
        } else partial=e.text;
    };
    double load=0, total_dur=0, total_compute=0;
    const bool cloud=scheme(cfg.profile)==4;
    for (int file=0;file<count;++file) {
        double dur;
        auto audio=wav(paths[file],dur);
        transcript.clear(); partial.clear(); first={};
        if (file==0 || cloud) {
            auto loading=Clock::now();
            if (!asr.open(cfg,collect)) return 1;
            load=ms(Clock::now()-loading);
            if (batch && file==0) {
                std::printf("LOAD: profile=%s load=%.1fms\n",cfg.profile.c_str(),load);
                std::fflush(stdout);
            }
        }
        auto start=Clock::now();
        for (size_t i=0;i<audio.size();i+=1600)
            require(asr.feed(audio.data()+i,std::min<size_t>(1600,audio.size()-i)),"audio feed failed");
        asr.flush();
        auto end=Clock::now();
        if (cloud || !batch) asr.close();
        double compute=ms(end-start), ttft=ms((first==Clock::time_point{}?end:first)-start);
        double rtf=compute/(1000*dur);
        string text=transcript+partial;
        if (batch) {
            string path=paths[file];
            auto name=path.substr(path.find_last_of("/\\")+1);
            for (char& c:text) if (c=='\n' || c=='\r') c=' ';
            std::printf("FILE: %s dur=%.3fs ttft=%.1fms compute=%.1fms rtf=%.4f text=%s\n",
                        name.c_str(),dur,ttft,compute,rtf,text.c_str());
            std::fflush(stdout);
        } else {
            std::printf("TEXT: %s\nSTATS: profile=%s dur=%.3fs load=%.1fms ttft=%.1fms compute=%.1fms rtf=%.4f peak_mb=%.1f\n",
                        text.c_str(),cfg.profile.c_str(),dur,load,ttft,compute,rtf,peak_mb());
        }
        total_dur+=dur; total_compute+=compute;
    }
    if (batch)
        std::printf("SUMMARY: profile=%s files=%d total_dur=%.3fs total_compute=%.1fms avg_rtf=%.4f peak_mb=%.1f\n",
                    cfg.profile.c_str(),count,total_dur,total_compute,total_compute/(1000*total_dur),peak_mb());
    return 0;
}
int live(const AsrConfig& cfg, float gain) {
    Asr asr;
    std::printf("[ASR] loading %s...\n",cfg.profile.c_str()); std::fflush(stdout);
    if (!asr.open(cfg,[](const AsrEvent& e){
        std::printf(e.is_final?"\r[FINAL] %s\x1b[K\n":"\r[LIVE] %s\x1b[K",e.text.c_str()); std::fflush(stdout);
    })) return 1;
    Microphone mic; require(mic.open("MicroDuck"),"cannot open MicroDuck microphone");
    struct sigaction sa{}; sa.sa_handler=interrupted; sigemptyset(&sa.sa_mask);
    sigaction(SIGINT,&sa,nullptr); sigaction(SIGTERM,&sa,nullptr);
    std::printf("[ASR] ready: profile=%s threads=%d gain=%gx (Ctrl+C to stop)\n",
                cfg.profile.c_str(),scheme(cfg.profile)==2?1:cfg.threads,gain);
    std::fflush(stdout);
    float input[4800],output[1600]; Decimator fir;
    while (!stopping) {
        if (!mic.read(input,4800)) { require(stopping,"microphone read failed"); break; }
        fir.convert(input,4800,output);
        for (float& sample:output) sample=std::clamp(sample*gain,-1.0f,1.0f);
        require(asr.feed(output,1600),"audio feed failed");
    }
    asr.flush(); return 0;
}
}
int main(int argc,char** argv) try {
    AsrConfig cfg; string cmd=argc>1?argv[1]:"";
    if (cmd=="list" && argc==2) {
        for (auto p:profiles) { cfg.profile=p; std::printf("%-22s scheme=%d [%s]\n",p,scheme(p),missing(cfg,Models(cfg)).empty()?"OK":"MISSING"); }
        return 0;
    }
    require((cmd=="live" && argc>=3 && argc<=5) || (cmd=="wav" && (argc==4 || argc==5)) ||
            (cmd=="bench" && argc>=5),
            "usage: asrctl list | wav <profile> <path.wav> [threads] | live <profile> [threads] [gain] | bench <profile> <threads> <wav1> [wav2 ...]");
    cfg.profile=argv[2];
    int args=cmd=="wav"?4:3;
    if (argc>args) {
        const char* end=argv[args]+std::strlen(argv[args]); auto r=std::from_chars(argv[args],end,cfg.threads);
        require(r.ec==std::errc{} && r.ptr==end && cfg.threads>0,"threads must be a positive integer");
    }
    if (cmd=="bench") return benchmark(cfg,argv+4,argc-4,true);
    if (cmd=="wav") return benchmark(cfg,argv+3,1,false);
    float gain=16;
    if (argc==5) {
        char* end;
        gain=std::strtof(argv[4],&end);
        require(end!=argv[4] && !*end && std::isfinite(gain),"invalid gain");
    }
    return live(cfg,gain);
} catch (const std::exception& e) { std::fprintf(stderr,"ASR: %s\n",e.what()); return 1; }
#endif
