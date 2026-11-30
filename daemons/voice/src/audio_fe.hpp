#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <mutex>

inline void decimate_48k_to_16k(const float* in48k, float* out16k, size_t frames16k) {
    for (size_t i = 0; i < frames16k; ++i, in48k += 3)
        out16k[i] = (in48k[0] + in48k[1] + in48k[2]) / 3.0f;
}

struct AudioFeConfig {
    float gain = 16.0f;
    bool agc = true;
    float agc_target = 0.10f;
    float agc_max_gain = 64.0f;
    float agc_min_gain = 1.0f;
};

class SoftAgc {
    AudioFeConfig cfg_;
    float noise_ = 0.0005f;
    float gain_;

public:
    explicit SoftAgc(AudioFeConfig cfg = {}) : cfg_(cfg), gain_(cfg.gain) {}

    void set_config(const AudioFeConfig& cfg) {
        cfg_ = cfg;
        if (!cfg_.agc) gain_ = cfg_.gain;
    }

    float current_gain() const { return gain_; }

    void process(const float* in, int16_t* out, size_t n, float* rms_out = nullptr) {
        float energy = 0.0f;
        float peak = 0.0f;
        for (size_t i = 0; i < n; ++i) {
            energy += in[i] * in[i];
            peak = std::max(peak, std::abs(in[i]));
        }
        float rms = n ? std::sqrt(energy / n) : 0.0f;
        if (rms < noise_) noise_ = 0.90f * noise_ + 0.10f * rms;
        else if (rms < noise_ * 2.5f) noise_ = 0.98f * noise_ + 0.02f * rms;
        noise_ = std::clamp(noise_, 1e-4f, 0.05f);

        if (!cfg_.agc) gain_ = cfg_.gain;
        else if (rms > noise_ * 3.0f && rms > 0.0006f) {
            float want = std::clamp(cfg_.agc_target / (rms + 1e-6f),
                                    cfg_.agc_min_gain, cfg_.agc_max_gain);
            gain_ += (want < gain_ ? 0.50f : 0.25f) * (want - gain_);
        } else {
            gain_ += 0.04f * (std::min(cfg_.gain, 8.0f) - gain_);
        }
        if (cfg_.agc && peak > 1e-6f) gain_ = std::min(gain_, 0.85f / peak);
        energy = 0.0f;
        for (size_t i = 0; i < n; ++i) {
            float x = in[i] * gain_;
            float v = std::abs(x) <= 0.85f ? x
                : std::copysign(0.85f + 0.14f * std::tanh((std::abs(x) - 0.85f) / 0.14f), x);
            out[i] = static_cast<int16_t>(std::lrintf(v * 32767.0f));
            if (rms_out) energy += v * v;
        }
        if (rms_out) *rms_out = n ? std::sqrt(energy / n) : 0.0f;
    }
};

class PreRollRing {
public:
    static constexpr size_t CAP = 65536;

    void push(const int16_t* pcm, size_t n) {
        std::lock_guard lock(mutex_);
        write_seq_ += n;
        size_t count = std::min(n, CAP);
        size_t pos = (write_seq_ - count) % CAP;
        size_t first = std::min(count, CAP - pos);
        pcm += n - count;
        std::copy_n(pcm, first, data_.data() + pos);
        std::copy_n(pcm + first, count - first, data_.data());
    }

    uint64_t write_seq() const {
        std::lock_guard lock(mutex_);
        return write_seq_;
    }

    size_t read_from(uint64_t& cursor, int16_t* out, size_t max_n) {
        std::lock_guard lock(mutex_);
        cursor = std::clamp(cursor, write_seq_ - std::min<uint64_t>(write_seq_, CAP), write_seq_);
        size_t n = std::min<uint64_t>(max_n, write_seq_ - cursor);
        size_t pos = cursor % CAP, first = std::min(n, CAP - pos);
        std::copy_n(data_.data() + pos, first, out);
        std::copy_n(data_.data(), n - first, out + first);
        cursor += n;
        return n;
    }

private:
    mutable std::mutex mutex_;
    std::array<int16_t, CAP> data_{};
    uint64_t write_seq_ = 0;
};
