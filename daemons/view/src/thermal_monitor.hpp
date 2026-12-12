#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

enum class ThermalState { Normal, Warm, Hot, Protect };

inline constexpr std::string_view thermal_state_name(ThermalState state) {
    constexpr std::array<std::string_view, 4> names{"NORMAL", "WARM", "HOT", "PROTECT"};
    return names[static_cast<std::size_t>(state)];
}

class ThermalStateMachine {
public:
    std::optional<ThermalState> update(std::optional<int> temperature_mc) {
        if (!temperature_mc) return std::nullopt;
        constexpr std::array thresholds{65000, 75000, 80000};
        constexpr int hysteresis_mc = 5000;
        while (level_ < thresholds.size() && *temperature_mc >= thresholds[level_]) ++level_;
        while (level_ > 0 && *temperature_mc < thresholds[level_ - 1] - hysteresis_mc) --level_;
        return static_cast<ThermalState>(level_);
    }

private:
    std::size_t level_ = 0;
};

struct ThermalReading {
    std::optional<int> temperature_mc;
    std::optional<int> frequency_khz;
    std::optional<ThermalState> state;
    std::optional<int> max_khz, hardware_max_khz, cooling_state, cooling_max_state;
};

class ThermalMonitor {
public:
    using Clock = std::chrono::steady_clock;

    explicit ThermalMonitor(std::filesystem::path thermal = "/sys/class/thermal",
                            std::filesystem::path frequency = "/sys/devices/system/cpu/cpufreq/policy0/scaling_cur_freq")
        : thermal_(std::move(thermal)), frequency_(std::move(frequency)) {}

    const ThermalReading& sample(Clock::time_point now = Clock::now()) {
        if (now < next_sample_) return reading_;
        next_sample_ = now + std::chrono::seconds(1);

        std::optional<int> temperature, cooling, max_cooling;
        std::error_code error;
        for (auto zone = std::filesystem::directory_iterator(thermal_, error);
             !error && zone != std::filesystem::directory_iterator(); zone.increment(error)) {
            const auto& path = zone->path();
            if (path.filename().string().compare(0, 14, "cooling_device") == 0) {
                std::ifstream type_file(path / "type");
                std::string type;
                if (!std::getline(type_file, type) || type.find("cpufreq") == type.npos) continue;
                const auto level = read_number(path / "cur_state");
                const auto limit = read_number(path / "max_state");
                if (level && limit && *level >= 0 && *level <= *limit && (!cooling || *level > *cooling)) {
                    cooling = level;
                    max_cooling = limit;
                }
                continue;
            }
            if (path.filename().string().compare(0, 12, "thermal_zone") != 0) continue;
            std::ifstream type_file(path / "type");
            std::string type;
            if (!std::getline(type_file, type) || type.find("soc") == std::string::npos) continue;
            const auto value = read_number(path / "temp");
            if (value && (!temperature || *value > *temperature)) temperature = value;
        }

        auto frequency = read_number(frequency_);
        if (frequency && *frequency <= 0) frequency.reset();
        const auto policy = frequency_.parent_path();
        reading_ = {temperature, frequency, state_.update(temperature),
                    read_number(policy / "scaling_max_freq"), read_number(policy / "cpuinfo_max_freq"),
                    cooling, max_cooling};
        return reading_;
    }

private:
    static std::optional<int> read_number(const std::filesystem::path& path) {
        std::ifstream input(path);
        int value;
        if (!(input >> value) || !(input >> std::ws).eof()) return std::nullopt;
        return value;
    }

    std::filesystem::path thermal_;
    std::filesystem::path frequency_;
    Clock::time_point next_sample_ = Clock::time_point::min();
    ThermalReading reading_;
    ThermalStateMachine state_;
};
