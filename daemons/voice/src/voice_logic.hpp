#pragma once

#include "audio_fe.hpp"
#include "ipc.hpp"
#include "kws.hpp"
#include "vad_gate.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace microduck::voice {
using std::string;

inline string quote(const string& s) { return "\"" + json_escape(s) + "\""; }

inline bool is_valid_kws_engine(const string& e) {
    return e == "tcn-friday" || e == "sherpa-en-int8" || e == "sherpa-en-fp32" ||
           e == "sherpa-zhen-c8-int8" || e == "sherpa-zhen-c8-fp32" ||
           e == "sherpa-zhen-c16-int8" || e == "sherpa-zhen-c16-fp32";
}

inline bool is_valid_asr_backend(const string& b) {
    return b == "doubao-2.0" || b == "cpu-zipformer-small" || b == "cpu-zipformer" ||
           b == "cpu-paraformer" || b == "rknn-paraformer" || b == "rknn-sensevoice" ||
           b == "vad-sensevoice" || b == "vad-paraformer" || b == "cloud-aliyun" ||
           b == "cloud-doubao";
}

inline std::vector<string> read_keywords_file(const string& path) {
    std::vector<string> out;
    std::ifstream in(path);
    string line;
    while (std::getline(in, line)) {
        auto s = line.find_first_not_of(" \t\r\n");
        if (s == string::npos || line[s] == '#') continue;
        auto e = line.find_last_not_of(" \t\r\n");
        string trimmed = line.substr(s, e - s + 1);
        string label = trimmed;
        auto at = trimmed.rfind('@');
        if (at != string::npos && at + 1 < trimmed.size()) {
            label = trimmed.substr(at + 1);
        }
        if (label == "HEY_FRIDAY") label = "Hey Friday";
        if (std::find(out.begin(), out.end(), label) == out.end())
            out.push_back(std::move(label));
    }
    return out;
}

inline bool is_cloud_asr(const string& b) {
    return b == "doubao-2.0" || b == "cloud-aliyun" || b == "cloud-doubao";
}

struct Options {
    KwsConfig kws;
    AudioFeConfig fe;
    VadConfig vad;
    bool bench = false, verify = true, ding = true;
    int preroll = 2000, hot = 6000, chunk = 60;
    string sock = VOICE_SOCK, card = "MicroDuck", config_path = VOICE_CONFIG;
    string asr_primary = "doubao-2.0";
    string asr_secondary;
    string asr_models_dir = ASR_MODELS_DIR;
    int asr_threads = 1;
    std::vector<string> files;
};

// Minimal flat JSON object parser for IPC commands and voice.conf.
inline std::unordered_map<string, string> parse_flat_json(const string& s) {
    std::unordered_map<string, string> out;
    size_t i = s.find('{');
    if (i == string::npos) return out;
    ++i;
    auto skip_ws = [&] {
        while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
    };
    auto read_str = [&]() -> string {
        string r;
        if (i >= s.size() || s[i] != '"') return r;
        ++i;
        while (i < s.size() && s[i] != '"') {
            if (s[i] == '\\' && i + 1 < s.size()) {
                char c = s[++i];
                if (c == 'n') r.push_back('\n');
                else if (c == 'r') r.push_back('\r');
                else if (c == 't') r.push_back('\t');
                else r.push_back(c);
            } else {
                r.push_back(s[i]);
            }
            ++i;
        }
        if (i < s.size() && s[i] == '"') ++i;
        return r;
    };
    while (i < s.size()) {
        skip_ws();
        if (i >= s.size() || s[i] == '}') break;
        if (s[i] == ',') { ++i; continue; }
        if (s[i] != '"') break;
        string key = read_str();
        skip_ws();
        if (i >= s.size() || s[i] != ':') break;
        ++i;
        skip_ws();
        if (i >= s.size()) break;
        string val;
        if (s[i] == '"') {
            val = read_str();
        } else {
            size_t start = i;
            while (i < s.size() && s[i] != ',' && s[i] != '}' && !std::isspace(static_cast<unsigned char>(s[i]))) ++i;
            val = s.substr(start, i - start);
        }
        if (!key.empty()) out[std::move(key)] = std::move(val);
    }
    return out;
}

