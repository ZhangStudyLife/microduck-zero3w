#pragma once
#include <cstddef>

class Speaker {
public:
    static constexpr int RATE = 48000;
    Speaker() = default;
    ~Speaker() { close(); }
    Speaker(const Speaker&) = delete;
    Speaker& operator=(const Speaker&) = delete;
    bool open(const char* card = "MicroDuck");
    void close();
    bool play(const float* mono, std::size_t frames);
    bool play_file(const char* path, float gain = 0.5f);
    bool tone(float freq, float sec, float gain = 0.4f);
    bool play_wav(const char* path);
private:
    template<class Next, class Sample> bool playback(Next next, Sample sample);
    void amp(bool on);
    int pcm_ = -1, gpio_ = -1;
};
