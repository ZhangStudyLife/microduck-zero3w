#pragma once
#include <microduck/ipc/paths.hpp>
#include <cstddef>
#include <functional>
#include <memory>
#include <string>

struct AsrEvent {
    std::string text;
    bool is_final = false;
};

struct AsrConfig {
    std::string profile = "cpu-zipformer-small";
    std::string models_dir = ASR_MODELS_DIR;
    int threads = 2;
};

class Asr {
public:
    static constexpr int RATE = 16000;
    using Callback = std::function<void(const AsrEvent&)>;
    Asr();
    ~Asr();
    Asr(const Asr&) = delete;
    Asr& operator=(const Asr&) = delete;
    bool open(const AsrConfig& cfg, Callback on_event);
    void close();
    bool feed(const float* pcm16k, std::size_t frames);
    void flush();
    void reset();
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
