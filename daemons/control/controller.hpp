#pragma once
#include "joints.hpp"
#include <array>
#include <chrono>
#include <mutex>
#include <string>

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
struct Motor {
    joint::State joint;
    Clock::time_point probe{};
    unsigned misses=0, failures=0, successes=0, foc_sent=0, last_mode=0;
    long long max_us=0;
    bool offline=false, clear=false;
};

extern std::array<Motor,15> motors;
extern std::mutex mutex;
extern unsigned long rounds, overruns;
extern bool bus_fault, config_ok;
extern std::array<joint::Config,15> configs;
extern const std::string config_path;

std::string request(const std::string& text);
