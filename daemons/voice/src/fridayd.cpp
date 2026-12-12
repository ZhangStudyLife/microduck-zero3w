#include <microduck/ipc/paths.hpp>
#include "audio_fe.hpp"
#include "audio_queue.hpp"
#include "ipc.hpp"
#include "kws_audio_gate.hpp"
#include "voice_logic.hpp"
#include <microduck/mic.hpp>
#include <microduck/speaker.hpp>
#include <microduck/doubao_asr.hpp>
#include <microduck/asr.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <charconv>
#include <chrono>
#include <climits>
#include <cmath>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <future>
#include <malloc.h>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <thread>
#include <unistd.h>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {
using namespace microduck::voice;
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

int64_t now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count();
}

double rss_mb() {
    std::ifstream f("/proc/self/status");
    string line;
    while (std::getline(f, line))
        if (line.compare(0, 6, "VmHWM:") == 0) return std::stol(line.substr(6)) / 1024.0;
    return 0;
}

bool env_nonempty(const char* name) {
    const char* v = std::getenv(name);
    return v && *v;
}

bool file_readable(const string& path) {
    return ::access(path.c_str(), R_OK) == 0;
}

int mem_avail_mb() {
    std::ifstream f("/proc/meminfo");
    string line;
    while (std::getline(f, line)) {
        if (line.compare(0, 13, "MemAvailable:") == 0) {
            try { return static_cast<int>(std::stol(line.substr(13)) / 1024); }
            catch (...) { return -1; }
        }
    }
    return -1;
}

struct KwsProbe {
    string id, family, reason;
    bool available = false;
    bool continuous_score = false;
    int mem_mb = 55;
    std::vector<string> keywords;
};

KwsProbe probe_kws_engine(const string& id, const string& models_dir, const string& custom_kw) {
    KwsProbe p;
    p.id = id;
    if (id == "tcn-friday") {
        p.family = "tcn";
        p.continuous_score = true;
        p.mem_mb = 30;
        p.keywords = {"Hey Friday"};
        string dir = models_dir + "/tcn_friday/";
        p.available = file_readable(dir + "melspectrogram.onnx") && file_readable(dir + "hey_friday.onnx");
        if (!p.available) p.reason = "缺少 TCN 模型文件";
        return p;
    }
    p.family = "sherpa";
    p.continuous_score = false;
    bool en = id == "sherpa-en-int8" || id == "sherpa-en-fp32";
    bool c8 = id == "sherpa-zhen-c8-int8" || id == "sherpa-zhen-c8-fp32";
    bool quant = id.size() >= 4 && id.substr(id.size() - 4) == "int8";
    p.mem_mb = quant ? (c8 ? 52 : 55) : (c8 ? 58 : 62);
    string dir = models_dir + (en ? "/sherpa_en/" : "/sherpa_zhen/");
    string suffix = "-epoch-" + string(en ? "12" : "13") + "-avg-2-chunk-" + (c8 ? "8" : "16") + "-left-64";
    string ext = quant ? ".int8.onnx" : ".onnx";
    string enc = dir + "encoder" + suffix + ext;
    string dec = dir + "decoder" + suffix + (en ? ext : ".onnx");
    string join = dir + "joiner" + suffix + ext;
    string tokens = dir + "tokens.txt";
    string kw = custom_kw.empty() ? dir + "keywords.txt" : custom_kw;
    p.available = file_readable(enc) && file_readable(dec) && file_readable(join) &&
                  file_readable(tokens) && file_readable(kw);
    if (p.available) {
        p.keywords = read_keywords_file(kw);
        if (p.keywords.empty()) p.keywords = {"Hey Friday"};
    } else {
        p.reason = "缺少 Sherpa 模型文件";
    }
    return p;
}

struct AsrProbe {
    string id, mode, reason;
    bool available = false;
    bool streaming = true;
    bool supports_verify = false;
    bool uses_threads = false;
    int mem_mb = 5;
};

AsrProbe probe_asr_backend(const string& id, const string& models_dir) {
    AsrProbe p;
    p.id = id;
    if (id == "doubao-2.0") {
        p.mode = "cloud";
        p.streaming = true;
        p.supports_verify = true;
        p.uses_threads = false;
        p.mem_mb = 5;
        p.available = env_nonempty("DOUBAO_API_KEY");
        if (!p.available) p.reason = "未配置 DOUBAO_API_KEY";
        return p;
    }
    if (id == "cloud-aliyun") {
        p.mode = "cloud";
        p.streaming = true;
        p.supports_verify = false;
        p.uses_threads = false;
        p.mem_mb = 5;
        p.available = env_nonempty("DASHSCOPE_API_KEY");
        if (!p.available) p.reason = "未配置 DASHSCOPE_API_KEY";
        return p;
    }
    if (id == "cloud-doubao") {
        p.mode = "cloud";
        p.streaming = true;
        p.supports_verify = false;
        p.uses_threads = false;
        p.mem_mb = 5;
        p.available = env_nonempty("DOUBAO_APP_KEY") && env_nonempty("DOUBAO_ACCESS_KEY");
        if (!p.available) p.reason = "未配置 DOUBAO_APP/ACCESS_KEY";
        return p;
    }
    string dir = models_dir + "/" + id + "/";
    if (id == "cpu-zipformer-small" || id == "cpu-zipformer" || id == "cpu-paraformer") {
        p.mode = "cpu-stream";
        p.streaming = true;
        p.uses_threads = true;
        p.mem_mb = id == "cpu-zipformer-small" ? 106 : (id == "cpu-zipformer" ? 290 : 315);
        bool ok = file_readable(dir + "encoder.onnx") && file_readable(dir + "decoder.onnx") &&
                  file_readable(dir + "tokens.txt") &&
                  (id == "cpu-paraformer" || file_readable(dir + "joiner.onnx"));
        p.available = ok;
        if (!ok) p.reason = "缺少本地模型文件";
        return p;
    }
    if (id == "rknn-paraformer" || id == "rknn-sensevoice") {
        p.mode = "npu-vad";
        p.streaming = false;
        p.uses_threads = false;
        p.mem_mb = id == "rknn-paraformer" ? 749 : 360;
        bool ok = file_readable(models_dir + "/silero_vad.rknn") && file_readable(dir + "tokens.txt") &&
                  (id == "rknn-paraformer"
                       ? (file_readable(dir + "encoder.rknn") && file_readable(dir + "predictor.rknn") &&
                          file_readable(dir + "decoder.rknn"))
                       : file_readable(dir + "model.rknn"));
        p.available = ok;
        if (!ok) p.reason = "缺少 RKNN 模型文件";
        return p;
    }
    if (id == "vad-paraformer" || id == "vad-sensevoice") {
        p.mode = "cpu-vad";
        p.streaming = false;
        p.uses_threads = true;
        p.mem_mb = id == "vad-paraformer" ? 172 : 337;
        bool ok = file_readable(models_dir + "/silero_vad.onnx") && file_readable(dir + "tokens.txt") &&
                  file_readable(dir + "model.onnx");
        p.available = ok;
        if (!ok) p.reason = "缺少本地 VAD 模型文件";
        return p;
    }
    p.reason = "未知引擎";
    return p;
}

string capabilities_json(const Options& o) {
    static constexpr const char* kws_ids[] = {
        "sherpa-en-int8", "sherpa-en-fp32",
        "sherpa-zhen-c16-int8", "sherpa-zhen-c16-fp32",
        "sherpa-zhen-c8-int8", "sherpa-zhen-c8-fp32",
        "tcn-friday"
    };
    static constexpr const char* asr_ids[] = {
        "doubao-2.0", "cpu-zipformer-small", "cpu-zipformer", "cpu-paraformer",
        "rknn-paraformer", "rknn-sensevoice", "vad-paraformer", "vad-sensevoice",
        "cloud-aliyun", "cloud-doubao"
    };
    string s = "{\"mem_avail_mb\":" + std::to_string(mem_avail_mb()) + ",\"kws\":[";
    bool first = true;
    for (const char* id : kws_ids) {
        auto p = probe_kws_engine(id, o.kws.models_dir, o.kws.keywords_file);
        if (!first) s += ",";
        first = false;
        s += "{\"id\":" + quote(p.id) +
             ",\"family\":" + quote(p.family) +
             ",\"available\":" + (p.available ? "true" : "false") +
             ",\"continuous_score\":" + (p.continuous_score ? "true" : "false") +
             ",\"mem_mb\":" + std::to_string(p.mem_mb) +
             ",\"reason\":" + quote(p.reason) + ",\"keywords\":[";
        for (size_t i = 0; i < p.keywords.size(); ++i) {
            if (i) s += ",";
            s += quote(p.keywords[i]);
        }
        s += "]}";
    }
    s += "],\"asr\":[";
    first = true;
    for (const char* id : asr_ids) {
        auto p = probe_asr_backend(id, o.asr_models_dir);
        if (!first) s += ",";
        first = false;
        s += "{\"id\":" + quote(p.id) +
             ",\"mode\":" + quote(p.mode) +
             ",\"available\":" + (p.available ? "true" : "false") +
             ",\"streaming\":" + (p.streaming ? "true" : "false") +
             ",\"supports_verify\":" + (p.supports_verify ? "true" : "false") +
             ",\"uses_threads\":" + (p.uses_threads ? "true" : "false") +
             ",\"mem_mb\":" + std::to_string(p.mem_mb) +
             ",\"reason\":" + quote(p.reason) + "}";
    }
    s += "]}";
    return s;
}

