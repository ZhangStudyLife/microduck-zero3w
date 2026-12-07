#include "controller.hpp"
#include <thread>
#include <sys/stat.h>
#include <cassert>
#include <iostream>

// 链接器只在此测试中替换 fsync，证明持久化等待磁盘时没有占用控制锁。
// NOLINTNEXTLINE(bugprone-reserved-identifier): GNU ld --wrap symbol.
extern "C" int __real_fsync(int);
// NOLINTNEXTLINE(bugprone-reserved-identifier): GNU ld --wrap symbol.
extern "C" int __wrap_fsync(int fd) {
    bool acquired = false;
    std::thread probe([&] { acquired = mutex.try_lock(); if (acquired) mutex.unlock(); });
    probe.join();
    assert(acquired);
    return __real_fsync(fd);
}

void expect(const std::string& cmd, const char* prefix) {
    auto reply = request(cmd);
    if (reply.rfind(prefix, 0) != 0) {
        std::cerr << cmd << " -> " << reply << '\n';
        assert(false);
    }
}

int main() {
    const auto now = Clock::now();
    joint::Config c = joint::defaults()[0];
    c.low = -40;
    c.high = 60;
    c.zero = 359;
    c.kp = 1;
    S288State f{};
    f.output_degrees = 9;
    f.rotor_position = 100;
    joint::State j;
    j.observe(f, now);
    auto relaxed = [](const S288Command& cmd) {
        return cmd.mode == 1 && cmd.position == 0 && cmd.speed == 0 && cmd.torque == 0
            && cmd.kp == 0 && cmd.kd == 0;
    };
    assert(relaxed(j.command(c, now)) && j.q(c) == 10);
    assert(j.arm(c, now) == "ERR uncalibrated" && j.move(c, 5) == "ERR uncalibrated");
    c.calibrated = true;
    assert(j.arm(c, now) == "OK enabled");
    assert(j.command(c, now).position == 100);
    j.move(c, 90);
    assert(j.target == 60);
    j.command(c, now + 20ms);
    assert(std::abs(j.cmd_target - 10.6) < 1e-9);
    j.move(c, -90);
    assert(j.target == -40);
    j.command(c, now + 21ms);
    assert(std::abs(j.cmd_target - 10.57) < 1e-9);

    f.rotor_speed = 2 * joint::ratio / c.kd;
    j.observe(f, now + 25ms);
    assert(relaxed(j.command(c, now + 25ms)) && !j.enabled && j.last_reason == "torque_limit");
    f.rotor_speed = 0;
    j.observe(f, now + 30ms);
    assert(j.arm(c, now + 30ms) == "OK enabled" && j.last_reason.empty());
    assert(relaxed(j.command(c, now + 140ms)) && j.last_reason == "offline");

    f.timeout = 1;
    j.observe(f, now);
    assert(j.command(c, now).mode == 0);
    j.observe(f, now);
    assert(relaxed(j.command(c, now)));
    f.timeout = 0;
    j.observe(f, now);
    assert(j.arm(c, now) == "OK enabled");
    f.winding_temp = 90;
    j.observe(f, now);
    assert(!j.enabled && j.last_reason == "winding_temp");
    f.winding_temp = 89;
    f.case_temp = 95;
    j.observe(f, now);
    assert(j.arm(c, now) == "ERR case_temp");

    config_ok = true;
    auto sample = [&](unsigned id, double angle) {
        S288State feedback{};
        feedback.id = id;
        feedback.output_degrees = angle;
        motors[id].joint.observe(feedback, Clock::now());
    };
    sample(0, 359);
    sample(5, 120);
    expect("calibrate-zero-all", "OK captured 2");
    assert(!configs[0].calibrated && configs[0].zero == 359);
    expect("joint calibrate 0 begin", "OK");
    expect("joint calibrate 0 reuse-zero", "OK");
    sample(0, 49);
    expect("joint calibrate 0 upper", "OK");
    sample(0, 329);
    expect("joint calibrate 0 lower", "OK");
    expect("joint calibrate 0 center", "OK");
    assert(std::abs(configs[0].zero - 13.637) < 1e-6);
    assert(std::abs(configs[0].low - (-41.637)) < 1e-6 && std::abs(configs[0].high - 32.363) < 1e-6);
    expect("joint calibrate 5 begin", "OK");
    expect("joint calibrate 5 zero", "OK");
    sample(5, 75);
    expect("joint calibrate 5 upper", "OK");
    sample(5, 145);
    expect("joint calibrate 5 lower", "OK");
    expect("joint calibrate 5 center", "OK");
    assert(std::abs(configs[5].zero - 134.637) < 1e-6 && configs[5].direction == -1);
    assert(std::abs(configs[5].low - (-7.363)) < 1e-6 && std::abs(configs[5].high - 56.637) < 1e-6);
    sample(0, 123);
    sample(5, 234);
    expect("calibrate-zero-all", "ERR already_calibrated");
    assert(std::abs(configs[0].zero - 13.637) < 1e-6 && std::abs(configs[5].zero - 134.637) < 1e-6);
    sample(1, 88);
    expect("calibrate-zero-all", "OK captured 1");
    assert(std::abs(configs[0].zero - 13.637) < 1e-6 && configs[1].zero == 88 && !configs[1].calibrated && std::abs(configs[5].zero - 134.637) < 1e-6);
    sample(0, 14);
    sample(5, 135);
    expect("joint arm right_ankle", "OK");
    expect("joint arm left_ankle", "OK");
    expect("joint move 5 80", "OK");
    assert(std::abs(motors[5].joint.target - 56.637) < 1e-6);
    S288State bad{};
    bad.error = 512;
    motors[0].joint.observe(bad, Clock::now());
    assert(!motors[0].joint.enabled && motors[5].joint.enabled && motors[0].joint.last_reason == "motor_error_512");
    expect("home-all", "OK");
    assert(motors[5].joint.target == 0 && !motors[0].joint.enabled);
    expect("relax-all", "OK");
    assert(!motors[5].joint.enabled);
    expect("joint calibrate 5 begin", "OK");
    expect("joint calibrate 5 cancel", "OK");
    assert(motors[5].joint.stage == 0);
    auto js = request("status-json");
    assert(js.size() < 4096 && js.find("\"last_reason\":\"motor_error_512\"") != std::string::npos);
    assert(configs[3].name == "right_hip_roll" && configs[5].name == "left_ankle");

    assert(rename("joints.conf", "original.conf") == 0 && mkdir("joints.conf", 0700) == 0);
    expect("joint params 0 1.2 0.05", "ERR");
    assert(configs[0].kp == 0.5);
    assert(rmdir("joints.conf") == 0 && rename("original.conf", "joints.conf") == 0);
    expect("joint params 0 1.2 0.05", "OK");
    auto saved = joint::defaults();
    assert(joint::load("joints.conf", saved) && saved[0].kp == 1.2 && std::abs(saved[5].low - (-7.363)) < 1e-6);
}
