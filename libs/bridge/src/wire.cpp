#include "wire.hpp"
#include <algorithm>
#include <cmath>
#include <limits>

namespace microduck::bridge::wire {
void require(bool ok, const char* why) {
    if (!ok)
        throw std::runtime_error(why);
}
uint16_t crc16(const uint8_t* p, std::size_t n) {
    uint16_t v = 65535;
    while (n--) {
        uint16_t x = (v >> 8) ^ *p++;
        x ^= x >> 4;
        v = uint16_t((v << 8) ^ (x << 12) ^ (x << 5) ^ x);
    }
    return v;
}
uint32_t motor_crc(const uint8_t* p) {
    uint32_t c = 0xffffffff;
    for (unsigned i = 0; i < 20; i += 4) {
        c ^= u32(p + i);
        for (unsigned j = 0; j < 32; j++)
            c = (c << 1) ^ ((c >> 31) * 0x04c11db7u);
    }
    return c;
}
void Frame::seal(uint8_t kind, uint32_t id, unsigned length) {
    require(length <= raw.size() - 10, "frame too large");
    raw[0] = 0xa5;
    raw[1] = 0x5a;
    raw[2] = kind;
    raw[3] = uint8_t(length);
    put32(raw.data() + 4, id);
    put16(data() + length, crc16(raw.data() + 2, length + 6));
}
bool Decoder::push(uint8_t value, Frame& out) {
    if (!used_ && value != 0xa5)
        return false;
    auto* p = current_.raw.data();
    p[used_++] = value;
    while (used_) {
        if (p[0] == 0xa5 && (used_ == 1 || p[1] == 0x5a)) {
            if (used_ < 4)
                return false;
            const unsigned size = 10u + p[3];
            if (size <= current_.raw.size()) {
                if (used_ < size)
                    return false;
                if (crc16(p + 2, size - 4) == u16(p + size - 2)) {
                    std::memcpy(out.raw.data(), p, size);
                    used_ -= size;
                    if (used_)
                        std::memmove(p, p + size, used_);
                    return true;
                }
                ++bad;
            }
        }
        --used_;
        if (used_)
            std::memmove(p, p + 1, used_);
    }
    return false;
}
namespace {
uint8_t address(Axis a) {
    require(a.bus >= 1 && a.bus <= 3 && a.id < 15, "invalid bus or broadcast ID");
    return uint8_t((a.bus << 4) | a.id);
}
template <class T> T quantize(double x) {
    const auto rounded = std::nearbyint(x);
    require(std::isfinite(rounded) && rounded >= std::numeric_limits<T>::min() &&
                rounded <= std::numeric_limits<T>::max(),
            "S288 value out of range");
    return static_cast<T>(rounded);
}
void convert(Joint& j) {
    j.q = j.rotor_raw * (tau / (gear_ratio * 32768));
    j.velocity = j.speed_raw * (tau / (gear_ratio * 2.56));
    j.output_deg = j.output_raw * (360. / 8192.);
    j.torque_nm = j.torque_raw * (gear_ratio / 256000);
}
} // namespace
void encode_target(uint8_t* out, const Target& t) {
    out[0] = address(t.axis);
    require(t.kp >= 0 && t.kd >= 0, "negative gain");
    const auto kp = quantize<int16_t>(t.kp * (1280000 / (gear_ratio * gear_ratio)));
    const auto kd = quantize<int16_t>(t.kd * (128000000 / (gear_ratio * gear_ratio)));
    require((kp || !t.kp) && (kd || !t.kd), "gain rounds to zero");
    put16(out + 1, quantize<int16_t>(t.feedforward_nm * 256000 / gear_ratio));
    put16(out + 3, quantize<int16_t>(t.velocity * gear_ratio * 2.56 / tau));
    put32(out + 5, quantize<int32_t>(t.q * gear_ratio * 32768 / tau));
    put16(out + 9, kp);
    put16(out + 11, kd);
}
Identity identity(const Frame& f, uint32_t rate) {
    auto p = f.data();
    require(f.type() == 3 && f.size() == 80 && u32(p) == board && u32(p + 44) == 8, "wrong bridge identity");
    Identity i;
    i.protocol = u32(p + 4);
    i.firmware = u32(p + 8);
    i.revision = u32(p + 12);
    i.baud = u32(p + 16);
    i.time_us = u32(p + 24);
    i.slot = u32(p + 28);
    i.generation = u32(p + 32);
    i.confirmed = u32(p + 36) == confirmed;
    i.flags = u32(p + 40);
    for (std::size_t k = 0; k < i.supported.size(); k++)
        i.supported[k] = u32(p + 48 + 4 * k);
    require(i.baud == rate && i.protocol >> 16 == 1 && !u32(p + 20) &&
                std::find(i.supported.begin(), i.supported.end(), rate) != i.supported.end(),
            "baud or protocol mismatch");
    return i;
}
Imu sample(const uint8_t* p, std::size_t len, uint32_t id) {
    require((len == 46 || len == 54) && p[5] == 10, "invalid IMU payload");
    Imu v;
    v.flags = p[4];
    v.time_us = u32(p);
    v.sample = len == 54 ? u32(p + 46) : id;
    v.age_us = len == 54 ? u32(p + 50) : 0;
    float norm = 0;
    for (std::size_t i = 0; i < 4; ++i) {
        v.quaternion[i] = f32(p + 6 + 4 * i);
        norm += v.quaternion[i] * v.quaternion[i];
    }
    if (!(norm > 0.96f && norm < 1.04f) || v.age_us > 2500)
        v.flags &= ~1u;
    for (std::size_t i = 0; i < 3; ++i) {
        v.gyro_rad_s[i] = f32(p + 22 + 4 * i) * float(tau / 360.);
        v.accel_g[i] = f32(p + 34 + 4 * i);
        if (!std::isfinite(v.gyro_rad_s[i]) || !std::isfinite(v.accel_g[i]))
            v.flags &= ~1u;
    }
    if (v.valid()) {
        const auto [w, x, y, z] = v.quaternion;
        v.gravity = {2 * (w * y - x * z) / norm, -2 * (w * x + y * z) / norm, 2 * (x * x + y * y) / norm - 1};
    } else {
        v.gyro_rad_s = {};
        v.accel_g = {};
        v.quaternion = {};
    }
    return v;
}
Group group(const uint8_t* p, std::size_t len) {
    require(len >= 6 && p[5] <= max_axes && len == 6u + 11u * p[5], "invalid group");
    Group g;
    g.time_us = u32(p);
    g.powered = p[4] != 0;
    g.count = p[5];
    p += 6;
    for (unsigned i = 0; i < g.count; ++i, p += 11) {
        Axis axis{uint8_t(p[0] >> 4), uint8_t(p[0] & 15)};
        address(axis);
        require(!g.find(axis), "duplicate feedback");
        auto& j = g.joints[i];
        j.axis = axis;
        j.flags = p[1];
        j.mode = 1;
        if (!j.fresh())
            continue;
        j.voltage = p[2] * .5;
        j.output_raw = u16(p + 3);
        require(j.output_raw < 8192, "bad joint encoder");
        j.speed_raw = int16_t(u16(p + 5));
        j.rotor_raw = int32_t(u32(p + 7));
        j.errors = (j.flags >> 2) & 1;
        j.warning = (j.flags >> 3) & 1;
        convert(j);
    }
    return g;
}
Group receipt(const Frame& f, bool imu) {
    const auto* p = f.data();
    require(f.size() >= 9 && f.type() == (imu ? 0x43 : 0x41), "invalid command receipt");
    if (p[0])
        throw std::runtime_error("drive rejected, result " + std::to_string(p[0]));
    const unsigned extra = imu ? 54 : 0;
    require(f.size() >= 15 + extra, "incomplete receipt");
    Group g = group(p + 9, f.size() - 9 - extra);
    g.sequence = f.seq();
    g.accepted_us = u32(p + 1);
    g.sent_us = u32(p + 5);
    if (imu)
        g.imu = sample(p + f.size() - 54, 54);
    require(g.powered, "motor power off");
    return g;
}
Joint raw_joint(const uint8_t* p) {
    Joint j;
    j.axis = {p[0], p[1]};
    address(j.axis);
    j.replies = u32(p + 2);
    j.losses = u32(p + 6);
    p += 10;
    require(p[0] == 0xfc && p[1] == 0xee && (p[2] & 15) == j.axis.id && motor_crc(p + 2) == u32(p + 22),
            "bad S288 frame");
    j.mode = (p[2] >> 4) & 7;
    j.shell_c = int8_t(p[3]);
    j.winding_c = p[4];
    j.voltage = p[5] * .5;
    j.torque_raw = int16_t(u16(p + 6));
    j.speed_raw = int16_t(u16(p + 8));
    j.rotor_raw = int32_t(u32(p + 10));
    j.errors = u32(p + 14);
    j.output_raw = u16(p + 18) & 8191;
    j.warning = p[19] >> 5;
    j.flags = ((p[2] >> 7) << 1) | (j.errors ? 4 : 0) | (j.warning ? 8 : 0);
    convert(j);
    return j;
}
} // namespace microduck::bridge::wire