Options parse(int argc, char** argv) {
    if (argc < 2 || (string(argv[1]) != "bench" && string(argv[1]) != "live"))
        throw std::runtime_error("usage: fridayd bench ENGINE [options] WAV... | live [ENGINE] [options]");
    Options o;
    o.bench = string(argv[1]) == "bench";
    int i = 2;
    if (i < argc && argv[i][0] != '-') o.kws.engine = argv[i++];
    else if (o.bench) throw std::runtime_error("bench requires ENGINE");
    if (o.bench) { o.fe.gain = 1; o.fe.agc = false; }
    std::optional<bool> vad_override;
    bool explicit_config = false;
    while (i < argc) {
        string key = argv[i++];
        if (o.bench && key.compare(0, 2, "--") != 0) { o.files.push_back(key); continue; }
        if (i == argc) throw std::runtime_error("missing value for " + key);
        string v = argv[i++];
        auto bad = [&] { return std::runtime_error("invalid " + key + " " + v); };
        auto integer = [&](int min, int max) {
            size_t end;
            int n = std::stoi(v, &end);
            if (end != v.size() || n < min || n > max) throw bad();
            return n;
        };
        auto number = [&] {
            size_t end;
            float n = std::stof(v, &end);
            if (end != v.size() || !std::isfinite(n)) throw bad();
            return n;
        };
        if (key == "--models") o.kws.models_dir = v;
        else if (key == "--keywords") o.kws.keywords_file = v;
        else if (key == "--gain") o.fe.gain = number();
        else if (key == "--agc") o.fe.agc = integer(0, 1);
        else if (key == "--thresh") o.kws.threshold = number();
        else if (key == "--boost") o.kws.boost = number();
        else if (key == "--cons") o.kws.cons_frames = integer(1, INT_MAX);
        else if (key == "--threads") o.kws.threads = integer(1, 1);
        else if (key == "--vad") vad_override = integer(0, 1) != 0;
        else if (!o.bench && key == "--verify") o.verify = integer(0, 1);
        else if (!o.bench && key == "--ding") o.ding = integer(0, 1);
        else if (!o.bench && key == "--preroll") o.preroll = integer(0, INT_MAX);
        else if (!o.bench && key == "--hot") o.hot = integer(0, INT_MAX);
        else if (!o.bench && key == "--chunk") o.chunk = integer(1, PreRollRing::CAP / 16);
        else if (!o.bench && key == "--sock") o.sock = v;
        else if (!o.bench && key == "--card") o.card = v;
        else if (!o.bench && key == "--asr") o.asr_primary = v;
        else if (!o.bench && key == "--asr-models") o.asr_models_dir = v;
        else if (key == "--config") { o.config_path = v; explicit_config = true; }
        else throw std::runtime_error("unknown option: " + key);
    }
    if (!o.bench) load_config_file(o.config_path, o);
    else if (explicit_config) {
        Options file_options;
        load_config_file(o.config_path, file_options);
        o.vad = file_options.vad;
    }
    if (vad_override) o.vad.enabled = *vad_override;
    if (o.bench && o.files.empty()) throw std::runtime_error("bench requires WAV files");
    return o;
}

// RIFF and the target aarch64 Linux ABI are both little-endian.
struct Wav {
    std::ifstream in;
    uint32_t rate = 0;
    uint16_t channels = 0;
    uint64_t frames = 0;

    explicit Wav(const string& path) : in(path, std::ios::binary) {
        auto fail = [&] { return std::runtime_error("invalid PCM16 WAV: " + path); };
        char tag[4]{};
        auto id = [&] { in.read(tag, 4); return string(tag, 4); };
        auto u32 = [&] { uint32_t v{}; in.read(reinterpret_cast<char*>(&v), 4); return v; };
        auto u16 = [&] { uint16_t v{}; in.read(reinterpret_cast<char*>(&v), 2); return v; };
        if (!in || id() != "RIFF") throw fail();
        int64_t end = int64_t(u32()) + 8;
        if (id() != "WAVE") throw fail();
        std::streamoff data = -1;
        uint32_t bytes = 0;
        while (in && in.tellg() + std::streamoff(8) <= std::streampos(end)) {
            string type = id();
            uint32_t len = u32();
            auto pos = in.tellg();
            if (pos + std::streamoff(len) > std::streampos(end)) throw fail();
            if (type == "fmt ") {
                if (len < 16) throw fail();
                auto format = u16();
                channels = u16(); rate = u32(); u32();
                auto align = u16(), bits = u16();
                if (format == 0xfffe && len >= 40) {
                    in.seekg(pos + std::streamoff(24));
                    format = u32() == 1 ? 1 : 0;
                }
                if (format != 1 || bits != 16 || !rate || (channels != 1 && channels != 2)
                    || align != channels * 2) throw fail();
            } else if (type == "data") { data = pos; bytes = len; }
            if (channels && data >= 0) break;
            in.seekg(pos + std::streamoff(len) + std::streamoff(len % 2));
        }
        if (!in || !channels || data < 0 || bytes % (2 * channels)) throw fail();
        frames = bytes / (2 * channels);
        in.seekg(data);
    }

    float sample() {
        int16_t v[2]{};
        if (!in.read(reinterpret_cast<char*>(v), std::streamsize(channels) * 2))
            throw std::runtime_error("truncated WAV data");
        return channels == 2 ? (int(v[0]) + v[1]) / 65536.f : v[0] / 32768.f;
    }
};

int bench(const Options& o, KwsEngine& kws) {
    double total_s = 0, total_inf = 0;
    int total_hits = 0, hit_files = 0;
    for (const auto& file : o.files) {
        Wav wav(file);
        kws.reset();
        SoftAgc agc(o.fe);
        PreRollRing ring;
        KwsAudioGate audio_gate(o.vad);
        auto generation = audio_gate.generation();
        bool prime = true;
        uint64_t length = (wav.frames * 16000 + wav.rate - 1) / wav.rate;
        float a = wav.frames ? wav.sample() : 0, b = wav.frames > 1 ? wav.sample() : a;
        uint64_t source = 0, pos = 0;
        int hits = 0;
        int64_t first = -1;
        float peak = 0;
        double inf = 0;
        string kw = "-";
        while (pos < length + 6400) {
            float block[320]{};
            size_t n = std::min<uint64_t>(320, (pos < length ? length : length + 6400) - pos);
            for (size_t i = 0; pos < length && i < n; ++i) {
                uint64_t at = (pos + i) * wav.rate;
                while (source < at / 16000) {
                    ++source; a = b; b = source + 1 < wav.frames ? wav.sample() : a;
                }
                block[i] = a + (b - a) * (float(at % 16000) / 16000.f);
            }
            int16_t pcm[320];
            agc.process(block, pcm, n);
            pos += n;
            const auto start = Clock::now();
            ring.push(pcm, n);
            audio_gate.frame(block, n, pos);
            const auto reset_if_needed = [&] {
                if (generation == audio_gate.generation()) return;
                kws.reset();
                generation = audio_gate.generation();
                prime = true;
            };
            reset_if_needed();
            while (const auto count = audio_gate.read(ring, pcm, VadGate::frame_size)) {
                reset_if_needed();
                if (prime) {
                    kws.prime_silence(audio_gate.stream_offset(count));
                    prime = false;
                }
                KwsHit hit;
                float p;
                if (kws.feed(pcm, count, hit, &p)) {
                    if (!hits) { first = pos / 16; kw = hit.keyword; }
                    ++hits;
                }
                peak = std::max(peak, p);
            }
            inf += std::chrono::duration<double>(Clock::now() - start).count();
        }
        double sec = double(wav.frames) / wav.rate;
        std::printf("FILE=%s DUR_MS=%.0f HITS=%d FIRST_MS=%lld PEAK=%.3f KW=%s INF_MS=%.1f RTF=%.4f\n",
            file.c_str(), sec * 1000, hits, (long long)first, peak, kw.c_str(), inf * 1000, sec ? inf/sec : 0);
        total_s += sec; total_inf += inf; total_hits += hits; hit_files += hits > 0;
    }
    std::printf("SUMMARY engine=%s agc=%d gain=%g thresh=%g cons=%d files=%zu hit_files=%d total_hits=%d "
                "total_dur_s=%.2f total_inf_s=%.3f rtf=%.4f peak_mb=%.2f\n",
                o.kws.engine.c_str(), o.fe.agc, o.fe.gain, o.kws.effective_threshold(), o.kws.cons_frames,
                o.files.size(), hit_files, total_hits, total_s, total_inf, total_s ? total_inf/total_s : 0, rss_mb());
    return 0;
}

