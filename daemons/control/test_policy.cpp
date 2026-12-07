#include "policy.hpp"
#include <microduck/ipc/unix_address.hpp>
#include <json-c/json.h>
#include <cassert>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <vector>

namespace {
double at(json_object* row, const char* key, size_t i) {
    return json_object_get_double(json_object_array_get_idx(json_object_object_get(row, key), i));
}

template<class T, size_t N>
double error(const std::array<T, N>& values, json_object* row, const char* key) {
    double maximum = 0;
    assert(json_object_array_length(json_object_object_get(row, key)) == N);
    for (size_t i = 0; i < N; ++i) {
        assert(std::isfinite(values[i]));
        maximum = std::max(maximum, std::abs(values[i] - at(row, key, i)));
    }
    return maximum;
}

std::vector<uint8_t> imu_fast_frame(Clock::time_point ts, const std::array<float, 4>& quat,
                                    const std::array<float, 3>& gyro_dps, uint8_t mask = 0x0a) {
    const uint8_t payload_len = uint8_t(6 + ((mask & 2) ? 16 : 0) + ((mask & 8) ? 24 : 0));
    std::vector<uint8_t> pkt(size_t(18) + payload_len, 0);
    const auto ns = uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(ts.time_since_epoch()).count());
    for (unsigned i = 0; i < 8; ++i) pkt[i] = uint8_t(ns >> (8 * i));
    pkt[8] = 0xa5; pkt[9] = 0x5a; pkt[10] = 0x01; pkt[11] = payload_len;
    pkt[20] = 0x01; pkt[21] = mask;
    size_t pos = 22;
    auto put_f32 = [&](float v) {
        uint32_t bits;
        std::memcpy(&bits, &v, sizeof(bits));
        for (unsigned i = 0; i < 4; ++i) pkt[pos++] = uint8_t(bits >> (8 * i));
    };
    if (mask & 2) for (float v : quat) put_f32(v);
    if (mask & 8) {
        for (float v : gyro_dps) put_f32(v);
        put_f32(0); put_f32(0); put_f32(1);
    }
    return pkt;
}
}