inline bool parse_bool_str(const string& v, bool& out) {
    if (v == "true" || v == "1") { out = true; return true; }
    if (v == "false" || v == "0") { out = false; return true; }
    return false;
}

inline bool parse_int_str(const string& v, int min_v, int max_v, int& out) {
    size_t end = 0;
    try {
        int n = std::stoi(v, &end);
        if (end != v.size() || n < min_v || n > max_v) return false;
        out = n;
        return true;
    } catch (...) {
        return false;
    }
}

inline bool parse_float_str(const string& v, float min_v, float max_v, float& out) {
    size_t end = 0;
    try {
        float n = std::stof(v, &end);
        if (end != v.size() || !std::isfinite(n) || n < min_v || n > max_v) return false;
        out = n;
        return true;
    } catch (...) {
        return false;
    }
}

inline string config_json(const Options& o) {
    char buf[1024];
    int n = std::snprintf(
        buf, sizeof(buf),
        R"({"kws_engine":%s,"thresh":%.3f,"boost":%.2f,"cons":%d,"cooldown_ms":%d,"threads":%d,)"
        R"("agc":%s,"gain":%.2f,"verify":%s,"ding":%s,"preroll":%d,"hot":%d,)"
        R"("asr_primary":%s,"asr_secondary":%s,"asr_threads":%d,)"
        R"("vad_enabled":%s,"vad_preroll_ms":%d,"vad_hangover_ms":%d,"vad_enter_frames":%d,)"
        R"("vad_snr_enter":%.9g,"vad_snr_exit":%.9g,"vad_min_rms":%.9g})",
        quote(o.kws.engine).c_str(),
        o.kws.effective_threshold(),
        o.kws.boost,
        o.kws.cons_frames,
        o.kws.cooldown_ms,
        o.kws.threads,
        o.fe.agc ? "true" : "false",
        o.fe.gain,
        o.verify ? "true" : "false",
        o.ding ? "true" : "false",
        o.preroll,
        o.hot,
        quote(o.asr_primary).c_str(),
        quote(o.asr_secondary).c_str(),
        o.asr_threads,
        o.vad.enabled ? "true" : "false",
        o.vad.preroll_ms, o.vad.hangover_ms, o.vad.enter_frames,
        o.vad.snr_enter, o.vad.snr_exit, o.vad.min_rms);
    return n > 0 && static_cast<size_t>(n) < sizeof(buf) ? string(buf, static_cast<size_t>(n)) : "{}";
}

inline bool parse_vad_config(const std::unordered_map<string, string>& kv, VadConfig& vad, string& err) {
    auto field = [&](const char* key, auto parse) {
        auto it = kv.find(key);
        if (it == kv.end() || parse(it->second)) return true;
        err = string("invalid ") + key;
        return false;
    };
    if (!field("vad_enabled", [&](const string& v) { return parse_bool_str(v, vad.enabled); }) ||
        !field("vad_preroll_ms", [&](const string& v) { return parse_int_str(v, 200, 1000, vad.preroll_ms); }) ||
        !field("vad_hangover_ms", [&](const string& v) { return parse_int_str(v, 300, 5000, vad.hangover_ms); }) ||
        !field("vad_enter_frames", [&](const string& v) { return parse_int_str(v, 1, 10, vad.enter_frames); }) ||
        !field("vad_snr_enter", [&](const string& v) { return parse_float_str(v, 1.0f, 100.0f, vad.snr_enter); }) ||
        !field("vad_snr_exit", [&](const string& v) { return parse_float_str(v, 1.0f, 100.0f, vad.snr_exit); }) ||
        !field("vad_min_rms", [&](const string& v) { return parse_float_str(v, 0.0001f, 1.0f, vad.min_rms); })) return false;
    if (vad.snr_exit > vad.snr_enter) { err = "vad_snr_exit exceeds vad_snr_enter"; return false; }
    return true;
}

