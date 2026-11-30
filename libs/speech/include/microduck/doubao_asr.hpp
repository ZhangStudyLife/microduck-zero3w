#pragma once
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>

struct DoubaoResult {
    std::string text;        // full cumulative session text
    std::string finalized;   // text of most recent definite utterance
    std::string utterance;   // text of currently active (non-definite) utterance
    int definite_count = 0;  // total count of definite utterances so far
    bool definite = false;
    bool is_final = false;
};

class DoubaoAsr {
public:
    static constexpr int RATE = 16000;
    static constexpr std::size_t CHUNK_FRAMES = 1600;
    using Callback = std::function<void(const DoubaoResult&)>;

    DoubaoAsr();
    ~DoubaoAsr();
    DoubaoAsr(const DoubaoAsr&) = delete;
    DoubaoAsr& operator=(const DoubaoAsr&) = delete;
    bool open(Callback on_result, const char* api_key = nullptr,
              const char* resource_id = "volc.seedasr.sauc.duration");
    bool feed(const int16_t* pcm16k, std::size_t frames, bool last = false);
    bool finish();
    void close();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