int main(int argc, char** argv) {
    assert(argc == 3);
    Policy fixed;
    fixed.load(argv[1]);
    policy.load(argv[1]);
    char tmp[] = "/tmp/microduck-policy-test-XXXXXX";
    assert(mkdtemp(tmp));
    const auto path = std::filesystem::path(tmp) / "imu/state-1khz.sock";
    std::filesystem::create_directory(path.parent_path());
    sockaddr_un address{};
    assert(unix_address(address, path.string()));
    const int server = socket(AF_UNIX, SOCK_SEQPACKET, 0);
    assert(bind(server, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0 && listen(server, 1) == 0);
    policy.inputs(tmp);
    auto now = Clock::now();
    policy.poll_inputs(now);
    const int client = accept(server, nullptr, nullptr);
    assert(client >= 0);
    std::unique_ptr<json_object, decltype(&json_object_put)> vectors(json_object_from_file(argv[2]), json_object_put);
    assert(vectors && json_object_array_length(vectors.get()) == 5);
    config_ok = true;
    for (unsigned i = 0; i < 10; ++i) {
        auto& c = configs[i];
        c.calibrated = true;
        c.direction = i % 2 ? -1 : 1;
        c.zero = 174;
        c.low = i ? -75 : -.03/joint::rad;
        c.high = i ? 75 : .04/joint::rad;
    }
    std::array<double, 10> q0_deg{};
    double gravity_error = 0, history_error = 0, fixed_error = 0, action_error = 0, goal_error = 0;
    for (unsigned k = 0; k < 5; ++k) {
        auto* row = json_object_array_get_idx(vectors.get(), k);
        std::array<float, 4> quat{float(at(row,"quat",0)), float(at(row,"quat",1)),
                                  float(at(row,"quat",2)), float(at(row,"quat",3))};
        std::array<float, 3> gyro{float(at(row,"gyro_dps",0)), float(at(row,"gyro_dps",1)), float(at(row,"gyro_dps",2))};
        auto imu = imu_fast_frame(now, quat, gyro);
        assert(send(client, imu.data(), imu.size(), 0) == ssize_t(imu.size()));
        policy.poll_inputs(now);
        for (unsigned i = 0; i < 10; ++i) {
            auto& j = motors[i].joint;
            j.good = now;
            const double q_deg = configs[i].direction * joint::wrap(at(row, "encoder_deg", i) - configs[i].zero);
            if (k == 0) q0_deg[i] = q_deg;
            // 第 1 拍起在 OutPos 上故意注入 +3.5° 纹波，验证策略观测改用转子折算角不受污染。
            j.feedback.output_degrees = at(row, "encoder_deg", i) + (k ? 3.5 : 0.0);
            j.feedback.rotor_speed = at(row, "rotor_speed", i);
            j.feedback.rotor_position = (12 + i) + configs[i].direction * (q_deg - q0_deg[i]) * joint::rad * joint::ratio;
        }
        if (k == 0) {
            assert(policy.start(false, now) == "OK");
            auto& j = motors[1].joint;
            const auto start_deg = j.anchor_joint;
            imu = imu_fast_frame(now + 500ms, quat, gyro);
            assert(send(client, imu.data(), imu.size(), 0) == ssize_t(imu.size()));
            policy.poll_inputs(now+500ms);
            for (auto& m : motors) m.joint.good = now+500ms;
            Policy::Sample prep_sample;
            policy.tick(now+500ms, prep_sample);
            assert(std::abs(policy.applied[1] - .5*start_deg*joint::rad) < 1e-12);
            now += 1s;
            imu = imu_fast_frame(now, quat, gyro);
            assert(send(client, imu.data(), imu.size(), 0) == ssize_t(imu.size()));
            policy.poll_inputs(now);
            for (auto& m : motors) m.joint.good = now;
            policy.tick(now, prep_sample);
            assert(policy.state == Policy::RUN && policy.steps == 0);
            for (unsigned i = 0; i < 10; ++i) {
                assert(std::abs(policy.applied[i]) < 1e-12 && std::abs(policy.goal[i]) < 1e-12);
                motors[i].joint.feedback.rotor_position = motors[i].joint.anchor_rotor;
                motors[i].joint.feedback.rotor_speed = at(row,"rotor_speed",i);
            }
            now += 20ms;
            imu = imu_fast_frame(now, quat, gyro);
            assert(send(client, imu.data(), imu.size(), 0) == ssize_t(imu.size()));
            policy.poll_inputs(now);
        }
        policy.web_command(at(row,"cmd",0), at(row,"cmd",1), at(row,"cmd",2), now);
        Policy::Sample sample;
        policy.tick(now, sample);
        policy.record(sample);
        assert(policy.state == Policy::RUN && policy.steps == k+1);
        gravity_error = std::max(gravity_error, error(policy.gravity, row, "gravity"));
        history_error = std::max(history_error, error(policy.history, row, "obs"));
        action_error = std::max(action_error, error(policy.action, row, "action"));
        goal_error = std::max(goal_error, error(policy.goal, row, "goal"));
        for (size_t i = 0; i < fixed.history.size(); ++i) fixed.history[i] = at(row, "obs", i);
        fixed.infer();
        fixed_error = std::max(fixed_error, error(fixed.action, row, "action"));
        for (unsigned i = 0; i < 10; ++i) {
            const auto& j = motors[i].joint;
            const auto out = policy.command(i);
            const double expected = j.anchor_rotor + configs[i].direction
                * (sample.goal[i] - j.anchor_joint*joint::rad) * joint::ratio;
            assert(std::abs(out.position - expected) < 1e-3);
            assert(std::abs(out.kp*joint::ratio*joint::ratio-2.98828) < 1e-10);
            assert(std::abs(out.kd*joint::ratio*joint::ratio-.08443) < 1e-10);
        }
        now += 20ms;
    }
    const auto trace = policy.trace();
    assert(trace.find("total=5\n") != std::string::npos);
    assert(trace.find("\n5,") != std::string::npos);
    std::cout << "five frames: gravity=" << gravity_error << " history=" << history_error
              << " fixed_action=" << fixed_error << " closed_loop_action=" << action_error
              << " goal=" << goal_error << std::endl;
    assert(gravity_error < 1e-6 && history_error < 1e-5 && fixed_error < 1e-5 && action_error < 1e-5 && goal_error < 1e-5);
    auto tick_cmd = [&](double vx) {
        now += 20ms;
        auto imu = imu_fast_frame(now, {1,0,0,0}, {0,0,0});
        assert(send(client, imu.data(), imu.size(), 0) == ssize_t(imu.size()));
        policy.poll_inputs(now);
        for (auto& m : motors) {
            m.joint.good = now;
            m.joint.feedback.rotor_speed = 0;
        }
        policy.web_command(vx, 0, 0, now);
        Policy::Sample sample;
        policy.tick(now, sample);
        assert(policy.state == Policy::RUN && sample.cmd[0] == vx);
    };
    for (int i = 0; i < 20; ++i) tick_cmd(0);
    // 接管混入完成后，指令在零与非零之间切换时，策略输出应 100% 直通，不再截断闭环。
    for (double vx : {-.10, 0., .15}) {
        tick_cmd(vx);
        for (unsigned id = 0; id < 10; ++id) {
            assert(std::abs(policy.applied[id] - policy.goal[id]) < 1e-12);
        }
    }
    close(client);
    close(server);
    std::filesystem::remove_all(tmp);
}