// Unified ASR adapter supporting both DoubaoAsr (v2.0) and local/cloud Asr profiles.
struct SlotLoadInfo {
    string state = "idle";  // "idle" | "loading" | "ready" | "error"
    string backend;
    int64_t elapsed_ms = 0;
    int64_t load_ms = -1;
    string error;
};

string load_info_json(const SlotLoadInfo& s) {
    return "{\"state\":" + quote(s.state) +
           ",\"backend\":" + quote(s.backend) +
           ",\"elapsed_ms\":" + std::to_string(s.elapsed_ms) +
           ",\"load_ms\":" + std::to_string(s.load_ms) +
           ",\"error\":" + quote(s.error) + "}";
}

// Asynchronous warm-cached ASR slot:
// - Local models (CPU/VAD/RKNN) pre-load once on a dedicated worker thread, stay warm across sessions,
//   and decode asynchronously without ever blocking fridayd's main loop or Doubao WebSocket.
// - Cloud models (doubao-2.0, cloud-*) keep zero RAM while idle and open/close per session.
class AsrSlot {
public:
    using Callback = std::function<void(const UnifiedResult&)>;

    AsrSlot() { worker_ = std::thread([this] { worker_loop(); }); }
    ~AsrSlot() {
        abort_session();
        {
            std::lock_guard lock(mu_);
            stop_worker_ = true;
            want_unload_ = true;
            ++config_ver_;
        }
        cv_.notify_all();
        done_cv_.notify_all();
        if (worker_.joinable()) worker_.join();
    }
    AsrSlot(const AsrSlot&) = delete;
    AsrSlot& operator=(const AsrSlot&) = delete;

    uint64_t dropped_frames() const {
        std::lock_guard lock(mu_);
        return dropped_frames_;
    }

    bool matches_target(const string& backend, int threads) const {
        std::lock_guard lock(mu_);
        if (backend.empty()) return target_backend_.empty() && loaded_backend_.empty() && !worker_loading_ && load_state_ == "idle";
        if (is_cloud_asr(backend)) {
            return target_backend_ == backend && loaded_backend_.empty() && !worker_loading_ && load_state_ == "ready";
        }
        return target_backend_ == backend && target_threads_ == threads &&
               (load_state_ == "loading" || (load_state_ == "ready" && loaded_backend_ == backend && loaded_threads_ == threads) ||
                load_state_ == "error");
    }

    bool is_unloaded() const {
        std::lock_guard lock(mu_);
        return loaded_backend_.empty() && !worker_loading_;
    }

    void request_unload() {
        abort_session();
        std::lock_guard lock(mu_);
        if (want_unload_ && target_backend_.empty()) {
            if (loaded_backend_.empty() && !worker_loading_ && load_state_ != "idle") {
                load_state_ = "idle";
                load_ms_ = -1;
                load_error_.clear();
                handled_ver_ = config_ver_;
            }
            return;
        }
        target_backend_.clear();
        target_threads_ = 0;
        want_unload_ = true;
        ++config_ver_;
        if (loaded_backend_.empty() && !worker_loading_) {
            load_state_ = "idle";
            load_ms_ = -1;
            load_error_.clear();
            handled_ver_ = config_ver_;
            return;
        }
        load_state_ = "loading";
        load_start_ms_ = now_ms();
        cv_.notify_all();
    }

    void request_prepare(const string& backend, const string& models_dir, int threads) {
        if (backend.empty()) {
            request_unload();
            return;
        }
        if (is_cloud_asr(backend)) {
            std::lock_guard lock(mu_);
            target_backend_ = backend;
            target_models_dir_ = models_dir;
            target_threads_ = 1;
            want_unload_ = !loaded_backend_.empty() || worker_loading_;
            ++config_ver_;
            if (!want_unload_) {
                load_state_ = "ready";
                load_ms_ = 0;
                load_error_.clear();
                handled_ver_ = config_ver_;
                load_event_dirty_ = true;
            } else {
                load_state_ = "loading";
                load_start_ms_ = now_ms();
                cv_.notify_all();
            }
            return;
        }
        std::lock_guard lock(mu_);
        if (loaded_backend_ == backend && loaded_threads_ == threads && load_state_ == "ready") {
            target_backend_ = backend;
            target_threads_ = threads;
            return;
        }
        target_backend_ = backend;
        target_models_dir_ = models_dir;
        target_threads_ = threads;
        want_unload_ = false;
        ++config_ver_;
        load_state_ = "loading";
        load_start_ms_ = now_ms();
        load_ms_ = -1;
        load_error_.clear();
        cv_.notify_all();
    }

    SlotLoadInfo load_info() const {
        std::lock_guard lock(mu_);
        SlotLoadInfo info;
        info.state = load_state_;
        info.backend = target_backend_;
        info.load_ms = load_ms_;
        info.error = load_error_;
        if (load_state_ == "loading") info.elapsed_ms = std::max<int64_t>(0, now_ms() - load_start_ms_);
        return info;
    }

    bool consume_load_event(SlotLoadInfo& out) {
        std::lock_guard lock(mu_);
        if (!load_event_dirty_) return false;
        load_event_dirty_ = false;
        out.state = load_state_;
        out.backend = target_backend_;
        out.load_ms = load_ms_;
        out.error = load_error_;
        return true;
    }

    bool start_session(const string& backend, const string& models_dir, int threads, Callback cb) {
        uint64_t gen = 0;
        {
            std::lock_guard lock(mu_);
            gen = ++session_gen_;
            session_backend_ = backend;
            definite_count_ = 0;
            cumulative_.clear();
            cb_ = std::move(cb);
            if (!is_cloud_asr(backend)) {
                if (loaded_backend_ != backend || load_state_ != "ready") {
                    session_backend_.clear();
                    cb_ = nullptr;
                    return false;
                }
                pcm_q_.clear();
                local_reset_needed_ = true;
                local_finish_req_ = false;
                local_session_active_ = true;
                session_is_cloud_ = false;
                cv_.notify_all();
                return true;
            }
            session_is_cloud_ = true;
            local_session_active_ = false;
            cloud_gen_.store(gen);
        }

        // Cloud session open (runs off main loop inside network future)
        std::lock_guard clock(cloud_mu_);
        doubao_.close();
        cloud_asr_.close();
        if (backend == "doubao-2.0") {
            active_cloud_doubao_ = true;
            return doubao_.open([this, gen](const DoubaoResult& r) {
                if (cloud_gen_.load() != gen) return;
                Callback fn;
                {
                    std::lock_guard lock(mu_);
                    if (session_gen_ != gen || !cb_) return;
                    fn = cb_;
                }
                UnifiedResult u;
                u.received_ms = now_ms();
                u.text = r.text;
                u.finalized = r.finalized;
                u.utterance = r.utterance;
                u.definite_count = r.definite_count;
                u.is_final = r.is_final;
                fn(u);
            });
        }
        active_cloud_doubao_ = false;
        AsrConfig cfg;
        cfg.profile = backend;
        cfg.models_dir = models_dir;
        cfg.threads = threads;
        return cloud_asr_.open(cfg, [this, gen](const AsrEvent& e) {
            if (cloud_gen_.load() != gen) return;
            Callback fn;
            UnifiedResult u;
            {
                std::lock_guard lock(mu_);
                if (session_gen_ != gen || !cb_) return;
                fn = cb_;
                u.received_ms = now_ms();
                if (e.is_final) {
                    ++definite_count_;
                    u.finalized = e.text;
                    if (!e.text.empty()) {
                        if (!cumulative_.empty()) cumulative_ += " ";
                        cumulative_ += e.text;
                    }
                    u.text = cumulative_;
                } else {
                    u.utterance = e.text;
                    u.text = cumulative_.empty() ? e.text : (cumulative_ + " " + e.text);
                }
                u.definite_count = definite_count_;
                u.is_final = e.is_final;
            }
            fn(u);
        });
    }

    bool feed(const int16_t* pcm16k, size_t frames) {
        bool cloud = false;
        {
            std::lock_guard lock(mu_);
            if (session_backend_.empty()) return true;
            cloud = session_is_cloud_;
            if (!cloud) {
                if (!local_session_active_) return false;
                dropped_frames_ += microduck::speech::append_local_audio(pcm_q_, pcm16k, frames);
                cv_.notify_one();
                return true;
            }
        }
        std::lock_guard clock(cloud_mu_);
        if (active_cloud_doubao_) return doubao_.feed(pcm16k, frames);
        cloud_fbuf_.resize(frames);
        for (size_t i = 0; i < frames; ++i) cloud_fbuf_[i] = pcm16k[i] / 32768.0f;
        return cloud_asr_.feed(cloud_fbuf_.data(), frames);
    }

