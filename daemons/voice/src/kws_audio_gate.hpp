#pragma once

#include "audio_fe.hpp"
#include "vad_gate.hpp"

namespace microduck::voice {

// Serialized by the caller. Capture publishes the ring write and the gate event together.
class KwsAudioGate {
public:
    explicit KwsAudioGate(VadConfig config) : vad_(config) { set_config(config, 0); }

    void set_config(VadConfig config, uint64_t write_seq) {
        vad_.set_config(config);
        preroll_ = static_cast<uint64_t>(config.preroll_ms) * VadGate::samples_per_ms;
        bypass_ = !config.enabled;
        reset(write_seq);
    }

    void reset(uint64_t write_seq) {
        discard(write_seq);
        ++generation_;
    }

    // Audio played during a session or a chime must not enter the next KWS stream.
    bool suspend(uint64_t write_seq) {
        const bool reset_needed = active_;
        if (reset_needed) reset(write_seq);
        else discard(write_seq);
        return reset_needed;
    }

    bool frame(const float* raw, std::size_t size, uint64_t write_seq) {
        end_ = write_seq;
        switch (vad_.process(raw, size)) {
        case VadEvent::STAY_SLEEP:
            return false;
        case VadEvent::ENTER_ACTIVE:
            cursor_ = std::max({floor_, last_fed_, end_ - std::min(end_, preroll_)});
            active_ = true;
            return true;
        case VadEvent::STAY_ACTIVE:
            if (bypass_ && !active_) {
                cursor_ = std::max(floor_, last_fed_);
                active_ = true;
            }
            return true;
        case VadEvent::ENTER_SLEEP:
            active_ = false;
            cursor_ = end_;
            ++generation_;
            return true;
        }
        return false;
    }

    bool ready() const { return active_ && cursor_ < end_; }
    VadSnapshot snapshot(bool suspended) const { return vad_.snapshot(suspended); }
    uint64_t generation() const { return generation_; }
    uint64_t cursor() const { return cursor_; }
    uint64_t stream_offset(std::size_t size) const { return cursor_ - size - floor_; }

    std::size_t read(PreRollRing& ring, int16_t* pcm, std::size_t max_size) {
        if (!ready()) return 0;
        const auto oldest = end_ - std::min<uint64_t>(end_, PreRollRing::CAP);
        if (cursor_ < oldest) {
            // Missing PCM breaks the continuity required by the decoder.
            cursor_ = oldest;
            ++generation_;
        }
        const auto size = ring.read_from(cursor_, pcm, max_size);
        last_fed_ = cursor_;
        return size;
    }

private:
    void discard(uint64_t write_seq) {
        vad_.reset();
        active_ = false;
        floor_ = cursor_ = end_ = write_seq;
    }

    VadGate vad_;
    uint64_t preroll_ = 0, floor_ = 0, cursor_ = 0, end_ = 0, last_fed_ = 0;
    uint64_t generation_ = 0;
    bool bypass_ = false, active_ = false;
};

} // namespace microduck::voice
