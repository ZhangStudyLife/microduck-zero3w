#pragma once
#include <microduck/s288.hpp>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <string>
#include <fcntl.h>
#include <unistd.h>

namespace joint {
using Clock = std::chrono::steady_clock;
using Time = Clock::time_point;
using namespace std::chrono_literals;

constexpr double ratio = 70070.0 / 243.0;
constexpr double rad = 3.141592653589793 / 180.0;
constexpr unsigned active_axes = 10;

inline constexpr const char* default_names[15] = {
    "right_ankle", "right_knee", "right_hip_pitch", "right_hip_roll", "right_hip_yaw",
    "left_ankle", "left_knee", "left_hip_pitch", "left_hip_roll", "left_hip_yaw",
    "motor_10", "motor_11", "motor_12", "motor_13", "motor_14"
};

inline constexpr double cal_offset_deg[15] = {
    -14.6370, +13.1495, +27.7865, +5.0000, 0.0,
    +14.6370, -13.1495, -27.7865, -5.0000, 0.0,
    0.0, 0.0, 0.0, 0.0, 0.0
};

inline double wrap(double x) { return x - 360.0 * std::floor((x + 180.0) / 360.0); }
inline double wrap360(double x) { x = std::fmod(x, 360.0); return x < 0.0 ? x + 360.0 : x; }

struct Config {
    std::string name;
    bool calibrated = false;
    double zero = 0;
    int direction = 1;
    double low = -1, high = 1, kp = 0.5, kd = 0.04;
};

inline bool valid(const Config& c) {
    for (double x : {c.zero, c.low, c.high, c.kp, c.kd})
        if (!std::isfinite(x)) return false;
    S288Command cmd;
    cmd.kp = c.kp / (ratio * ratio);
    cmd.kd = c.kd / (ratio * ratio);
    return S288Bus::valid_command(0, cmd)
        && !c.name.empty()
        && c.name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_") == std::string::npos
        && c.zero >= 0 && c.zero < 360
        && (c.direction == 1 || c.direction == -1)
        && c.low < 0 && c.high > 0 && c.high - c.low < 180;
}

inline std::array<Config, 15> defaults() {
    std::array<Config, 15> cs;
    for (unsigned i = 0; i < 15; ++i) cs[i].name = default_names[i];
    return cs;
}

// 固定九列格式，整份配置通过校验后才替换内存，错误时禁用所有关节。
inline bool load(const std::string& path, std::array<Config, 15>& cs) {
    auto candidate = defaults();
    std::array<bool, 15> seen{};
    std::ifstream file(path);
    if (!file) return false;
    std::string line;
    while (std::getline(file, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::istringstream in(line);
        unsigned id;
        int calibrated;
        Config c;
        std::string extra;
        if (!(in >> id >> c.name >> calibrated >> c.zero >> c.direction >> c.low >> c.high >> c.kp >> c.kd)
            || (in >> extra) || id >= 15 || seen[id] || (calibrated != 0 && calibrated != 1) || !valid(c))
            return false;
        c.calibrated = calibrated == 1;
        candidate[id] = c;
        seen[id] = true;
    }
    for (unsigned i = 0; i < 15; ++i) {
        if (!seen[i]) return false;
        for (unsigned j = 0; j < i; ++j)
            if (candidate[i].name == candidate[j].name) return false;
    }
    cs = candidate;
    return true;
}

inline bool save(const std::string& path, const std::array<Config, 15>& cs) {
    std::ostringstream out;
    out << std::setprecision(17);
    out << "# id name calibrated zero_sensor_deg direction min_deg max_deg kp kd\n";
    for (unsigned i = 0; i < 15; ++i) {
        const auto& c = cs[i];
        if (!valid(c)) return false;
        out << i << ' ' << c.name << ' ' << c.calibrated << ' ' << c.zero << ' ' << c.direction
            << ' ' << c.low << ' ' << c.high << ' ' << c.kp << ' ' << c.kd << '\n';
    }
    std::string tmp = path + ".tmp.XXXXXX";
    int fd = mkstemp(tmp.data());
    if (fd < 0) return false;
    std::string data = out.str();
    size_t done = 0;
    bool ok = true;
    while (done < data.size()) {
        ssize_t n = write(fd, data.data() + done, data.size() - done);
        if (n <= 0) { ok = false; break; }
        done += size_t(n);
    }
    if (ok && fsync(fd) < 0) ok = false;
    if (close(fd) < 0) ok = false;
    if (ok && rename(tmp.c_str(), path.c_str()) < 0) ok = false;
    if (!ok) unlink(tmp.c_str());
    return ok;
}

// 零力矩释放指令：mode=1 且 kp=kd=torque=speed=pos=0，主动零电流无电磁制动。
inline S288Command relax_command() {
    S288Command cmd;
    cmd.mode = 1;
    return cmd;
}

struct State {
    S288State feedback{};
    Time good{}, ramp_time{};
    bool enabled = false, clear_pending = false;
    double anchor_rotor = 0, anchor_joint = 0;
    double target = 0, cmd_target = 0;
    std::string last_reason;
    int stage = 0; // 零位、正向、负向、保存。
    Config draft;

    bool fresh(Time now) const { return good != Time{} && now - good <= 100ms; }
    double q(const Config& c) const { return c.direction * wrap(feedback.output_degrees - c.zero); }
    double torque_out_nm(const Config& c) const { return c.direction * feedback.rotor_torque * ratio; }

    void stop() {
        enabled = false;
        target = cmd_target = 0;
        stage = 0;
    }

    void disable(const std::string& reason) {
        last_reason = reason;
        stop();
    }

    void disconnect() {
        if (enabled) disable("offline");
        good = {};
        feedback.timeout = 0;
        clear_pending = false;
    }

    void observe(const S288State& f, Time now) {
        if (!f.timeout) clear_pending = false;
        else if (!feedback.timeout) clear_pending = true;
        feedback = f;
        good = now;
        if (f.error) disable("motor_error_" + std::to_string(f.error));
        else if (f.case_temp >= 95) disable("case_temp");
        else if (f.winding_temp >= 90) disable("winding_temp");
        else if (f.timeout && enabled) disable("timeout");
    }

    std::string arm(const Config& c, Time now) {
        if (!c.calibrated) return "ERR uncalibrated";
        if (stage) return "ERR calibrating";
        if (!fresh(now)) return "ERR offline";
        if (feedback.error || feedback.case_temp >= 95 || feedback.winding_temp >= 90)
            return "ERR " + last_reason;
        if (feedback.timeout) return "ERR timeout";
        if (!enabled) {
            anchor_rotor = feedback.rotor_position;
            anchor_joint = cmd_target = q(c);
            target = std::clamp(cmd_target, c.low, c.high);
            ramp_time = now;
            enabled = true;
            last_reason.clear();
        }
        return "OK enabled";
    }

    std::string move(const Config& c, double value) {
        if (!c.calibrated) return "ERR uncalibrated";
        if (!enabled) return "ERR disabled";
        target = std::clamp(value, c.low, c.high);
        return "OK";
    }

    S288Command command(const Config& c, Time now, bool fast = false) {
        if (clear_pending) {
            clear_pending = false;
            return S288Command{}; // 一个 timeout 上升沿只发一帧 mode=0。
        }
        if (enabled && !fresh(now)) disable("offline");
        if (!enabled) return relax_command();
        const double dt = std::chrono::duration<double>(now - ramp_time).count();
        ramp_time = now;
        if (fast) {
            cmd_target += 0.75 * (target - cmd_target);
        } else {
            const double step = 30.0 * dt;
            cmd_target += std::clamp(target - cmd_target, -step, step);
        }
        const double rotor_target = anchor_rotor + c.direction * (cmd_target - anchor_joint) * rad * ratio;
        const double tau = (c.kp * (rotor_target - feedback.rotor_position) - c.kd * feedback.rotor_speed) / ratio;
        if (!fast && std::abs(tau) > 0.25) {
            disable("torque_limit");
            return relax_command();
        }
        S288Command cmd;
        cmd.mode = 1;
        cmd.position = rotor_target;
        cmd.kp = c.kp / (ratio * ratio);
        cmd.kd = c.kd / (ratio * ratio);
        return cmd;
    }
};
} // namespace joint