    bool finish() {
        bool cloud = false;
        uint64_t gen = 0;
        {
            std::lock_guard lock(mu_);
            if (session_backend_.empty()) return true;
            cloud = session_is_cloud_;
            gen = session_gen_;
            if (!cloud) {
                if (!local_session_active_) return true;
                local_finish_req_ = true;
                cv_.notify_all();
            }
        }
        if (!cloud) {
            std::unique_lock lock(mu_);
            done_cv_.wait_for(lock, 6s, [&] {
                return session_gen_ != gen || local_finish_done_gen_ == gen || !local_session_active_;
            });
            return true;
        }
        std::lock_guard clock(cloud_mu_);
        if (active_cloud_doubao_) return doubao_.finish();
        cloud_asr_.flush();
        return true;
    }

    void abort_session() {
        bool close_cloud = false;
        {
            std::lock_guard lock(mu_);
            ++session_gen_;
            cloud_gen_.store(session_gen_);
            close_cloud = session_is_cloud_ && !session_backend_.empty();
            session_backend_.clear();
            cb_ = nullptr;
            if (local_session_active_) {
                local_session_active_ = false;
                local_finish_req_ = false;
                pcm_q_.clear();
                local_reset_needed_ = true;
                cv_.notify_all();
            }
        }
        done_cv_.notify_all();
        if (close_cloud) {
            std::lock_guard clock(cloud_mu_);
            doubao_.close();
            cloud_asr_.close();
        }
    }

    void close_all() {
        abort_session();
        request_unload();
    }

private:
    void worker_loop() {
        std::vector<float> chunk;
        chunk.reserve(3200);
        for (;;) {
            bool do_unload = false;
            bool do_load = false;
            string load_backend, load_mdir;
            int load_threads = 1;
            uint64_t load_ver = 0;
            bool do_reset = false;
            bool do_finish = false;
            uint64_t cur_gen = 0;
            chunk.clear();

            {
                std::unique_lock lock(mu_);
                cv_.wait(lock, [&] {
                    if (stop_worker_) return true;
                    if (handled_ver_ != config_ver_) return true;
                    if (local_reset_needed_ && !loaded_backend_.empty()) return true;
                    if (local_session_active_ && !loaded_backend_.empty() &&
                        (!pcm_q_.empty() || local_finish_req_)) return true;
                    return false;
                });
                if (stop_worker_) break;

                if (handled_ver_ != config_ver_) {
                    load_ver = config_ver_;
                    if (want_unload_ || target_backend_.empty() || is_cloud_asr(target_backend_)) {
                        do_unload = true;
                    } else if (loaded_backend_ != target_backend_ || loaded_threads_ != target_threads_) {
                        do_load = true;
                        load_backend = target_backend_;
                        load_mdir = target_models_dir_;
                        load_threads = target_threads_;
                        worker_loading_ = true;
                    } else {
                        handled_ver_ = load_ver;
                        load_state_ = "ready";
                    }
                } else if (local_reset_needed_ && !loaded_backend_.empty()) {
                    do_reset = true;
                    local_reset_needed_ = false;
                } else if (local_session_active_ && !loaded_backend_.empty()) {
                    cur_gen = session_gen_;
                    if (!pcm_q_.empty()) {
                        size_t n = std::min<size_t>(pcm_q_.size(), 1600);
                        chunk.assign(pcm_q_.begin(), pcm_q_.begin() + static_cast<std::ptrdiff_t>(n));
                        pcm_q_.erase(pcm_q_.begin(), pcm_q_.begin() + static_cast<std::ptrdiff_t>(n));
                    } else if (local_finish_req_) {
                        do_finish = true;
                        local_finish_req_ = false;
                    }
                }
            }

            if (do_unload) {
                local_asr_.close();
                ::malloc_trim(0);
                std::lock_guard lock(mu_);
                loaded_backend_.clear();
                loaded_threads_ = 0;
                worker_loading_ = false;
                if (config_ver_ == load_ver) {
                    handled_ver_ = load_ver;
                    if (is_cloud_asr(target_backend_)) {
                        load_state_ = "ready";
                        load_ms_ = 0;
                        load_error_.clear();
                    } else {
                        load_state_ = "idle";
                        load_ms_ = -1;
                        load_error_.clear();
                    }
                    load_event_dirty_ = true;
                }
                continue;
            }

            if (do_load) {
                local_asr_.close();
                ::malloc_trim(0);
                {
                    std::lock_guard lock(mu_);
                    loaded_backend_.clear();
                    loaded_threads_ = 0;
                }
                auto t0 = now_ms();
                AsrConfig cfg;
                cfg.profile = load_backend;
                cfg.models_dir = load_mdir;
                cfg.threads = load_threads;
                bool ok = local_asr_.open(cfg, [this](const AsrEvent& e) {
                    Callback fn;
                    UnifiedResult u;
                    {
                        std::lock_guard lock(mu_);
                        if (!local_session_active_ || !cb_) return;
                        fn = cb_;
                        u.received_ms = now_ms();
                        if (e.is_final) {
                            ++definite_count_;
                            u.finalized = e.text;
                            if (!e.text.empty()) {
                                if (!cumulative_.empty()) cumulative_ += " ";
                                cumulative_ += e.text;
                            }
                            u.text = cumulative_;
                        } else {
                            u.utterance = e.text;
                            u.text = cumulative_.empty() ? e.text : (cumulative_ + " " + e.text);
                        }
                        u.definite_count = definite_count_;
                        u.is_final = e.is_final;
                    }
                    fn(u);
                });
                int64_t elapsed = now_ms() - t0;
                bool superseded = false;
                {
                    std::lock_guard lock(mu_);
                    if (config_ver_ != load_ver || stop_worker_) {
                        superseded = true;
                    } else {
                        worker_loading_ = false;
                        handled_ver_ = load_ver;
                        load_ms_ = elapsed;
                        if (ok) {
                            loaded_backend_ = load_backend;
                            loaded_threads_ = load_threads;
                            load_state_ = "ready";
                            load_error_.clear();
                        } else {
                            load_state_ = "error";
                            load_error_ = "模型加载失败";
                        }
                        load_event_dirty_ = true;
                    }
                }
                if (superseded) {
                    local_asr_.close();
                    ::malloc_trim(0);
                    std::lock_guard lock(mu_);
                    worker_loading_ = false;
                }
                continue;
            }

            if (do_reset) {
                local_asr_.reset();
                continue;
            }

            if (!chunk.empty()) {
                local_asr_.feed(chunk.data(), chunk.size());
                continue;
            }

            if (do_finish) {
                local_asr_.flush();
                {
                    std::lock_guard lock(mu_);
                    if (session_gen_ == cur_gen) {
                        local_finish_done_gen_ = cur_gen;
                        local_session_active_ = false;
                    }
                }
                done_cv_.notify_all();
            }
        }
        local_asr_.close();
    }

    mutable std::mutex mu_;
    std::condition_variable cv_, done_cv_;
    std::thread worker_;

    string target_backend_, target_models_dir_;
    int target_threads_ = 0;
    bool want_unload_ = false;
    bool stop_worker_ = false;
    bool worker_loading_ = false;
    bool load_event_dirty_ = false;
    uint64_t config_ver_ = 0, handled_ver_ = 0;

    string loaded_backend_;
    int loaded_threads_ = 0;
    string load_state_ = "idle";
    int64_t load_start_ms_ = 0, load_ms_ = -1;
    string load_error_;

    uint64_t session_gen_ = 0;
    string session_backend_;
    int definite_count_ = 0;
    bool session_is_cloud_ = true;
    bool local_session_active_ = false;
    bool local_reset_needed_ = false;
    bool local_finish_req_ = false;
    uint64_t local_finish_done_gen_ = 0;
    std::deque<float> pcm_q_;
    uint64_t dropped_frames_ = 0;
    Callback cb_;
    string cumulative_;

    std::mutex cloud_mu_;
    std::atomic<uint64_t> cloud_gen_{0};
    bool active_cloud_doubao_ = true;
    DoubaoAsr doubao_;
    Asr cloud_asr_;
    std::vector<float> cloud_fbuf_;

    Asr local_asr_;
};

volatile sig_atomic_t interrupted = 0;
void interrupt(int) { interrupted = 1; }
struct Wake { uint64_t seq; int64_t time; KwsHit hit; bool manual; };

