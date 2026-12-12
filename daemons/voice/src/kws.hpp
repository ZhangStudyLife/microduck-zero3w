#pragma once
#include <microduck/ipc/paths.hpp>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

struct KwsConfig {
    std::string engine = "tcn-friday";
    std::string models_dir = VOICE_MODELS_DIR;
    std::string keywords_file;
    float threshold = -1.0f;
    float boost = 1.5f;
    int cons_frames = 3;
    int cooldown_ms = 1200;
    int threads = 1;

    float effective_threshold() const {
        return threshold >= 0 ? threshold : (engine == "tcn-friday" ? 0.80f : 0.25f);
    }
};

struct KwsHit {
    std::string keyword;
    float score = 0.0f;
};

class KwsEngine {
public:
    KwsEngine();
    ~KwsEngine();
    bool open(const KwsConfig& cfg);
    bool feed(const int16_t* pcm16k, size_t frames, KwsHit& hit, float* peak_score = nullptr);
    void reset();
    void prime_silence(uint64_t skipped_samples);
    void close();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
