#include <microduck/tof.hpp>

#include <algorithm>
#include <charconv>
#include <sstream>

namespace microduck::tof {
namespace {
constexpr auto whitespace = " \t\r\n";

bool number(std::string_view text, int& value) {
    if (text.empty()) return false;
    const auto end = text.data() + text.size();
    const auto result = std::from_chars(text.data(), end, value);
    return result.ec == std::errc{} && result.ptr == end;
}

bool boolean(std::string_view text, bool& value) {
    if (text == "1" || text == "true") value = true;
    else if (text == "0" || text == "false") value = false;
    else return false;
    return true;
}

bool assign(TofConfig& c, std::string_view key, std::string_view value, bool allow_device) {
    if (key == "device" && allow_device) c.device = value;
    else if (key == "target_order") {
        if (value == "closest") c.target_order = TargetOrder::Closest;
        else if (value == "strongest") c.target_order = TargetOrder::Strongest;
        else return false;
    } else if (key == "ranging_mode") {
        if (value == "continuous") c.ranging_mode = RangingMode::Continuous;
        else if (value == "autonomous") c.ranging_mode = RangingMode::Autonomous;
        else return false;
    } else {
        if (key == "spi_hz") return number(value, c.spi_hz);
        if (key == "resolution") return number(value, c.resolution);
        if (key == "freq_hz") return number(value, c.freq_hz);
        if (key == "integration_ms") return number(value, c.integration_ms);
        if (key == "sharpener_pct") return number(value, c.sharpener_pct);
        if (key == "idle_sleep_ms") return number(value, c.idle_sleep_ms);
        if (key == "rotate_deg") return number(value, c.rotate_deg);
        if (key == "hflip") return boolean(value, c.hflip);
        if (key == "vflip") return boolean(value, c.vflip);
        return false;
    }
    return true;
}
} // namespace

bool TofSettings::valid(const TofConfig& c) {
    return !c.device.empty() && c.device.front() == '/' && c.device.size() <= 255 &&
           std::all_of(c.device.begin(), c.device.end(), [](unsigned char ch) { return ch > 32 && ch < 127; }) &&
           c.spi_hz >= spi_min_hz && c.spi_hz <= spi_max_hz &&
           (c.resolution == 16 || c.resolution == 64) &&
           c.freq_hz >= 1 && c.freq_hz <= (c.resolution == 64 ? 15 : 60) &&
           c.integration_ms >= 2 && c.integration_ms <= 1000 &&
           c.sharpener_pct >= 0 && c.sharpener_pct <= 99 &&
           (c.rotate_deg == 0 || c.rotate_deg == 90 || c.rotate_deg == 180 || c.rotate_deg == 270) &&
           c.idle_sleep_ms >= 0 && c.idle_sleep_ms <= 600000 &&
           (c.target_order == TargetOrder::Closest || c.target_order == TargetOrder::Strongest) &&
           (c.ranging_mode == RangingMode::Continuous || c.ranging_mode == RangingMode::Autonomous);
}

bool TofSettings::apply(TofConfig& config, std::string_view input, bool allow_device) {
    TofConfig candidate = config;
    bool changed = false;
    for (auto start = input.find_first_not_of(whitespace); start != input.npos;
         start = input.find_first_not_of(whitespace)) {
        input.remove_prefix(start);
        const auto stop = input.find_first_of(whitespace);
        const auto item = input.substr(0, stop);
        const auto split = item.find('=');
        if (split == item.npos || !assign(candidate, item.substr(0, split), item.substr(split + 1), allow_device)) {
            return false;
        }
        changed = true;
        input.remove_prefix(item.size());
    }
    if (!changed || !valid(candidate)) return false;
    config = std::move(candidate);
    return true;
}

std::string TofSettings::serialize(const TofConfig& c) {
    std::ostringstream out;
    out << "device=" << c.device << '\n' << "spi_hz=" << c.spi_hz << '\n'
        << "resolution=" << c.resolution << '\n' << "freq_hz=" << c.freq_hz << '\n'
        << "integration_ms=" << c.integration_ms << '\n' << "sharpener_pct=" << c.sharpener_pct << '\n'
        << "target_order=" << name(c.target_order) << '\n' << "ranging_mode=" << name(c.ranging_mode) << '\n'
        << "idle_sleep_ms=" << c.idle_sleep_ms << '\n' << "hflip=" << c.hflip << '\n'
        << "vflip=" << c.vflip << '\n' << "rotate_deg=" << c.rotate_deg << '\n';
    return out.str();
}

std::string_view name(TofState state) {
    switch (state) {
    case TofState::Sleeping: return "sleeping";
    case TofState::Debouncing: return "debouncing";
    case TofState::Initializing: return "initializing";
    case TofState::Ranging: return "ranging";
    case TofState::PowerSaved: return "power_saved";
    case TofState::Error: return "offline";
    }
    return "offline";
}
} // namespace microduck::tof