inline void apply_kv(const std::unordered_map<string, string>& kv, Options& o,
              bool& kws_changed, bool& fe_changed, string& err) {
    Options next = o;
    auto it = kv.find("kws_engine");
    if (it != kv.end()) {
        if (!is_valid_kws_engine(it->second)) { err = "invalid kws_engine"; return; }
        if (next.kws.engine != it->second) { next.kws.engine = it->second; kws_changed = true; }
    }
    if ((it = kv.find("thresh")) != kv.end()) {
        float v;
        if (!parse_float_str(it->second, 0.01f, 0.999f, v)) { err = "invalid thresh"; return; }
        if (std::abs(next.kws.effective_threshold() - v) > 1e-4f) {
            next.kws.threshold = v; kws_changed = true;
        }
    }
    if ((it = kv.find("boost")) != kv.end()) {
        float v;
        if (!parse_float_str(it->second, 0.1f, 5.0f, v)) { err = "invalid boost"; return; }
        if (std::abs(next.kws.boost - v) > 1e-4f) { next.kws.boost = v; kws_changed = true; }
    }
    if ((it = kv.find("cons")) != kv.end()) {
        int v;
        if (!parse_int_str(it->second, 1, 20, v)) { err = "invalid cons"; return; }
        if (next.kws.cons_frames != v) { next.kws.cons_frames = v; kws_changed = true; }
    }
    if ((it = kv.find("cooldown_ms")) != kv.end()) {
        int v;
        if (!parse_int_str(it->second, 100, 10000, v)) { err = "invalid cooldown_ms"; return; }
        if (next.kws.cooldown_ms != v) { next.kws.cooldown_ms = v; kws_changed = true; }
    }
    if ((it = kv.find("threads")) != kv.end()) {
        int v;
        if (!parse_int_str(it->second, 1, 4, v)) { err = "invalid threads"; return; }
        // Accept old configuration files with a thread count above one.
        next.kws.threads = 1;
    }
    if ((it = kv.find("agc")) != kv.end()) {
        bool v;
        if (!parse_bool_str(it->second, v)) { err = "invalid agc"; return; }
        if (next.fe.agc != v) { next.fe.agc = v; fe_changed = true; }
    }
    if ((it = kv.find("gain")) != kv.end()) {
        float v;
        if (!parse_float_str(it->second, 1.0f, 64.0f, v)) { err = "invalid gain"; return; }
        if (std::abs(next.fe.gain - v) > 1e-4f) { next.fe.gain = v; fe_changed = true; }
    }
    if ((it = kv.find("verify")) != kv.end()) {
        if (!parse_bool_str(it->second, next.verify)) { err = "invalid verify"; return; }
    }
    if ((it = kv.find("ding")) != kv.end()) {
        if (!parse_bool_str(it->second, next.ding)) { err = "invalid ding"; return; }
    }
    if ((it = kv.find("preroll")) != kv.end()) {
        if (!parse_int_str(it->second, 0, 3800, next.preroll)) { err = "invalid preroll"; return; }
    }
    if ((it = kv.find("hot")) != kv.end()) {
        if (!parse_int_str(it->second, 500, 30000, next.hot)) { err = "invalid hot"; return; }
    }
    if ((it = kv.find("asr_primary")) != kv.end()) {
        if (!is_valid_asr_backend(it->second)) { err = "invalid asr_primary"; return; }
        next.asr_primary = it->second;
    }
    if ((it = kv.find("asr_secondary")) != kv.end()) {
        if (!it->second.empty() && !is_valid_asr_backend(it->second)) { err = "invalid asr_secondary"; return; }
        next.asr_secondary = it->second;
    }
    if ((it = kv.find("asr_threads")) != kv.end()) {
        int v;
        if (!parse_int_str(it->second, 1, 4, v)) { err = "invalid asr_threads"; return; }
        next.asr_threads = 1;
    }
    if (!parse_vad_config(kv, next.vad, err)) return;
    if (next.asr_secondary == next.asr_primary) next.asr_secondary.clear();
    if (next.asr_primary != "doubao-2.0") next.verify = false;
    o = std::move(next);
}

