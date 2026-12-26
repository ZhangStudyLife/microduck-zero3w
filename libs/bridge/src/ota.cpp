#include "device.hpp"
#include <algorithm>
#include <cerrno>
#include <system_error>
#include <thread>
#include <zlib.h>
namespace microduck::bridge::wire {
std::array<uint32_t, 6> Device::boot(const uint8_t* p, std::size_t length) {
    auto f = transfer(0x20, p, length, next(), 1s);
    require(f.size() == 26 && f.data()[0] == p[0] && !f.data()[1], "bootloader rejected update");
    std::array<uint32_t, 6> r{};
    for (std::size_t i = 0; i < r.size(); i++)
        r[i] = u32(f.data() + 2 + 4 * i);
    return r;
}
Identity Device::confirm(const Package& pkg, uint32_t target, uint32_t generation, bool allow) {
    set_rate(default_baud);
    const auto deadline = Clock::now() + 9s;
    bool requested = false;
    const auto& selected = pkg.images[target == b];
    const auto crc = crc32(0, selected.data(), selected.size());
    while (Clock::now() < deadline) {
        Identity v;
        try {
            v = hello(120ms);
        } catch (const std::exception&) {
            continue;
        }
        require(v.slot == target && v.generation == generation, "candidate rolled back");
        require(v.revision == pkg.revision && v.firmware == pkg.firmware,
                "running candidate identity mismatch");
        require(!(v.flags & 6), "motor power or fault during trial");
        if (v.firmware >= 0x501 && (v.confirmed || v.time_us > 1500000)) {
            v = version();
            require(v.firmware == pkg.firmware && v.revision == pkg.revision && v.generation == generation &&
                        v.slot == target && !(v.flags & 6) && v.size == selected.size() && v.crc32 == crc,
                    "running image checksum mismatch");
        }
        if (v.confirmed) {
            require(requested, "unexpected confirmation");
            if (allow || (v.flags & 1))
                return v;
        } else if (v.time_us > 1500000 && (allow || (v.flags & 1))) {
            try {
                if (!allow && !latest().valid())
                    continue;
                requested = true;
                control(7, allow);
            } catch (const std::system_error& e) {
                if (e.code().value() != ETIMEDOUT)
                    throw;
            }
            std::this_thread::sleep_for(220ms);
        }
        std::this_thread::sleep_for(50ms);
    }
    throw std::runtime_error("no confirmed application after update");
}
Identity Device::upgrade(const Package& pkg, bool recovery, bool allow, const Progress& progress) {
    require(!driving(), "release motors first");
    connect();
    if (!recovery) {
        auto v = hello();
        require(v.confirmed && !v.powered() && (v.slot == a || v.slot == b),
                "need idle confirmed A/B application");
        try {
            control(3);
        } catch (const std::system_error& e) {
            if (e.code().value() != ETIMEDOUT)
                throw;
        }
        std::this_thread::sleep_for(550ms);
    }
    set_rate(115200);
    const uint8_t info = 1;
    const auto deadline = Clock::now() + 6s;
    const uint32_t nonce = next();
    Frame ack;
    for (;;) {
        require(Clock::now() < deadline, "bootloader not responding");
        try {
            ack = transfer(0x20, &info, 1, nonce, 45ms);
            break;
        } catch (const std::system_error& e) {
            if (e.code().value() != ETIMEDOUT)
                throw;
        }
    }
    const auto* p = ack.data() + 2;
    require(ack.size() == 26 && u16(ack.data()) == 1 && u32(p) == board && u32(p + 20) == 57344,
            "bootloader identity");
    uint32_t current = u32(p + 4), gen = u32(p + 8), target = u32(p + 16);
    require((current == 0 || current == a || current == b) && target == (current == a ? b : a) &&
                gen != UINT32_MAX,
            "inactive slot unavailable");
    const auto& bytes = pkg.images[target == b];
    const uint32_t size = bytes.size();
    if (progress)
        progress(0, size);
    uint8_t block[133] = {2};
    put32(block + 1, board);
    put32(block + 5, target);
    put32(block + 9, size);
    put32(block + 13, crc32(0, bytes.data(), size));
    try {
        boot(block, 17);
    } catch (const std::system_error& e) {
        if (e.code().value() != ETIMEDOUT)
            throw;
        boot(block, 17);
    }
    block[0] = 3;
    for (uint32_t off = 0; off < size;) {
        auto n = std::min<uint32_t>(128, size - off);
        put32(block + 1, off);
        std::memcpy(block + 5, bytes.data() + off, n);
        uint32_t cursor;
        try {
            cursor = boot(block, 5 + n)[3];
        } catch (const std::system_error& e) {
            if (e.code().value() != ETIMEDOUT)
                throw;
            auto state = boot(&info, 1);
            require(state[0] == board && state[1] == current && state[2] == gen && state[4] == target,
                    "target reset during transfer");
            cursor = state[3];
            if (cursor == off)
                cursor = boot(block, 5 + n)[3];
        }
        require(cursor == off + n, "wrong OTA cursor");
        off = cursor;
        if (progress && (!(off % 4096) || off == size))
            progress(off, size);
    }
    // The final on-device identity check is required even if the reset ACK was lost.
    for (uint8_t op : {4, 5}) {
        try {
            boot(&op, 1);
        } catch (const std::system_error& e) {
            if (e.code().value() != ETIMEDOUT)
                throw;
        }
    }
    return confirm(pkg, target, gen + 1, allow);
}
} // namespace microduck::bridge::wire
