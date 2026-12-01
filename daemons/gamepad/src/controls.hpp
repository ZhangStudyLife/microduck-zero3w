#pragma once
#include <algorithm>
#include <array>
#include <charconv>
#include <string_view>

struct AxisScale {
    double center;
    double negative;
    double positive;

    double normalize(int value) const {
        const double offset = value - center;
        return std::clamp(offset * (offset < 0.0 ? negative : positive),
                          negative == 0.0 ? 0.0 : -1.0, 1.0);
    }
};

struct Rumble {
    std::array<int, 4> motors{};
    int duration = 0;
};

inline bool parse_rumble(std::string_view request, Rumble& effect) {
    constexpr std::string_view command = "rumble ";
    if (request.substr(0, command.size()) != command) {
        return false;
    }
    request.remove_prefix(command.size());
    for (int& strength : effect.motors) {
        const char* end = request.data() + request.size();
        const auto result = std::from_chars(request.data(), end, strength);
        if (result.ec != std::errc{} || strength < 0 || strength > 100
            || result.ptr == end || *result.ptr != ' ') {
            return false;
        }
        request.remove_prefix(result.ptr - request.data() + 1);
    }
    const char* end = request.data() + request.size();
    const auto result = std::from_chars(request.data(), end, effect.duration);
    return result.ec == std::errc{} && result.ptr == end && effect.duration >= 0
           && effect.duration <= 2550 && effect.duration % 10 == 0
           && (effect.duration != 0 || std::all_of(effect.motors.begin(), effect.motors.end(),
                                                  [](int value) { return value == 0; }));
}
