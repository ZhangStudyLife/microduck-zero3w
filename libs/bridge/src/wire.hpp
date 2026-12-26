#pragma once
#include <microduck/bridge.hpp>
#include <array>
#include <chrono>
#include <cstring>
#include <stdexcept>
#include <vector>

namespace microduck::bridge::wire {
using Clock = std::chrono::steady_clock;
using Time = Clock::time_point;
using namespace std::chrono_literals;
constexpr uint32_t board = 0x3142444d, a = 0x08003000, b = 0x08011000, confirmed = 0xc011f18a;
constexpr double tau = 6.283185307179586;
constexpr uint32_t rates[] = {3000000, 2000000, 1000000, 6000000, 4000000, 921600, 460800, 115200};
inline int64_t ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();
}
inline uint16_t u16(const uint8_t* p) {
    return uint16_t(p[0]) | (uint16_t(p[1]) << 8);
}
inline uint32_t u32(const uint8_t* p) {
    return uint32_t(u16(p)) | (uint32_t(u16(p + 2)) << 16);
}
inline void put16(uint8_t* p, uint16_t n) {
    p[0] = uint8_t(n);
    p[1] = uint8_t(n >> 8);
}
inline void put32(uint8_t* p, uint32_t n) {
    put16(p, n);
    put16(p + 2, n >> 16);
}
inline float f32(const uint8_t* p) {
    auto n = u32(p);
    float f;
    std::memcpy(&f, &n, 4);
    return f;
}
uint16_t crc16(const uint8_t*, std::size_t);
uint32_t motor_crc(const uint8_t*);

struct Frame {
    std::array<uint8_t, 244> raw{};
    uint8_t type() const { return raw[2]; }
    uint8_t size() const { return raw[3]; }
    uint32_t seq() const { return u32(raw.data() + 4); }
    uint8_t* data() { return raw.data() + 8; }
    const uint8_t* data() const { return raw.data() + 8; }
    void seal(uint8_t type, uint32_t seq, unsigned len);
};

class Decoder {
    Frame current_{};
    unsigned used_ = 0;

  public:
    uint32_t bad = 0;
    void clear() { used_ = 0; }
    bool push(uint8_t byte, Frame& result);
};

void require(bool condition, const char* message);
void encode_target(uint8_t* out, const Target&);
Identity identity(const Frame&, uint32_t baud);
Imu sample(const uint8_t*, std::size_t len, uint32_t sequence = 0);
Group group(const uint8_t*, std::size_t len);
Group receipt(const Frame&, bool imu);
Joint raw_joint(const uint8_t* data);
struct Package {
    std::array<std::vector<uint8_t>, 2> images;
    uint32_t firmware = 0, revision = 0;
};
Package read_package(int fd);
} // namespace microduck::bridge::wire