inline void load_config_file(const string& path, Options& o) {
    std::ifstream in(path);
    if (!in) return;
    string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    auto kv = parse_flat_json(content);
    bool kws_changed = false, fe_changed = false;
    string err;
    apply_kv(kv, o, kws_changed, fe_changed, err);
    if (!err.empty()) {
        std::fprintf(stderr, "fridayd: config file %s ignored (%s)\n", path.c_str(), err.c_str());
    }
}

inline bool save_config_file(const string& path, const Options& o) {
    string tmp = path + ".tmp";
    {
        std::ofstream out(tmp, std::ios::trunc);
        if (!out) return false;
        out << config_json(o) << "\n";
        if (!out) return false;
    }
    return std::rename(tmp.c_str(), path.c_str()) == 0;
}

inline bool match_and_strip_wake(const string& text, string& stripped) {
    string lower = text;
    for (char& c : lower) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    size_t best = string::npos, end = 0;
    for (const string phrase : {"hey friday", "hey, friday", "friday", "星期五", "天猫精灵"}) {
        auto at = lower.find(phrase);
        if (at < best) { best = at; end = at + phrase.size(); }
    }
    stripped = text;
    if (best == string::npos) return false;
    while (end < text.size()) {
        unsigned char c = text[end];
        if (std::isspace(c) || std::ispunct(c)) { ++end; continue; }
        size_t before = end;
        for (const char* mark : {"，","。","！","？","、","：","；","…","”","“"})
            if (text.compare(end, std::strlen(mark), mark) == 0) { end += std::strlen(mark); break; }
        if (end == before) break;
    }
    stripped = text.substr(end);
    return true;
}

struct UnifiedResult {
    int64_t received_ms = 0;
    string text;
    string finalized;
    string utterance;
    int definite_count = 0;
    bool is_final = false;
};

struct SessionTracker {
    string backend;
    int64_t connect_ms = -1;
    int64_t ttft_ms = -1;
    int64_t total_ms = -1;
    int definite = 0;
    string previous;
    string raw_text;
    string final_text;
    std::mutex mu;
    std::vector<UnifiedResult> results;

    void reset(const string& b) {
        backend = b;
        connect_ms = -1;
        ttft_ms = -1;
        total_ms = -1;
        definite = 0;
        previous.clear();
        raw_text.clear();
        final_text.clear();
        std::lock_guard lock(mu);
        results.clear();
    }

    void push(const UnifiedResult& r) {
        std::lock_guard lock(mu);
        results.push_back(r);
    }
};

enum State { IDLE, VERIFYING, LISTENING, HOT_WINDOW };
inline constexpr const char* state_names[] = {"IDLE", "VERIFYING", "LISTENING", "HOT_WINDOW"};

struct SessionTiming {
    State state = IDLE;
    int wakes = 0;
    int rejects = 0;
    int64_t deadline = 0;
    int64_t verify_ready_ms = 0;

    void record_wake() { ++wakes; }
    void record_rejection() { ++rejects; }

    void restart_hot_window(int64_t now, int hot_ms) {
        deadline = now + hot_ms;
    }

    bool verification_timed_out(int64_t now, bool verify, bool connecting) const {
        return state == VERIFYING && verify && !connecting && now - verify_ready_ms >= 2500;
    }

    bool in_hot_window(bool active) const {
        return active && (state == HOT_WINDOW || state == LISTENING);
    }

    void extend_hot_window(int64_t last_voice_ms, int hot_ms) {
        deadline = std::max(deadline, last_voice_ms + hot_ms);
    }

    bool hot_window_expired(int64_t now, bool connecting) const {
        return !connecting && now >= deadline;
    }
};
}  // namespace microduck::voice