int live(Options& o, KwsEngine& kws) {
    Microphone mic;
    IpcServer ipc;
    if (!mic.open(o.card.c_str())) return 1;
    if (!ipc.open(o.sock)) { std::perror(o.sock.c_str()); return 1; }
    std::signal(SIGINT, interrupt);
    std::signal(SIGTERM, interrupt);

    PreRollRing ring;
    KwsAudioGate audio_gate(o.vad);
    std::mutex gate, kws_mutex, fe_mutex;
    std::condition_variable kws_ready, wake_ready;
    std::optional<Wake> pending;
    bool armed = true, kws_loading = false;
    std::uint64_t kws_frames = 0;
    bool fe_dirty = false;
    AudioFeConfig fe_pending = o.fe;
    std::atomic<bool> running{true}, capture_failed{false};
    std::atomic<int64_t> last_voice{0}, mute_until{0};
    std::atomic<int> live_rms_x1000{0}, live_gain_x100{int(o.fe.gain * 100)};
    std::atomic<int> kws_peak_x1000{0};
    const auto initial_generation = audio_gate.generation();

    auto stop_threads = [&] {
        {
            std::lock_guard lock(gate);
            running = false;
        }
        kws_ready.notify_one();
        wake_ready.notify_one();
    };

    auto audio = std::thread([&] {
        try {
            SoftAgc agc(o.fe);
            float raw[960], mono[320], rms;
            int16_t pcm[320];
            while (running.load()) {
                if (!mic.read(raw, 960)) {
                    if (interrupted || !running) break;
                    throw std::runtime_error("microphone read failed");
                }
                {
                    std::lock_guard lock(fe_mutex);
                    if (fe_dirty) {
                        agc.set_config(fe_pending);
                        fe_dirty = false;
                    }
                }
                decimate_48k_to_16k(raw, mono, 320);
                agc.process(mono, pcm, 320, &rms);
                auto now = now_ms();
                bool notify = false;
                {
                    std::lock_guard lock(gate);
                    const bool muted = now < mute_until.load();
                    if (muted) std::fill_n(pcm, 320, 0);
                    else if (rms > 0.045f) last_voice = now;
                    ring.push(pcm, 320);
                    const auto end = ring.write_seq();
                    notify = armed && !muted ? audio_gate.frame(mono, 320, end) : audio_gate.suspend(end);
                }
                if (notify) kws_ready.notify_one();
                live_rms_x1000 = std::lround(rms * 1000);
                live_gain_x100 = std::lround(agc.current_gain() * 100);
            }
        } catch (const std::exception& e) {
            std::fprintf(stderr, "capture: %s\n", e.what());
            capture_failed = true;
            stop_threads();
        }
    });
    struct Join {
        decltype(stop_threads)& stop;
        std::thread& thread;
        ~Join() { stop(); thread.join(); }
    } join{stop_threads, audio};

    std::thread kws_thread([&] {
        auto seen_generation = initial_generation;
        bool prime = true;
        int16_t buf[VadGate::frame_size];
        auto can_feed = [&] { return armed && now_ms() >= mute_until.load() && audio_gate.ready(); };
        try {
            while (true) {
                {
                    std::unique_lock lock(gate);
                    kws_ready.wait(lock, [&] {
                        return !running || (!kws_loading && (seen_generation != audio_gate.generation() || can_feed()));
                    });
                    if (!running) break;
                }
                std::lock_guard engine_lock(kws_mutex);
                std::unique_lock lock(gate);
                if (!running || kws_loading) continue;
                const auto n = can_feed() ? audio_gate.read(ring, buf, VadGate::frame_size) : 0;
                const auto generation = audio_gate.generation();
                const auto fed_end = audio_gate.cursor();
                const auto offset = audio_gate.stream_offset(n);
                lock.unlock();
                if (seen_generation != generation) {
                    kws.reset();
                    seen_generation = generation;
                    prime = true;
                }
                if (!n) continue;
                if (prime) {
                    kws.prime_silence(offset);
                    prime = false;
                }

                KwsHit hit;
                float peak = 0.0f;
                const bool detected = kws.feed(buf, n, hit, &peak);
                lock.lock();
                ++kws_frames;
                if (!armed || generation != audio_gate.generation() || now_ms() < mute_until.load()) continue;
                const int px = std::lround((detected ? hit.score : peak) * 1000);
                int cur = kws_peak_x1000.load();
                while (px > cur && !kws_peak_x1000.compare_exchange_weak(cur, px)) {}
                if (detected) {
                    pending = Wake{fed_end, now_ms(), std::move(hit), false};
                    armed = false;
                    wake_ready.notify_one();
                }
            }
        } catch (const std::exception& e) {
            std::fprintf(stderr, "kws: %s\n", e.what());
            capture_failed = true;
            stop_threads();
        }
    });
    Join kws_join{stop_threads, kws_thread};

    SessionTracker primary_tr, secondary_tr;
    AsrSlot primary_asr, secondary_asr;
    bool has_secondary = false;
    bool session_verify = false;
    bool session_active = false;
    std::future<std::pair<bool, bool>> network;
    std::future<std::pair<bool, int64_t>> kws_reload;
    KwsConfig kws_prev_cfg;
    int64_t kws_load_start = 0, kws_load_ms = 0;
    bool finishing = false;
    std::future<void> chime;
    SessionTiming timing;
    State& state = timing.state;
    Wake wake{};
    uint64_t cursor = 0;
    int64_t preroll_ms = 0, last_telemetry = 0, last_preload_warn = 0;
    int64_t last_connect_ms = -1, last_ttft_ms = -1, last_preroll_ms = -1;
    bool wake_stripped = false;
    bool ding_pending = false;
    std::vector<int16_t> packet(size_t(o.chunk) * 16);

    auto kws_load_info = [&] {
        SlotLoadInfo info;
        info.backend = o.kws.engine;
        if (kws_reload.valid()) {
            info.state = "loading";
            info.elapsed_ms = std::max<int64_t>(0, now_ms() - kws_load_start);
        } else {
            info.state = "ready";
            info.load_ms = kws_load_ms;
        }
        return info;
    };

    auto event = [&](const string& ev, const string& fields) {
        ipc.broadcast("{\"ts\":" + std::to_string(now_ms()) + ",\"ev\":" + quote(ev) + fields + "}");
    };
    auto log_ev = [&](const string& level, const string& tag, const string& msg) {
        event("log", ",\"level\":" + quote(level) + ",\"tag\":" + quote(tag) + ",\"msg\":" + quote(msg));
    };
    auto sync_preload = [&] {
        int p_threads = probe_asr_backend(o.asr_primary, o.asr_models_dir).uses_threads ? o.asr_threads : 1;
        int s_threads = (!o.asr_secondary.empty() && probe_asr_backend(o.asr_secondary, o.asr_models_dir).uses_threads) ? o.asr_threads : 1;
        bool p_ok = primary_asr.matches_target(o.asr_primary, p_threads);
        bool s_ok = secondary_asr.matches_target(o.asr_secondary, s_threads);
        if (!p_ok && !primary_asr.is_unloaded()) primary_asr.request_unload();
        if (!s_ok && !secondary_asr.is_unloaded()) secondary_asr.request_unload();
        if ((!p_ok && !primary_asr.is_unloaded()) || (!s_ok && !secondary_asr.is_unloaded())) return;
        if (!p_ok) primary_asr.request_prepare(o.asr_primary, o.asr_models_dir, p_threads);
        if (primary_asr.load_info().state == "loading") return;
        if (!s_ok) secondary_asr.request_prepare(o.asr_secondary, o.asr_models_dir, s_threads);
    };
    auto slots_ready = [&](string& why) -> bool {
        auto pi = primary_asr.load_info();
        if (pi.state == "loading" || pi.backend != o.asr_primary) {
            why = "主引擎 " + o.asr_primary + " 正在预加载，请稍候";
            return false;
        }
        if (pi.state == "error") {
            why = "主引擎 " + o.asr_primary + " 加载失败，请重新应用或切换引擎";
            return false;
        }
        if (!o.asr_secondary.empty()) {
            auto si = secondary_asr.load_info();
            if (si.state == "loading" || si.backend != o.asr_secondary) {
                why = "对比引擎 " + o.asr_secondary + " 正在预加载，请稍候";
                return false;
            }
            if (si.state == "error") {
                why = "对比引擎 " + o.asr_secondary + " 加载失败，请切换或关闭对比";
                return false;
            }
        }
        return true;
    };
    auto is_connecting = [&] {
        return state != IDLE && !session_active && !finishing && network.valid();
    };
    auto vad_fields = [&] {
        VadSnapshot vad{};
        std::uint64_t processed;
        {
            std::lock_guard lock(gate);
            vad = audio_gate.snapshot(!armed || now_ms() < mute_until.load());
            processed = kws_frames;
        }
        auto db = [](float rms) { return std::to_string(20 * std::log10(std::max(rms, 1e-6f))); };
        string fields = "\"vad_state\":" + quote(vad.state) +
                        ",\"vad_remaining_ms\":" + std::to_string(vad.remaining_ms) +
                        ",\"vad_triggers\":" + std::to_string(vad.triggers) +
                        ",\"kws_frames\":" + std::to_string(processed);
        if (vad.noise > 0) {
            fields += ",\"vad_dbfs\":" + db(vad.rms) + ",\"vad_noise_dbfs\":" + db(vad.noise) +
                      ",\"vad_ratio\":" + std::to_string(vad.rms / vad.noise);
        } else {
            fields += R"(,"vad_dbfs":null,"vad_noise_dbfs":null,"vad_ratio":null)";
        }
        return fields;
    };
    auto status_payload = [&] {
        double rms_db = 20 * std::log10(live_rms_x1000.load() / 1000.0 + 1e-6);
        bool verify_eff = o.verify && o.asr_primary == "doubao-2.0";
        auto pi = primary_asr.load_info();
        auto si = secondary_asr.load_info();
        auto ki = kws_load_info();
        return vad_fields() + ",\"state\":" + quote(state_names[state]) +
               ",\"connecting\":" + string(is_connecting() ? "true" : "false") +
               ",\"verify_effective\":" + string(verify_eff ? "true" : "false") +
               ",\"kws_load\":" + load_info_json(ki) +
               ",\"primary_load\":" + load_info_json(pi) +
               ",\"secondary_load\":" + load_info_json(si) +
               ",\"primary_dropped_frames\":" + std::to_string(primary_asr.dropped_frames()) +
               ",\"secondary_dropped_frames\":" + std::to_string(secondary_asr.dropped_frames()) +
               ",\"engine\":" + quote(o.kws.engine) +
               ",\"wakes\":" + std::to_string(timing.wakes) +
               ",\"rejects\":" + std::to_string(timing.rejects) +
               ",\"peak_mb\":" + std::to_string(rss_mb()) +
               ",\"rms_db\":" + std::to_string(rms_db) +
               ",\"last_connect_ms\":" + std::to_string(last_connect_ms) +
               ",\"last_ttft_ms\":" + std::to_string(last_ttft_ms) +
               ",\"last_preroll_ms\":" + std::to_string(last_preroll_ms) +
               ",\"config\":" + config_json(o) +
               ",\"capabilities\":" + capabilities_json(o);
    };
    auto transition = [&](State next, const string& fields = "") {
        state = next;
        event("state", ",\"v\":" + quote(state_names[state]) + fields);
    };
    auto emit_session_summary = [&](const string& reason) {
        if (primary_tr.backend.empty()) return;
        string p_text = primary_tr.final_text.empty() ? primary_tr.raw_text : primary_tr.final_text;
        string s_text = secondary_tr.final_text.empty() ? secondary_tr.raw_text : secondary_tr.final_text;
        string payload = ",\"reason\":" + quote(reason) +
            ",\"manual\":" + string(wake.manual ? "true" : "false") +
            ",\"verify_used\":" + string(session_verify ? "true" : "false") +
            ",\"kws_engine\":" + quote(o.kws.engine) +
            ",\"wake_keyword\":" + quote(wake.hit.keyword) +
            ",\"primary\":{\"backend\":" + quote(primary_tr.backend) +
                ",\"text\":" + quote(p_text) +
                ",\"ttft_ms\":" + std::to_string(primary_tr.ttft_ms) +
                ",\"connect_ms\":" + std::to_string(primary_tr.connect_ms) +
                ",\"total_ms\":" + std::to_string(now_ms() - wake.time) + "}";
        if (has_secondary && !secondary_tr.backend.empty()) {
            payload += ",\"secondary\":{\"backend\":" + quote(secondary_tr.backend) +
                ",\"text\":" + quote(s_text) +
                ",\"ttft_ms\":" + std::to_string(secondary_tr.ttft_ms) +
                ",\"connect_ms\":" + std::to_string(secondary_tr.connect_ms) +
                ",\"total_ms\":" + std::to_string(now_ms() - wake.time) + "}";
        }
        event("asr_session", payload);
    };
    auto idle = [&](const string& reason) {
        if (session_active) emit_session_summary(reason);
        session_active = false;
        session_verify = false;
        if (!network.valid() || finishing) {
            primary_asr.abort_session();
            secondary_asr.abort_session();
        }
        {
            std::lock_guard lock(gate);
            pending.reset();
            audio_gate.reset(ring.write_seq());
            armed = !kws_loading;
        }
        kws_ready.notify_one();
        transition(IDLE, ",\"reason\":" + quote(reason));
    };
    auto accept = [&](const string& stripped) {
        timing.record_wake();
        session_active = true;
        last_connect_ms = primary_tr.connect_ms;
        last_ttft_ms = primary_tr.ttft_ms;
        last_preroll_ms = preroll_ms;
        string extra = ",\"connect_ms\":" + std::to_string(primary_tr.connect_ms) +
              ",\"preroll_ms\":" + std::to_string(preroll_ms) + ",\"ttft_ms\":" +
              std::to_string(primary_tr.ttft_ms) + ",\"raw\":" + quote(primary_tr.raw_text) +
              ",\"backend\":" + quote(primary_tr.backend) +
              ",\"manual\":" + string(wake.manual ? "true" : "false");
        if (has_secondary && !secondary_tr.backend.empty()) {
            extra += ",\"secondary_backend\":" + quote(secondary_tr.backend) +
                     ",\"secondary_connect_ms\":" + std::to_string(secondary_tr.connect_ms);
        }
        event("wake_ok", extra);
        log_ev("info", "KWS", (wake.manual ? "手动唤醒就绪" : ("唤醒确认 (" + wake.hit.keyword + ")")) +
               " connect=" + std::to_string(primary_tr.connect_ms) + "ms" +
               (has_secondary ? (" / B=" + std::to_string(secondary_tr.connect_ms) + "ms") : "") +
               " preroll=" + std::to_string(preroll_ms) + "ms");
        if (state != LISTENING) transition(LISTENING);
        timing.restart_hot_window(now_ms(), o.hot);
        ding_pending = o.ding && stripped.empty();
    };
    auto drain = [&](bool burst) {
        uint64_t end = ring.write_seq();
        while (cursor < end && (burst || end - cursor >= packet.size())) {
            size_t n = ring.read_from(cursor, packet.data(), std::min<uint64_t>(packet.size(), end - cursor));
            if (!n) break;
            if (!primary_asr.feed(packet.data(), n)) return false;
            if (has_secondary && !secondary_asr.feed(packet.data(), n)) {
                log_ev("warn", "ASR", "对比引擎停止接收音频: " + secondary_tr.backend);
                secondary_asr.abort_session();
                has_secondary = false;
            }
        }
        return true;
    };
    auto process_slot = [&](SessionTracker& tr, const char* role, bool drive_sm) {
        std::vector<UnifiedResult> batch;
        { std::lock_guard lock(tr.mu); batch.swap(tr.results); }
        for (const auto& r : batch) {
            tr.raw_text = r.text;
            if (tr.ttft_ms < 0 && !tr.raw_text.empty()) {
                tr.ttft_ms = r.received_ms - wake.time;
                if (drive_sm) last_ttft_ms = tr.ttft_ms;
            }
            string stripped;
            if (drive_sm && state == VERIFYING) {
                if (r.received_ms - wake.time <= 2500 && match_and_strip_wake(tr.raw_text, stripped)) {
                    accept(stripped);
                } else if (!tr.raw_text.empty() && (r.definite_count > 0 || tr.raw_text.size() >= 18)) {
                    timing.record_rejection();
                    event("wake_rejected", ",\"text\":" + quote(tr.raw_text));
                    log_ev("warn", "KWS", "云端校验拦截误触: " + tr.raw_text);
                    idle("wake_rejected");
                    return false;
                } else {
                    continue;
                }
            }
            auto publish = [&](const char* kind, const string& text, const string& fields = "") {
                if (drive_sm) {
                    ding_pending = false;
                    timing.restart_hot_window(now_ms(), o.hot);
                }
                event(kind, ",\"role\":" + quote(role) + ",\"backend\":" + quote(tr.backend) +
                      ",\"text\":" + quote(text) + fields);
                std::printf("[%s:%s] %s\n", kind, tr.backend.c_str(), text.c_str());
                std::fflush(stdout);
            };
            if (r.definite_count > tr.definite) {
                tr.definite = r.definite_count;
                tr.previous.clear();
                if (!drive_sm || wake_stripped) stripped = r.finalized;
                else match_and_strip_wake(r.finalized, stripped);
                if (drive_sm) wake_stripped = true;
                if (!stripped.empty()) {
                    if (!tr.final_text.empty()) tr.final_text += " ";
                    tr.final_text += stripped;
                    publish("asr_final", stripped, ",\"connect_ms\":" + std::to_string(tr.connect_ms) +
                            ",\"ttft_ms\":" + std::to_string(tr.ttft_ms));
                    if (drive_sm && state == LISTENING) transition(HOT_WINDOW);
                }
            }
            if (!drive_sm || wake_stripped) stripped = r.utterance;
            else match_and_strip_wake(r.utterance, stripped);
            if (!stripped.empty() && stripped != tr.previous) publish("asr_partial", stripped);
            tr.previous = std::move(stripped);
        }
        return true;
    };

    auto transcripts = [&] {
        if (!process_slot(primary_tr, "primary", true)) return;
        if (has_secondary && state != IDLE) process_slot(secondary_tr, "secondary", false);
    };

    sync_preload();
    std::printf("[FRIDAY] ready: engine=%s asr=%s agc=%d gain=%g thresh=%g verify=%d hot_ms=%d sock=%s\n",
                o.kws.engine.c_str(), o.asr_primary.c_str(), o.fe.agc, o.fe.gain,
                o.kws.effective_threshold(), o.verify, o.hot, o.sock.c_str());
    std::fflush(stdout);

    while (!interrupted && running && !capture_failed) {
        sync_preload();
        SlotLoadInfo ev_info;
        bool load_changed = false;
        if (primary_asr.consume_load_event(ev_info)) {
            load_changed = true;
            if (ev_info.state == "ready" && ev_info.load_ms > 0) {
                char buf[160];
                std::snprintf(buf, sizeof(buf), "主引擎 %s 预加载完成 (%.1fs)",
                              ev_info.backend.c_str(), ev_info.load_ms / 1000.0);
                log_ev("info", "ASR", buf);
            } else if (ev_info.state == "error") {
                log_ev("error", "ASR", "主引擎 " + ev_info.backend + " 加载失败: " + ev_info.error);
            }
        }
        if (secondary_asr.consume_load_event(ev_info)) {
            load_changed = true;
            if (ev_info.state == "ready" && ev_info.load_ms > 0) {
                char buf[160];
                std::snprintf(buf, sizeof(buf), "对比引擎 %s 预加载完成 (%.1fs)",
                              ev_info.backend.c_str(), ev_info.load_ms / 1000.0);
                log_ev("info", "ASR", buf);
            } else if (ev_info.state == "error") {
                log_ev("error", "ASR", "对比引擎 " + ev_info.backend + " 加载失败: " + ev_info.error);
            }
        }
        if (kws_reload.valid() && kws_reload.wait_for(0ms) == std::future_status::ready) {
            auto [ok, elapsed] = kws_reload.get();
            load_changed = true;
            if (ok) {
                kws_load_ms = elapsed;
                char buf[160];
                std::snprintf(buf, sizeof(buf), "唤醒模型 %s 加载完成 (%.1fs)",
                              o.kws.engine.c_str(), elapsed / 1000.0);
                log_ev("info", "KWS", buf);
            } else {
                log_ev("error", "KWS", "切换唤醒模型失败，已回退: " + kws_prev_cfg.engine);
                o.kws = kws_prev_cfg;
            }
            {
                std::lock_guard lock(gate);
                kws_loading = false;
                audio_gate.reset(ring.write_seq());
                armed = (state == IDLE);
            }
            kws_ready.notify_one();
        }
        if (load_changed) {
            ipc.broadcast("{\"ts\":" + std::to_string(now_ms()) + ",\"ev\":\"status\"," + status_payload() + "}");
        }

        ipc.poll([&](int fd, const string& line) {
            auto start = line.find_first_not_of(" \t\r");
            if (start == string::npos) return;
            auto plain = line.substr(start, line.find_last_not_of(" \t\r") - start + 1);
            string cmd;
            std::unordered_map<string, string> kv;
            if (!plain.empty() && plain[0] == '{') {
                kv = parse_flat_json(plain);
                auto it = kv.find("cmd");
                if (it != kv.end()) cmd = it->second;
            } else {
                for (const string c : {"status", "wake", "stop", "save", "quit"}) {
                    if (plain == c || line.find(quote(c)) != string::npos) { cmd = c; break; }
                }
            }
            if (cmd == "status") {
                ipc.send_line(fd, "{\"ev\":\"status\"," + status_payload() + "}");
            } else if (cmd == "set") {
                Options next = o;
                bool kws_changed = false, fe_changed = false;
                string err;
                apply_kv(kv, next, kws_changed, fe_changed, err);
                if (!err.empty()) {
                    ipc.send_line(fd, "{\"ev\":\"set\",\"ok\":false,\"error\":" + quote(err) + "}");
                    return;
                }
                auto p_probe = probe_asr_backend(next.asr_primary, next.asr_models_dir);
                if (!p_probe.available) {
                    ipc.send_line(fd, "{\"ev\":\"set\",\"ok\":false,\"error\":" + quote("主引擎不可用: " + p_probe.reason) + "}");
                    return;
                }
                if (!next.asr_secondary.empty()) {
                    auto s_probe = probe_asr_backend(next.asr_secondary, next.asr_models_dir);
                    if (!s_probe.available) {
                        ipc.send_line(fd, "{\"ev\":\"set\",\"ok\":false,\"error\":" + quote("对比引擎不可用: " + s_probe.reason) + "}");
                        return;
                    }
                    if (p_probe.mode != "cloud" && s_probe.mode != "cloud" &&
                        p_probe.mem_mb + s_probe.mem_mb > 350) {
                        ipc.send_line(fd, "{\"ev\":\"set\",\"ok\":false,\"error\":\"双本地重模型同时加载将超出 Zero 3W 内存限制\"}");
                        return;
                    }
                }
                if (kws_changed) {
                    if (kws_reload.valid()) {
                        ipc.send_line(fd, "{\"ev\":\"set\",\"ok\":false,\"error\":\"唤醒模型切换中，请稍候\"}");
                        return;
                    }
                    auto k_probe = probe_kws_engine(next.kws.engine, next.kws.models_dir, next.kws.keywords_file);
                    if (!k_probe.available) {
                        ipc.send_line(fd, "{\"ev\":\"set\",\"ok\":false,\"error\":" + quote("唤醒模型不可用: " + k_probe.reason) + "}");
                        return;
                    }
                    {
                        std::lock_guard lock(gate);
                        kws_loading = true;
                        armed = false;
                        pending.reset();
                    }
                    kws_prev_cfg = o.kws;
                    kws_load_start = now_ms();
                    KwsConfig next_kws = next.kws;
                    KwsConfig prev_kws = o.kws;
                    kws_reload = std::async(std::launch::async, [&kws, &kws_mutex, next_kws, prev_kws] {
                        auto t0 = now_ms();
                        std::lock_guard engine_lock(kws_mutex);
                        kws.close();
                        ::malloc_trim(0);
                        bool ok = kws.open(next_kws);
                        if (!ok && !kws.open(prev_kws)) throw std::runtime_error("cannot restore previous KWS engine");
                        return std::make_pair(ok, now_ms() - t0);
                    });
                }
                if (fe_changed) {
                    std::lock_guard lock(fe_mutex);
                    fe_pending = next.fe;
                    fe_dirty = true;
                }
                if (!(next.vad == o.vad)) {
                    {
                        std::lock_guard lock(gate);
                        audio_gate.set_config(next.vad, ring.write_seq());
                        if (state == IDLE) {
                            pending.reset();
                            armed = !kws_loading;
                        }
                    }
                    kws_ready.notify_one();
                }
                if (state != IDLE) idle("config_changed");
                o = std::move(next);
                sync_preload();
                log_ev("info", "SYS", "配置已更新: kws=" + o.kws.engine + " asr=" + o.asr_primary +
                       (o.asr_secondary.empty() ? "" : " vs " + o.asr_secondary) +
                       (o.verify && o.asr_primary == "doubao-2.0" ? " (云端校验开)" : " (直通无校验)"));
                ipc.send_line(fd, "{\"ev\":\"set\",\"ok\":true," + status_payload() + "}");
                ipc.broadcast("{\"ts\":" + std::to_string(now_ms()) + ",\"ev\":\"status\"," + status_payload() + "}");
            } else if (cmd == "save") {
                bool ok = save_config_file(o.config_path, o);
                ipc.send_line(fd, string("{\"ev\":\"save\",\"ok\":") + (ok ? "true}" : "false,\"error\":\"io_error\"}"));
                log_ev(ok ? "info" : "error", "SYS", ok ? ("配置已保存到 " + o.config_path) : "保存配置失败");
            } else if (cmd == "quit") {
                ipc.send_line(fd, "{\"ev\":\"quit\",\"ok\":true}");
                stop_threads();
            } else if (cmd == "stop") {
                ipc.send_line(fd, "{\"ev\":\"stop\",\"ok\":true}");
                if (state != IDLE) idle("stop");
            } else if (cmd == "wake") {
                string why;
                if (state != IDLE || network.valid()) {
                    ipc.send_line(fd, "{\"ev\":\"wake\",\"ok\":false,\"error\":\"busy\"}");
                } else if (!slots_ready(why)) {
                    ipc.send_line(fd, "{\"ev\":\"wake\",\"ok\":false,\"error\":" + quote(why) + "}");
                } else {
                    std::lock_guard lock(gate);
                    pending = Wake{ring.write_seq(), now_ms(), {"manual", 1.0f}, true};
                    armed = false;
                    ipc.send_line(fd, "{\"ev\":\"wake\",\"ok\":true}");
                    log_ev("info", "SYS", "手动触发唤醒");
                }
            }
        });
        if (!running || interrupted) break;

        auto now = now_ms();
        if (ipc.has_clients() && now - last_telemetry >= 120) {
            last_telemetry = now;
            double rms_db = 20 * std::log10(live_rms_x1000.load() / 1000.0 + 1e-6);
            int peak_x = kws_peak_x1000.exchange(0);
            auto pi = primary_asr.load_info();
            auto si = secondary_asr.load_info();
            auto ki = kws_load_info();
            char tbuf[600];
            int tn = std::snprintf(
                tbuf, sizeof(tbuf),
                "{\"ts\":%lld,\"ev\":\"telemetry\",\"state\":%s,\"connecting\":%s,\"rms_db\":%.1f,\"kws_score\":%.3f,\"gain\":%.1f,"
                "\"k_load\":%s,\"k_load_ms\":%lld,\"p_load\":%s,\"p_load_ms\":%lld,\"s_load\":%s,\"s_load_ms\":%lld,",
                static_cast<long long>(now), quote(state_names[state]).c_str(),
                is_connecting() ? "true" : "false",
                rms_db, peak_x / 1000.0, live_gain_x100.load() / 100.0,
                quote(ki.state).c_str(), static_cast<long long>(ki.state == "loading" ? ki.elapsed_ms : ki.load_ms),
                quote(pi.state).c_str(), static_cast<long long>(pi.state == "loading" ? pi.elapsed_ms : pi.load_ms),
                quote(si.state).c_str(), static_cast<long long>(si.state == "loading" ? si.elapsed_ms : si.load_ms));
            if (tn > 0 && static_cast<size_t>(tn) < sizeof(tbuf))
                ipc.broadcast(string(tbuf, static_cast<size_t>(tn)) + vad_fields() + "}");
        }

        std::optional<Wake> next;
        if (!network.valid()) { std::lock_guard lock(gate); next.swap(pending); }
        if (next) {
            string why;
            if (!slots_ready(why)) {
                if (now_ms() - last_preload_warn >= 2000) {
                    last_preload_warn = now_ms();
                    log_ev("warn", "ASR", why);
                }
                {
                    std::lock_guard lock(gate);
                    audio_gate.reset(ring.write_seq());
                    armed = !kws_loading;
                }
                kws_ready.notify_one();
            } else {
                wake = std::move(*next);
                session_verify = o.verify && !wake.manual && o.asr_primary == "doubao-2.0";
                session_active = false;
                wake_stripped = !session_verify;
                uint64_t pre = wake.manual ? 0 : uint64_t(session_verify ? o.preroll : 300) * 16;
                cursor = wake.seq - std::min(pre, wake.seq);
                has_secondary = !o.asr_secondary.empty() && o.asr_secondary != o.asr_primary;
                if (!wake.manual) {
                    event("kws_hit", ",\"keyword\":" + quote(wake.hit.keyword) +
                          ",\"score\":" + std::to_string(wake.hit.score) +
                          ",\"engine\":" + quote(o.kws.engine));
                    log_ev("info", "KWS", "本地命中 " + wake.hit.keyword + " (score=" +
                           std::to_string(wake.hit.score).substr(0, 5) + ")");
                }
                if (session_verify) {
                    transition(VERIFYING, ",\"kws\":" + quote(wake.hit.keyword) +
                               ",\"score\":" + std::to_string(wake.hit.score) + ",\"connecting\":true");
                } else {
                    transition(LISTENING, ",\"kws\":" + quote(wake.hit.keyword) +
                               ",\"score\":" + std::to_string(wake.hit.score) + ",\"connecting\":true");
                }
                primary_tr.reset(o.asr_primary);
                secondary_tr.reset(has_secondary ? o.asr_secondary : "");
                finishing = false;
                string p_backend = o.asr_primary, s_backend = o.asr_secondary;
                string mdir = o.asr_models_dir;
                int athreads = o.asr_threads;
                bool do_sec = has_secondary;
                network = std::async(std::launch::async, [&, p_backend, s_backend, mdir, athreads, do_sec] {
                    std::future<bool> sec_fut;
                    if (do_sec) {
                        sec_fut = std::async(std::launch::async, [&, s_backend, mdir, athreads] {
                            auto t1 = now_ms();
                            bool ok = secondary_asr.start_session(s_backend, mdir, athreads, [&](const UnifiedResult& r) {
                                secondary_tr.push(r);
                            });
                            secondary_tr.connect_ms = now_ms() - t1;
                            return ok;
                        });
                    }
                    auto t0 = now_ms();
                    bool ok1 = primary_asr.start_session(p_backend, mdir, athreads, [&](const UnifiedResult& r) {
                        primary_tr.push(r);
                    });
                    primary_tr.connect_ms = now_ms() - t0;
                    bool ok2 = do_sec ? sec_fut.get() : true;
                    return std::make_pair(ok1, ok2);
                });
            }
        }
        if (network.valid() && network.wait_for(0ms) == std::future_status::ready) {
            auto [ok1, ok2] = network.get();
            if (state == IDLE) {
                primary_asr.abort_session();
                secondary_asr.abort_session();
                continue;
            }
            if (finishing) {
                transcripts();
                idle(ok1 ? "hot_window_timeout" : "asr_error");
                continue;
            }
            auto live_seq = ring.write_seq();
            auto oldest = live_seq - std::min<uint64_t>(live_seq, PreRollRing::CAP);
            auto retained = std::max(oldest, cursor);
            preroll_ms = wake.seq > retained ? (wake.seq - retained) / 16 : 0;
            if (!ok1) {
                log_ev("error", "ASR", "主引擎会话启动失败: " + primary_tr.backend);
                idle("asr_error");
                continue;
            }
            if (has_secondary && !ok2) {
                log_ev("warn", "ASR", "对比引擎会话启动失败: " + secondary_tr.backend);
                has_secondary = false;
            }
            if (!drain(true)) { idle("asr_error"); continue; }
            timing.verify_ready_ms = now_ms();
            if (!session_verify) accept("");
        }
        if (state != IDLE) {
            if (!network.valid()) {
                transcripts();
                if (state != IDLE && !drain(false)) { idle("asr_error"); continue; }
            }
            now = now_ms();
            if (timing.verification_timed_out(now, session_verify, network.valid())) {
                timing.record_rejection();
                event("wake_rejected", ",\"text\":" + quote(primary_tr.raw_text));
                log_ev("warn", "KWS", "云端校验超时拦截");
                idle("wake_rejected");
            } else if (timing.in_hot_window(session_active)) {
                timing.extend_hot_window(last_voice.load(), o.hot);
                if (ding_pending && now - last_voice.load() >= 200) {
                    ding_pending = false;
                    chime = std::async(std::launch::async, [&] {
                        Speaker s;
                        mute_until = now_ms() + 700;
                        if (s.open(o.card.c_str())) {
                            s.tone(880, 0.12f, 0.25f);
                            mute_until = now_ms() + 150;
                        }
                    });
                }
                if (timing.hot_window_expired(now, network.valid())) {
                    if (!drain(true)) { idle("asr_error"); continue; }
                    finishing = true;
                    bool do_sec = has_secondary;
                    network = std::async(std::launch::async, [&, do_sec] {
                        std::future<bool> sec_fin;
                        if (do_sec) {
                            sec_fin = std::async(std::launch::async, [&] { return secondary_asr.finish(); });
                        }
                        bool ok1 = primary_asr.finish();
                        bool ok2 = do_sec ? sec_fin.get() : true;
                        return std::make_pair(ok1, ok2);
                    });
                }
            }
        }
        std::unique_lock lock(gate);
        wake_ready.wait_for(lock, 10ms, [&] { return !running || (pending && !network.valid()); });
    }
    stop_threads();
    if (kws_reload.valid()) kws_reload.get();
    if (network.valid()) network.get();
    primary_asr.close_all();
    secondary_asr.close_all();
    return capture_failed ? 1 : 0;
}
} // namespace

int main(int argc, char** argv) {
    try {
        auto o = parse(argc, argv);
        KwsEngine kws;
        if (!kws.open(o.kws)) return 1;
        return o.bench ? bench(o, kws) : live(o, kws);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "fridayd: %s\n", e.what());
        return 1;
    }
}
