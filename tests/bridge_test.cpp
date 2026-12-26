#include "wire.hpp"
#include "bridge_axes.hpp"
#include <cassert>
#include <cmath>
#include <iostream>
#include <limits>
#include <thread>

using namespace microduck::bridge;
using namespace microduck::bridge::wire;
namespace {
template <class Callable> void rejects(Callable f) {
    try {
        f();
    } catch (const std::exception&) {
        return;
    }
    assert(false);
}
void unit() {
    const uint8_t probe[] = {0xa5, 0x5a, 2, 4, 1, 0, 0, 0, 'M', 'D', 'B', '1', 0x24, 0x3f};
    Frame f, ready;
    put32(f.data(), board);
    f.seal(2, 1, 4);
    assert(!std::memcmp(probe, f.raw.data(), sizeof(probe)));
    for (unsigned bit = 0; bit < 8 * sizeof(probe); bit++) {
        Decoder dec;
        for (unsigned i = 0; i < sizeof(probe); i++) {
            auto b = probe[i] ^ (i == bit / 8 ? 1u << (bit % 8) : 0u);
            assert(!dec.push(b, ready));
        }
        for (int i = 0; i < 244; i++)
            dec.push(0, ready);
        bool received = false;
        for (auto byte : probe)
            received |= dec.push(byte, ready);
        assert(received && ready.seq() == 1 && ready.type() == 2);
    }
    uint8_t bytes[13]{};
    const uint8_t expected[] = {0x1a, 0x24, 0, 0xeb, 0, 0x2e, 0x96, 0x12, 0, 0x0f, 0, 0x26, 0};
    encode_target(bytes, {{1, 10}, .81, .98, .025, 2., .04});
    assert(!std::memcmp(bytes, expected, sizeof(bytes)));
    rejects([&] { encode_target(bytes, {{3, 15}, 0, 1, 1}); });
    rejects([&] { encode_target(bytes, {{1, 1}, NAN}); });
    rejects([&] { encode_target(bytes, {{1, 1}, 2., 1e-12}); });
    rejects([&] { encode_target(bytes, {{1, 0}, 0., 0., -1.}); });
    uint8_t raw[54]{};
    raw[4] = 3;
    raw[5] = 10;
    put32(raw + 6, 0x3f800000);
    put32(raw + 22, 0x43340000);
    auto v = sample(raw, 54);
    assert(v.valid() && v.gravity[2] == -1 && std::abs(v.gyro_rad_s[0] - tau / 2) < 1e-6);
    put32(raw + 50, 2501);
    assert(!sample(raw, 54).valid());
    put32(raw + 50, 0);
    put32(raw + 6, 0x7f800000);
    assert(!sample(raw, 54).valid());
    auto q = mounting({0, 0, -1}, {-.5f, 0, -.8660254f});
    auto projected = body(v, q);
    assert(std::abs(projected.projected_gravity[2] + 1) < 1e-5);
    rejects([&] { mounting({1, 0, 0}, {1, 0, 0}); });
    rejects([&] { body(v, {0, 0, 0, 0}); });
    uint8_t motor[36] = {1, 0};
    const uint8_t feedback[] = {0xfc, 0xee, 0x10, 0x2c, 0x23, 0x17, 0x01, 0x00, 0x00, 0x00, 0x62, 0xc9, 0x17,
                                0x00, 0x00, 0x00, 0x00, 0x00, 0x40, 0x05, 0x00, 0x00, 0xce, 0x95, 0x2d, 0x31};
    std::memcpy(motor + 10, feedback, sizeof(feedback));
    auto j = raw_joint(motor);
    assert(j.mode == 1 && j.shell_c == 44 && j.voltage == 11.5);
    motor[14] ^= 1;
    rejects([&] { raw_joint(motor); });
    astra::BridgeAxes axes;
    Group g;
    g.count = 2;
    g.powered = true;
    g.joints[0].axis = {1, 10};
    g.joints[1].axis = {2, 10};
    rejects([&] { axes.discover(g); });
    g.joints[1].axis = {2, 11};
    axes.discover(g);
    g.joints[0].q = .81;
    g.joints[0].flags = 1;
    g.joints[0].voltage = 12.;
    axes.update_diagnostics(g);
    auto cmd = axes.target(10, {1, .04 / gear_ratio, 2 * gear_ratio, .81 * gear_ratio,
                                .98 / (gear_ratio * gear_ratio), .025 / (gear_ratio * gear_ratio)});
    encode_target(bytes, cmd);
    assert(!std::memcmp(bytes, expected, sizeof(bytes)));
    S288State actual{};
    assert(axes.feedback(10, g, actual) && std::abs(actual.rotor_position - .81 * gear_ratio) < 1e-6);
    g.joints[0].flags = 0;
    assert(!axes.feedback(10, g, actual));
    rejects([&] { axes.target(0, {1}); });
    std::cout << "MDB1 framing, 112 bit flips, SI units, mounting and policy mapping OK\n";
}
void integration(const char* socket, const char* path) {
    Client c(socket), other(socket);
    assert(c.version().confirmed);
    assert(c.status().status.rate == 100);
    assert(c.control(Setting::rate, 50).rate == 50);
    assert(c.sample().valid());
    assert(c.calibration().matrix[4] == 1);
    {
        Client owner(socket);
        owner.start(0);
        rejects([&] { other.start(0); });
        rejects([&] { other.drive(nullptr, 0); });
        rejects([&] { other.upgrade(path); });
        auto end = Clock::now() + 1s;
        Group g;
        while (!g.count && Clock::now() < end) {
            std::this_thread::sleep_for(5ms);
            g = owner.first();
        }
        assert(g.count == 15 && g.powered);
        std::array<Target, max_axes> targets{};
        for (unsigned i = 0; i < 15; i++) {
            const auto& j = g.joints[i];
            assert(j.healthy());
            targets[i] = {j.axis, j.q, .98, .025};
        }
        auto packet = owner.drive(targets, 15);
        assert(packet.retried && packet.count == 15 && packet.imu.valid() &&
               packet.time_us - packet.sent_us == 202);
        assert(owner.drive(nullptr, 0, false).count == 15);
        assert(c.sample().valid());
        // Closing only the owner must end the MCU session.
    }
    for (unsigned k = 0; k < 60 && c.version().powered(); k++)
        std::this_thread::sleep_for(5ms);
    assert(!c.version().powered());
    uint32_t last = 0;
    auto id = c.upgrade(path, false, false, [&](uint32_t done, uint32_t size) {
        assert(done >= last && done <= size);
        last = done;
    });
    assert(id.firmware == 0x501 && id.slot == b && id.confirmed && id.generation == 4 && id.size == last);
    rejects([&] { other.upgrade(path); }); // second trial has a wrong read-back CRC
    std::cout << "MDB1 PTY: IMU, exclusive 15-axis lease, lost ACK, client exit and A/B validation OK\n";
}
} // namespace
int main(int argc, char** argv) {
    try {
        if (argc == 3)
            integration(argv[1], argv[2]);
        else
            unit();
    } catch (const std::exception& e) {
        std::cerr << e.what() << std::endl;
        return 1;
    }
}
