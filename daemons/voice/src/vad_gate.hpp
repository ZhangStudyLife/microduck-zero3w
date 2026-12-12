#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <tuple>

namespace microduck::voice {

struct VadConfig {
    bool enabled = true;
    int preroll_ms = 400;
    int hangover_ms = 1500;
    int enter_frames = 2;
    float snr_enter = 2.8f;
    float snr_exit = 1.8f;
    float min_rms = 0.004f;

    bool operator==(const VadConfig& other) const {
        return std::tie(enabled, preroll_ms, hangover_ms, enter_frames, snr_enter, snr_exit, min_rms) ==
               std::tie(other.enabled, other.preroll_ms, other.hangover_ms, other.enter_frames,
                        other.snr_enter, other.snr_exit, other.min_rms);
    }
};

enum class VadEvent { STAY_SLEEP, ENTER_ACTIVE, STAY_ACTIVE, ENTER_SLEEP };

struct VadSnapshot {
    const char* state;
    float rms;
    float noise;
    int remaining_ms;
    std::uint64_t triggers;
};

class VadGate {
public:
    static constexpr std::size_t samples_per_ms = 16;
    static constexpr std::size_t frame_size = 20 * samples_per_ms;
    static constexpr float min_noise_rms = 0.00035f;
    static constexpr float max_noise_rms = 0.015f;

    explicit VadGate(VadConfig config = {}) : config_(config) {}

    void set_config(VadConfig config) { config_ = config; }

    void reset() {
        active_ = false;
        entry_frames_ = 0;
        quiet_samples_ = 0;
        have_input_ = false;
        high_pass_ = 0;
    }

    float noise_floor() const { return noise_floor_; }

    VadSnapshot snapshot(bool suspended = false) const {
        VadSnapshot result{"sleep", rms_, frame_noise_, 0, triggers_};
        if (suspended || !config_.enabled || !have_input_) {
            result.state = suspended ? "suspended" : !config_.enabled ? "bypass" : "waiting";
            result.rms = result.noise = 0;
        } else if (active_ && quiet_samples_) {
            result.state = "hangover";
            result.remaining_ms = config_.hangover_ms - int(quiet_samples_ / samples_per_ms);
        } else if (active_) {
            result.state = "active";
        } else if (entry_frames_) {
            result.state = "candidate";
        }
        return result;
    }

    VadEvent process(const float* input, std::size_t size) {
        if (!size) return active_ ? VadEvent::STAY_ACTIVE : VadEvent::STAY_SLEEP;
        if (!config_.enabled) return VadEvent::STAY_ACTIVE;
        if (!have_input_) {
            previous_input_ = input[0];
            have_input_ = true;
        }

        float energy = 0;
        float peak_squared = 0;
        std::size_t crossings = 0;
        for (std::size_t i = 0; i < size; ++i) {
            const float filtered = input[i] - previous_input_ + 0.98f * high_pass_;
            if ((filtered < 0) != (high_pass_ < 0)) ++crossings;
            previous_input_ = input[i];
            // Avoid subnormal arithmetic after long periods of digital silence.
            high_pass_ = std::abs(filtered) >= 1e-12f ? filtered : 0;
            const float squared = high_pass_ * high_pass_;
            energy += squared;
            peak_squared = std::max(peak_squared, squared);
        }

        const float rms = std::sqrt(energy / static_cast<float>(size));
        rms_ = rms;
        frame_noise_ = noise_floor_; // The threshold for this frame precedes adaptation.
        const float zcr = static_cast<float>(crossings) / static_cast<float>(size);
        const bool impulse = peak_squared > 0.2f * energy;
        const bool speech_band = zcr >= 0.006f && zcr <= 0.48f && !impulse;
        if (active_) {
            if (speech_band && rms >= std::max(config_.min_rms, noise_floor_ * config_.snr_exit)) {
                quiet_samples_ = 0;
            } else {
                quiet_samples_ += size;
                if (quiet_samples_ >= static_cast<std::size_t>(config_.hangover_ms) * samples_per_ms) {
                    active_ = false;
                    entry_frames_ = 0;
                    quiet_samples_ = 0;
                    return VadEvent::ENTER_SLEEP;
                }
            }
            return VadEvent::STAY_ACTIVE;
        }

        if (speech_band && rms >= std::max(config_.min_rms, noise_floor_ * config_.snr_enter)) {
            if (++entry_frames_ >= config_.enter_frames) {
                active_ = true;
                ++triggers_;
                return VadEvent::ENTER_ACTIVE;
            }
        } else {
            entry_frames_ = 0;
            if (!impulse && rms <= noise_floor_ * 1.6f)
                noise_floor_ = std::clamp(noise_floor_ + 0.02f * (rms - noise_floor_), min_noise_rms, max_noise_rms);
        }
        return VadEvent::STAY_SLEEP;
    }

private:
    VadConfig config_;
    float previous_input_ = 0;
    float high_pass_ = 0;
    float noise_floor_ = 0.0015f;
    float rms_ = 0, frame_noise_ = 0;
    std::uint64_t triggers_ = 0;
    int entry_frames_ = 0;
    std::size_t quiet_samples_ = 0;
    bool active_ = false;
    bool have_input_ = false;
};

} // namespace microduck::voice
