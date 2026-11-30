#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

class Microphone {
public:
    static constexpr int RATE = 48000;
    Microphone() = default;
    ~Microphone() { close(); }
    Microphone(const Microphone&) = delete;
    Microphone& operator=(const Microphone&) = delete;
    bool open(const char* card = "MicroDuck");
    void close();
    bool read(float* mono, std::size_t frames);
    bool record_wav(const char* path, float sec);
private:
    int pcm_ = -1;
    void* shm_ = nullptr;
    std::uint64_t seq_ = 0;
    std::string card_;
    float hp_x_ = 0.0f, hp_y_ = 0.0f;
    bool fade_ = true;
};
