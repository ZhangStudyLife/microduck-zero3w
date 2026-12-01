#pragma once

#include <algorithm>
#include <cstdint>
#include <deque>
#include <string>
#include <utility>

namespace microduck::speech {
inline constexpr std::size_t max_audio_frames = 16000UL * 15;

// Called under the transport mutex. A packet stays charged until its write completes.
class AudioSendQueue {
public:
    struct Packet { std::string bytes; std::size_t frames; };
    bool fits(std::size_t frames) const { return frames <= max_audio_frames - outstanding_; }
    bool empty() const { return packets_.empty(); }
    std::size_t size() const { return packets_.size(); }
    void push(std::string bytes, std::size_t frames) {
        packets_.push_back({std::move(bytes), frames});
        outstanding_ += frames;
    }
    Packet take() {
        Packet packet = std::move(packets_.front());
        packets_.pop_front();
        return packet;
    }
    void sent(std::size_t frames) { outstanding_ -= frames; }
private:
    std::deque<Packet> packets_;
    std::size_t outstanding_ = 0;
};

inline std::size_t append_local_audio(std::deque<float>& queue, const int16_t* pcm, std::size_t frames) {
    const auto keep = std::min(frames, max_audio_frames);
    const auto old = queue.size() - std::min(queue.size(), max_audio_frames - keep);
    queue.erase(queue.begin(), queue.begin() + old);
    for (auto i = frames - keep; i < frames; ++i) queue.push_back(pcm[i] / 32768.0f);
    return frames - keep + old;
}
} // namespace microduck::speech
