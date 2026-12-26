#include "device.hpp"
#include <algorithm>
#include <cerrno>
#include <fcntl.h>
#include <poll.h>
#include <asm/termbits.h>
#include <linux/serial.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/random.h>
#include <thread>
#include <system_error>
#include <unistd.h>

namespace microduck::bridge::wire {
namespace {
[[noreturn]] void fault(int error, const char* what) {
    throw std::system_error(error, std::generic_category(), what);
}
} // namespace
Device::Device(std::string path) : path_(std::move(path)) {
    if (getrandom(&serial_, sizeof(serial_), GRND_NONBLOCK) != ssize_t(sizeof(serial_)))
        serial_ = uint32_t(ns());
}
Device::~Device() {
    close_port();
}
void Device::close_port() {
    if (fd_ >= 0) {
        ioctl(fd_, TIOCNXCL);
        close(fd_);
        fd_ = -1;
    }
    lease_ = 0;
    have_seq_ = false;
    latest_group_ = {};
    origin_ = 0;
}
void Device::connect() {
    if (fd_ >= 0)
        return;
    fd_ = open(path_.c_str(), O_RDWR | O_NONBLOCK | O_NOCTTY | O_CLOEXEC);
    if (fd_ < 0)
        fault(errno, "open UART");
    if (flock(fd_, LOCK_EX | LOCK_NB) || ioctl(fd_, TIOCEXCL) < 0) {
        const int e = errno;
        close(fd_);
        fd_ = -1;
        fault(e, "UART busy");
    }
    try {
        set_rate(baud_);
    } catch (...) {
        close_port();
        throw;
    }
}
void Device::flush() {
    ioctl(fd_, TCFLSH, TCIFLUSH);
    have_seq_ = false;
    begin_ = end_ = 0;
    decoder_.clear();
}
void Device::set_rate(uint32_t bps) {
    termios2 t{};
    if (ioctl(fd_, TCGETS2, &t) < 0)
        fault(errno, "read termios");
    t.c_iflag = 0;
    t.c_oflag = 0;
    t.c_lflag = 0;
    t.c_cflag = CS8 | CREAD | CLOCAL | BOTHER;
    t.c_cc[VMIN] = 0;
    t.c_cc[VTIME] = 0;
#ifdef MICRODUCK_ZERO3W
    // RK3566 UART5 sometimes selects 62.526 instead of 64 MHz on a direct 3M -> 4M change.
    if (bps == 4000000) {
        t.c_ispeed = t.c_ospeed = 921600;
        if (ioctl(fd_, TCSETS2, &t) < 0)
            fault(errno, "prepare fractional UART clock");
    }
#endif
    t.c_ispeed = t.c_ospeed = bps;
    if (ioctl(fd_, TCSETS2, &t) < 0)
        fault(errno, "set baud");
    baud_ = bps;
    flush();
}
uint32_t Device::next() {
    if (!++serial_)
        ++serial_;
    return serial_;
}
bool Device::pop(Frame& f) {
    for (;;) {
        while (begin_ < end_)
            if (decoder_.push(input_[begin_++], f))
                return true;
        const auto n = read(fd_, input_.data(), input_.size());
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK)
            fault(errno, "UART RX");
        if (n <= 0)
            return false;
        begin_ = 0;
        end_ = std::size_t(n);
    }
}
void Device::receive(const Frame& f) {
    if (f.type() == 1 && f.size() == 46 && f.data()[5] == 10) {
        const auto v = sample(f.data(), 46, f.seq());
        const uint32_t missing = f.seq() - stream_seq_ - 1u;
        if (have_seq_ && missing < 0x80000000u)
            counts_.gaps += missing;
        stream_seq_ = f.seq();
        have_seq_ = true;
        ++counts_.frames;
        if (on_sample)
            on_sample(f, v);
    } else if (f.type() == 0x34) {
        latest_group_ = group(f.data(), f.size());
        if (on_group)
            on_group(latest_group_);
    }
}
void Device::drain() {
    Frame f;
    for (unsigned n = 0; n < 64 && pop(f); ++n)
        receive(f);
}
Frame Device::transfer(uint8_t kind, const uint8_t* body, std::size_t len, uint32_t id,
                       std::chrono::microseconds timeout, uint8_t reply) {
    Frame f;
    require(len <= 208, "payload too large");
    std::memcpy(f.data(), body, len);
    f.seal(kind, id, len);
    const auto deadline = Clock::now() + timeout;
    for (std::size_t i = 0; i < len + 10;) {
        auto n = write(fd_, f.raw.data() + i, len + 10 - i);
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK)
            fault(errno, "UART TX");
        if (n > 0)
            i += std::size_t(n);
        else if (!wait_fd(fd_, POLLOUT, deadline))
            fault(ETIMEDOUT, "UART TX");
    }
    for (;;) {
        if (Clock::now() >= deadline)
            break;
        if (!pop(f)) {
            if (!wait_fd(fd_, POLLIN, deadline))
                break;
            continue;
        }
        if (f.type() == (reply ? reply : kind + 1) && f.seq() == id)
            return f;
        receive(f);
    }
    fault(ETIMEDOUT, "UART response");
}
Identity Device::hello(std::chrono::milliseconds timeout) {
    uint8_t p[4];
    put32(p, board);
    token_ = next();
    auto f = transfer(2, p, sizeof(p), token_, timeout);
    return identity(f, baud_);
}
Identity Device::version() {
    auto v = hello();
    if (v.firmware >= 0x501) {
        uint8_t op = 10;
        auto f = transfer(0x10, &op, 1, next());
        auto* p = f.data() + 2;
        require(f.size() == 26 && u16(f.data()) == 10 && u32(p) == board && u32(p + 4) == v.slot &&
                    u32(p + 16) == v.generation && ((u32(p + 20) == confirmed) == v.confirmed),
                "inconsistent boot header");
        v.size = u32(p + 8);
        v.crc32 = u32(p + 12);
        require(v.size >= 512 && !(v.size & 3) && v.size <= 57344, "invalid running image size");
    }
    return v;
}
Identity Device::discover(uint32_t preferred) {
    connect();
    if (!preferred)
        preferred = baud_;
    for (int pass = 0; pass < 2; ++pass) {
        for (unsigned n = 0; n <= std::size(rates); ++n) {
            const uint32_t v = n ? rates[n - 1] : preferred;
            if (n && v == preferred)
                continue;
            try {
                set_rate(v);
                std::this_thread::sleep_for(12ms);
                return hello(115ms);
            } catch (const std::exception&) {
            }
        }
    }
    fault(ENODEV, "no stable MDB1 on UART");
}
Identity Device::baud(uint32_t target) {
    require(std::find(std::begin(rates), std::end(rates), target) != std::end(rates), "unsupported baud");
    const auto prev = hello();
    require(!prev.powered() && !lease_, "stop servos before changing baud");
    if (prev.baud == target)
        return prev;
    uint8_t p[12];
    put32(p, board);
    put32(p + 4, target);
    put32(p + 8, token_);
    const auto tx = next();
    auto accepted = [&](const Frame& f) {
        return f.size() == 12 && u32(f.data()) == board && u32(f.data() + 4) == target && !u32(f.data() + 8);
    };
    try {
        require(accepted(transfer(4, p, 12, tx)), "baud prepare refused");
        std::this_thread::sleep_for(65ms);
        set_rate(target);
        for (int i = 0; i < 3; i++) {
            try {
                if (accepted(transfer(6, p, 8, tx)))
                    break;
            } catch (const std::system_error&) {
            }
        }
    } catch (const std::exception&) {
    }
    const auto current = discover(target);
    require(current.baud == target, "baud was not committed");
    return current;
}
Counters Device::counters() const {
    auto result = counts_;
    result.crc_errors = decoder_.bad;
    serial_icounter_struct c{};
    if (ioctl(fd_, TIOCGICOUNT, &c) == 0) {
        result.host_overruns = c.overrun;
        result.host_frame_errors = c.frame;
        result.buffer_overruns = c.buf_overrun;
    }
    return result;
}
Status Device::control(uint8_t op, uint8_t arg) {
    hello();
    uint8_t p[12]{};
    put32(p, board);
    p[4] = op;
    p[5] = arg;
    put32(p + 8, token_);
    const auto id = next();
    auto f = transfer(0x38, p, 12, id, op == 8 ? 350ms : 100ms);
    Status v;
    static_assert(sizeof(v) == 34 * sizeof(uint32_t) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__);
    require(f.size() == sizeof(v), "unexpected status length");
    std::memcpy(&v, f.data(), sizeof(v));
    require(v.board == board && v.op == op, "bad control response");
    if (v.result)
        throw std::runtime_error("control rejected, result " + std::to_string(v.result));
    if (op == 10) {
        lease_ = id;
        cmd_ = 0;
        origin_ = 0;
        latest_group_ = {};
    }
    if (op == 2 || op == 3 || op == 6)
        lease_ = 0;
    return v;
}
Report Device::status() {
    Report r;
    r.status = control(0);
    uint8_t p[4];
    put32(p, board);
    auto f = transfer(0x3c, p, 4, next());
    static_assert(sizeof(r.diagnostics) == 168);
    require(f.size() == sizeof(r.diagnostics) && u32(f.data()) == 1, "bad bus statistics");
    std::memcpy(&r.diagnostics, f.data(), sizeof(r.diagnostics));
    r.counters = counters();
    return r;
}
Imu Device::latest() {
    uint8_t p[4];
    put32(p, board);
    auto f = transfer(0x3a, p, 4, next(), baud_ >= 1000000 ? 12ms : 50ms);
    require(f.size() == 54, "invalid sample length");
    return sample(f.data(), 54);
}
Frame Device::information(uint8_t op) {
    auto f = transfer(0x10, &op, 1, next());
    require((op == 1 || op == 8) && f.size() == (op == 1 ? 134 : 58) && u16(f.data()) == op &&
                u32(f.data() + 2) == 1,
            "invalid sensor diagnostics");
    return f;
}
Calibration Device::calibration() {
    uint8_t p = 9;
    auto f = transfer(0x10, &p, 1, next());
    Calibration v;
    static_assert(sizeof(v) == 64);
    require(f.size() == 66 && u16(f.data()) == 9, "calibration failed");
    std::memcpy(&v, f.data() + 2, sizeof(v));
    return v;
}
Group Device::motors() {
    Group g;
    for (unsigned page = 0; page < 4; ++page) {
        const auto info = hello();
        uint8_t p[8];
        put32(p, 257 | (page << 16));
        put32(p + 4, info.time_us + 90000);
        auto f = transfer(0x30, p, 8, info.time_us + 1, 80000us, 0x33);
        const auto* d = f.data();
        require(f.size() >= 4 && d[0] == 1 && (d[3] & 127) <= 4 && f.size() == 4 + 36 * (d[3] & 127),
                "bad motor page");
        g.powered = d[1];
        g.time_us = info.time_us;
        for (std::size_t i = 0; i < (d[3] & 127u); i++) {
            auto j = raw_joint(d + 4 + 36 * i);
            require(g.count < max_axes && !g.find(j.axis), "inconsistent motor page");
            g.joints[g.count++] = j;
        }
        if (!(d[3] & 128))
            return g;
    }
    throw std::runtime_error("too many axes");
}
void Device::begin(unsigned seconds) {
    require(!lease_ && seconds <= 180 && baud_ >= 1000000, "need idle connection >=1 Mbaud");
    auto info = hello();
    require(info.confirmed && !info.powered(), "need idle confirmed application");
    try {
        control(10, seconds ? seconds : 255);
    } catch (...) {
        try {
            stop();
        } catch (...) {
        }
        throw;
    }
}
void Device::stop() {
    lease_ = 0;
    origin_ = 0;
    latest_group_ = {};
    control(6, 0);
    require(!hello().powered(), "power still enabled");
}
Group Device::drive(const Target* targets, std::size_t n, bool combined) {
    require(lease_ && n <= max_axes && (!n || targets), "no drive session or invalid group");
    uint8_t p[13 + max_axes * 13]{};
    uint16_t seen[3]{};
    put32(p, board);
    put32(p + 4, lease_);
    put32(p + 8, origin_ ? origin_ : latest_group_.time_us);
    p[12] = n;
    for (std::size_t i = 0; i < n; i++) {
        encode_target(p + 13 + i * 13, targets[i]);
        auto axis = targets[i].axis;
        unsigned bit = 1u << axis.id;
        require(!(seen[axis.bus - 1] & bit), "duplicate target");
        seen[axis.bus - 1] |= bit;
    }
    if (!++cmd_)
        ++cmd_;
    const auto start = Clock::now();
    const uint8_t kind = combined ? 0x42 : 0x40;
    Frame f;
    bool retried = false;
    try {
        auto timeout = std::chrono::microseconds(3500 + (83 + 24 * n) * 10000000ull / baud_);
        f = transfer(kind, p, 13 + 13 * n, cmd_, timeout);
    } catch (const std::system_error& e) {
        if (e.code().value() != ETIMEDOUT)
            throw;
        auto left = std::chrono::duration_cast<std::chrono::microseconds>(start + 22ms - Clock::now());
        if (left < 1ms)
            throw;
        decoder_.clear();
        f = transfer(0x44, p, 8, cmd_, left, kind + 1);
        retried = true;
        ++counts_.recovered;
    }
    const auto elapsed = Clock::now() - start;
    require(elapsed < 24ms, "late motor response");
    auto g = receipt(f, combined);
    origin_ = g.time_us;
    for (std::size_t i = 0; i < n; ++i) {
        auto j = g.find(targets[i].axis);
        require(j && j->healthy(), "missing addressed feedback");
    }
    g.retried = retried;
    g.roundtrip_us = std::chrono::duration_cast<std::chrono::microseconds>(elapsed).count();
    return g;
}
} // namespace microduck::bridge::wire
