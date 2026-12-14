#pragma once

#include <microduck/tof.hpp>

#include <array>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <string_view>

namespace microduck::tof {
using namespace std::chrono_literals;

enum class Command { Status, Set, Save, Scan, Sleep, Wake, Reset, MockUnplug, MockPlug, Invalid };

inline Command parse_command(std::string_view word, bool mock) {
    if (word == "status") return Command::Status;
    if (word == "set") return Command::Set;
    if (word == "save") return Command::Save;
    if (word == "scan") return Command::Scan;
    if (word == "sleep") return Command::Sleep;
    if (word == "wake") return Command::Wake;
    if (word == "reset") return Command::Reset;
    if (mock && word == "mock-unplug") return Command::MockUnplug;
    if (mock && word == "mock-plug") return Command::MockPlug;
    return Command::Invalid;
}

inline TofState probe_state(TofState state, bool alive) {
    if (!alive) return TofState::Sleeping;
    if (state == TofState::Sleeping || state == TofState::Error) return TofState::Debouncing;
    if (state == TofState::Debouncing || state == TofState::Ranging) return TofState::Initializing;
    return state;
}

inline std::chrono::milliseconds probe_delay(TofState state, unsigned misses) {
    if (state == TofState::Debouncing) return 80ms;
    if (state == TofState::PowerSaved) return 2s;
    return misses < 5 ? 500ms : 1000ms;
}

inline bool online(TofState state) { return state == TofState::Ranging || state == TofState::PowerSaved; }

enum class ProbeOutcome { Offline, Ok, Recovered, FallbackOnly };

inline bool probe_ok(ProbeOutcome outcome) {
    return outcome == ProbeOutcome::Ok || outcome == ProbeOutcome::Recovered;
}

template <typename OpenAt, typename Probe>
ProbeOutcome probe_with_fallback(int configured_hz, OpenAt&& open_at, Probe&& probe_alive) {
    if (open_at(configured_hz) && probe_alive()) return ProbeOutcome::Ok;
    if (configured_hz <= spi_probe_fallback_hz) return ProbeOutcome::Offline;
    if (!open_at(spi_probe_fallback_hz) || !probe_alive()) return ProbeOutcome::Offline;
    // A 1 MHz probe can synchronize a cold-booted bus; confirm the configured
    // speed now responds before handing off to firmware init or ranging.
    if (open_at(configured_hz) && probe_alive()) return ProbeOutcome::Recovered;
    return ProbeOutcome::FallbackOnly;
}

// VL53L8CX increments streamcount per internal 4x4 sub-frame (+4 in 8x8 mode)
// and wraps non-uniformly (e.g. 251 -> 127). Match ST ULD's change-token check.
inline unsigned stream_advance(uint8_t previous, uint8_t current) {
    return (current != 255 && current != previous) ? 1u : 0u;
}

using Time = TofPollScheduler::Time;

inline bool idle_due(const TofConfig& config, Time now, Time idle_since) {
    return config.idle_sleep_ms > 0 && idle_since != Time{} &&
           now - idle_since >= std::chrono::milliseconds(config.idle_sleep_ms);
}

struct Status {
    TofState state = TofState::Sleeping;
    bool valid = false;
    TofFrame frame{};
    double fps = 0;
    unsigned reconnects = 0, disconnects = 0, spi_errors = 0;
    std::string_view error = "-";
};

class StatusJson {
public:
    std::string_view encode(const Status& s, const TofConfig& c, int64_t age_ms, bool reply = false) {
        used_ = 0;
        if (reply) append(R"({"ok":true,"status":)");
        append("{");
        boolean("online", online(s.state));
        boolean("valid", s.valid);
        quoted("state", name(s.state));
        number("age_ms", age_ms);
        number("seq", s.frame.seq);
        number("time_ns", s.frame.timestamp_ns);
        quoted("device", c.device);
        number("resolution", c.resolution);
        number("grid", c.resolution == 64 ? 8 : 4);
        number("freq_hz", c.freq_hz);
        key("actual_fps");
        const auto tenths = static_cast<unsigned>(std::lround(s.fps * 10));
        append_number(tenths / 10);
        append(".");
        append_number(tenths % 10);
        number("spi_hz", c.spi_hz);
        number("spi_read_us", s.frame.spi_read_us);
        number("integration_ms", c.integration_ms);
        number("sharpener_pct", c.sharpener_pct);
        quoted("target_order", name(c.target_order));
        quoted("ranging_mode", name(c.ranging_mode));
        number("idle_sleep_ms", c.idle_sleep_ms);
        boolean("hflip", c.hflip);
        boolean("vflip", c.vflip);
        number("rotate_deg", c.rotate_deg);
        number("min_mm", s.valid ? s.frame.min_mm : -1);
        number("center_mm", s.valid ? s.frame.center_mm : -1);
        number("valid_count", s.frame.valid_count);
        number("reconnects", s.reconnects);
        number("disconnects", s.disconnects);
        number("spi_errors", s.spi_errors);
        quoted("error", s.error);
        if (s.valid) {
            array("distance_mm", s.frame.distance_mm, s.frame.resolution);
            array("status", s.frame.target_status, s.frame.resolution);
            array("signal", s.frame.signal_kcps, s.frame.resolution);
            array("sigma_mm", s.frame.sigma_mm, s.frame.resolution);
        }
        append(reply ? "}}" : "}");
        return {buffer_.data(), used_};
    }

private:
    void append(std::string_view text) {
        if (text.size() > buffer_.size() - used_) throw std::length_error("ToF JSON");
        std::memcpy(buffer_.data() + used_, text.data(), text.size());
        used_ += text.size();
    }

    template <typename T>
    void append_number(T value) {
        std::array<char, 24> digits{};
        const auto result = std::to_chars(digits.data(), digits.data() + digits.size(), value);
        append({digits.data(), static_cast<size_t>(result.ptr - digits.data())});
    }

    void key(std::string_view field) {
        if (buffer_[used_ - 1] != '{') append(",");
        append("\"");
        append(field);
        append("\":");
    }

    void quoted(std::string_view field, std::string_view value) {
        key(field);
        append("\"");
        for (const char& c : value) {
            if (c == '\\' || c == '"') append("\\");
            append({&c, 1});
        }
        append("\"");
    }

    template <typename T>
    void number(std::string_view field, T value) {
        key(field);
        append_number(value);
    }

    void boolean(std::string_view field, bool value) {
        key(field);
        append(value ? "true" : "false");
    }

    template <typename T>
    void array(std::string_view field, const T (&values)[64], size_t count) {
        key(field);
        append("[");
        for (size_t i = 0; i < count; ++i) {
            if (i) append(",");
            append_number(values[i]);
        }
        append("]");
    }

    std::array<char, 3199> buffer_{};
    size_t used_ = 0;
};
} // namespace microduck::tof
