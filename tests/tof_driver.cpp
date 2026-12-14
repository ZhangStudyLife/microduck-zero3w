#include "tof_service_logic.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <linux/spi/spidev.h>
#include <sys/ioctl.h>
#include <vector>

using namespace microduck::tof;

namespace {
std::vector<std::pair<uint16_t, size_t>> transfers;
bool writing = true, fail_ioctl = false;
} // namespace

// GNU ld redirects only the driver's ioctl calls in this test.
extern "C" int wrap_ioctl(int, unsigned long request, ...) asm("__wrap_ioctl");
extern "C" int wrap_ioctl(int, unsigned long request, ...) {
    va_list args;
    va_start(args, request);
    const void* argument = va_arg(args, void*);
    va_end(args);
    if (fail_ioctl) return -1;
    if (request == SPI_IOC_WR_MODE) assert(*static_cast<const uint8_t*>(argument) == SPI_MODE_3);
    else if (request == SPI_IOC_WR_BITS_PER_WORD) assert(*static_cast<const uint8_t*>(argument) == 8);
    else if (request == SPI_IOC_WR_LSB_FIRST) assert(*static_cast<const uint8_t*>(argument) == 0);
    else if (request == SPI_IOC_WR_MAX_SPEED_HZ) assert(*static_cast<const uint32_t*>(argument) == 3000000);
    else {
        assert(request == SPI_IOC_MESSAGE(1));
        const auto* io = static_cast<const spi_ioc_transfer*>(argument);
        assert(io->len > 2 && io->len <= 4094 && io->cs_change == 0 && io->speed_hz == 3000000 && io->bits_per_word == 8);
        assert(io->tx_buf != 0 && io->rx_buf != 0);
        const auto* header = reinterpret_cast<const uint8_t*>(io->tx_buf);
        const uint16_t reg = (header[0] << 8) | header[1];
        assert((reg >> 15) == writing);
        const size_t payload = io->len - 2;
        assert(payload <= 4092);
        transfers.emplace_back(reg & 0x7fff, payload);
        if (!writing) {
            for (size_t i = 0; i < payload; ++i) assert(header[2 + i] == 0);
            std::memset(reinterpret_cast<void*>(io->rx_buf + 2), 0xa5, payload);
        }
        return io->len;
    }
    return 0;
}

namespace {
void spidev() {
    LinuxSpidevTransport bus;
    std::array<uint8_t, 32768> data{};
    assert(!bus.is_open() && !bus.write_regs(0, data.data(), 1));
    assert(!bus.open("/missing-spidev", 3000000));
    fail_ioctl = true;
    assert(!bus.open("/dev/null", 3000000));
    fail_ioctl = false;
    assert(bus.open("/dev/null", 3000000) && bus.is_open());
    assert(bus.write_regs(0, data.data(), data.size()));
    size_t total = 0;
    for (auto [address, size] : transfers) {
        assert(address == total);
        total += size;
    }
    assert(total == data.size() && transfers.size() > 8);
    transfers.clear();
    writing = false;
    assert(bus.read_regs(0x1234, data.data(), 4100));
    assert(transfers.size() == 2 && transfers[0].first == 0x1234 &&
           transfers[1].first == 0x1234 + transfers[0].second);
    assert(data[4099] == 0xa5 && data[4100] == 0);
    assert(!bus.read_regs(0x7fff, data.data(), 2));
    fail_ioctl = true;
    assert(!bus.read_regs(0x1234, data.data(), 1));
    bus.close();
    assert(!bus.is_open());
}

void scheduler() {
    TofPollScheduler schedule;
    const Time base = Time{} + 1s;
    TofConfig config;
    schedule.reset(config, base);
    assert(schedule.fps() == 0 && schedule.next() == base + 58666666ns);
    schedule.not_ready(schedule.next());
    assert(schedule.next() == base + 60666666ns);
    schedule.not_ready(schedule.next());
    assert(schedule.next() == base + 64666666ns);
    assert(!schedule.expired(base + 399ms) && schedule.expired(base + 400ms));
    Time now = base;
    for (int i = 0; i < 100; ++i) {
        now += 68ms;
        schedule.observed(now);
    }
    assert(std::abs(schedule.fps() - 1000.0 / 68) < 0.001);
    assert(schedule.next() > now + 63ms && schedule.next() <= now + 64ms);
    schedule.observed(now + 136ms, 2);
    assert(std::abs(schedule.fps() - 1000.0 / 68) < 0.001);
    config.freq_hz = 1;
    schedule.reset(config, now);
    assert(!schedule.expired(now + 2999ms) && schedule.expired(now + 3s));
    config.freq_hz = 15;
    config.integration_ms = 1000;
    config.ranging_mode = RangingMode::Autonomous;
    schedule.reset(config, now);
    assert(!schedule.expired(now + 4s) && schedule.expired(now + 12s + 3ms));
}

void settings() {
    TofConfig config;
    const auto original = TofSettings::serialize(config);
    assert(TofSettings::valid(config));
    for (auto bad : {"", " \n", "freq_hz", "freq_hz=16", "freq_hz=0", "resolution=4",
                     "rotate_deg=1", "integration_ms=1", "integration_ms=1001", "idle_sleep_ms=600001",
                     "spi_hz=499999", "spi_hz=3000001", "sharpener_pct=-1", "sharpener_pct=100",
                     "hflip=2", "vflip=TRUE", "target_order=third", "ranging_mode=low",
                     "freq_hz=999999999999999", "freq_hz=15junk", "device=/tmp/test", "unknown=1"}) {
        assert(!TofSettings::apply(config, bad));
        assert(TofSettings::serialize(config) == original);
    }
    assert(TofSettings::apply(config, "freq_hz=60 resolution=16 spi_hz=500000 integration_ms=2 "
                             "sharpener_pct=0 hflip=true vflip=false rotate_deg=90 target_order=strongest "
                             "ranging_mode=autonomous idle_sleep_ms=600000"));
    assert(!TofSettings::apply(config, "resolution=64"));
    assert(config.freq_hz == 60 && config.resolution == 16 && config.hflip && !config.vflip);
    assert(TofSettings::apply(config, "resolution=64 freq_hz=1 spi_hz=3000000 integration_ms=1000 "
                             "sharpener_pct=99 idle_sleep_ms=0 vflip=1 hflip=0 rotate_deg=180"));
    assert(!TofSettings::apply(config, "device=relative", true));
    assert(TofSettings::apply(config, "device=/tmp/spi\"mock", true));
    TofConfig restored;
    assert(TofSettings::apply(restored, TofSettings::serialize(config), true));
    assert(TofSettings::serialize(restored) == TofSettings::serialize(config));
}

TofFrame matrix(int zones) {
    TofFrame frame{};
    frame.resolution = zones;
    frame.seq = 0x12345678;
    frame.timestamp_ns = 0x123456789a;
    frame.spi_read_us = 2180;
    for (int i = 0; i < zones; ++i) {
        frame.distance_mm[i] = 100 + i;
        frame.target_status[i] = 9;
        frame.signal_kcps[i] = 2000 + i;
        frame.sigma_mm[i] = 2 + i;
    }
    frame.target_status[1] = 255;
    return frame;
}

void geometry_and_wire() {
    for (const int zones : {16, 64}) {
        const int grid = zones == 64 ? 8 : 4;
        const std::array<int, 4> corners{0, grid - 1, zones - 1, zones - grid};
        for (unsigned rotation = 0; rotation < corners.size(); ++rotation) {
            TofConfig config;
            config.rotate_deg = rotation * 90;
            for (unsigned flip = 0; flip < 4; ++flip) {
                config.hflip = flip & 1;
                config.vflip = flip & 2;
                const unsigned start = std::array<unsigned, 4>{0, 1, 3, 2}[flip];
                const auto index = corners[(start + rotation) % 4];
                auto frame = matrix(zones);
                orient_and_summarize(frame, config);
                assert(frame.distance_mm[index] == 100 && frame.signal_kcps[index] == 2000);
                assert(frame.sigma_mm[index] == 2 && frame.target_status[index] == 9);
                assert(frame.valid_count == zones - 1 && frame.min_mm == 100 && frame.center_mm == 100 + (zones - 1) / 2);
                const auto wire = TofBinaryPacket::encode(frame);
                assert(std::memcmp(wire.bytes.data(), "MTOF\x01\x00", 6) == 0);
                TofFrame got{};
                assert(TofBinaryPacket::decode(wire.bytes.data(), wire.size, got));
                assert(got.seq == frame.seq && got.timestamp_ns == frame.timestamp_ns &&
                       got.spi_read_us == frame.spi_read_us && got.distance_mm[index] == 100);
                assert(!TofBinaryPacket::decode(wire.bytes.data(), wire.size - 1, got));
                auto bad = wire;
                for (auto i : {0u, 4u, 9u, 29u, 608u}) {
                    bad.bytes[i] ^= 0x80;
                    assert(!TofBinaryPacket::decode(bad.bytes.data(), bad.size, got));
                    bad.bytes[i] ^= 0x80;
                }
            }
        }
    }
    auto frame = matrix(64);
    std::fill_n(frame.target_status, 64, 255);
    orient_and_summarize(frame, TofConfig{});
    assert(frame.min_mm == -1 && frame.center_mm == -1 && frame.valid_count == 0);
    for (int bad : {0, 1, 2}) {
        frame = matrix(16);
        if (bad == 0) frame.resolution = 63;
        if (bad == 1) frame.stream_count = 255;
        if (bad == 2) frame.valid_count = 17;
        const auto wire = TofBinaryPacket::encode(frame);
        assert(!TofBinaryPacket::decode(wire.bytes.data(), wire.size, frame));
    }
}

void probe() {
    MockSpiTransport bus;
    TofSensor sensor(bus);
    TofFrame frame{};
    bool ready = true;
    assert(!sensor.probe_alive() && !sensor.data_ready(ready) && !ready && !sensor.read_frame(frame));
    assert(!sensor.start_ranging() && sensor.stop_ranging() && !sensor.set_power_mode(true));
    assert(!sensor.apply_config(TofConfig{}));
    assert(bus.open("", 3000000) && bus.is_open() && !sensor.probe_alive());
    bus.registers.fill(0xff);
    assert(!sensor.probe_alive());
    bus.registers[0] = 0xf0;
    assert(!sensor.probe_alive());
    bus.registers[1] = 0x0c;
    assert(sensor.probe_alive() && !sensor.soft_stop_and_init());
    bus.registers[0] = 0x11;
    bus.registers[1] = 0x42;
    assert(!sensor.probe_alive() && !sensor.soft_stop_and_init());
    bus.close();
    assert(!bus.is_open());

    // First Mode 3 transfer can return 0x00, 0x00 before CPOL=1 settles; retry recovers on open handle.
    struct GlitchOnceTransport final : SpiTransport {
        bool open(const std::string&, int) override { open_ = true; return true; }
        void close() override { open_ = false; }
        bool is_open() const override { return open_; }
        bool read_regs(uint16_t reg, uint8_t* data, size_t size) override {
            if (!open_ || reg != 0 || size != 2) return false;
            if (reads_++ == 0) {
                data[0] = 0x00;
                data[1] = 0x00;
            } else {
                data[0] = 0xf0;
                data[1] = 0x0c;
            }
            return true;
        }
        bool write_regs(uint16_t, const uint8_t*, size_t) override { return open_; }
        void sleep_ms(unsigned) override {}
        bool open_ = false;
        int reads_ = 0;
    } glitch_bus;
    TofSensor glitch_sensor(glitch_bus);
    assert(glitch_bus.open("", 3000000) && glitch_sensor.probe_alive() && glitch_bus.reads_ == 2);
}

void service_logic() {
    assert(parse_command("status", false) == Command::Status);
    assert(parse_command("set", false) == Command::Set);
    assert(parse_command("save", false) == Command::Save);
    assert(parse_command("scan", false) == Command::Scan);
    assert(parse_command("sleep", false) == Command::Sleep);
    assert(parse_command("wake", false) == Command::Wake);
    assert(parse_command("reset", false) == Command::Reset);
    assert(parse_command("mock-plug", true) == Command::MockPlug);
    assert(parse_command("mock-unplug", true) == Command::MockUnplug);
    assert(parse_command("mock-plug", false) == Command::Invalid);
    assert(probe_state(TofState::Sleeping, true) == TofState::Debouncing);
    assert(probe_state(TofState::Error, true) == TofState::Debouncing);
    assert(probe_state(TofState::Debouncing, true) == TofState::Initializing);
    assert(probe_state(TofState::Ranging, true) == TofState::Initializing);
    assert(probe_state(TofState::PowerSaved, true) == TofState::PowerSaved);
    assert(probe_state(TofState::Ranging, false) == TofState::Sleeping);
    assert(probe_delay(TofState::Debouncing, 0) == 80ms && probe_delay(TofState::PowerSaved, 0) == 2s);
    assert(probe_delay(TofState::Sleeping, 4) == 500ms && probe_delay(TofState::Sleeping, 5) == 1s);

    // Fallback probe logic: fast path, 1 MHz recovery unlocking 3 MHz, fallback-only, and offline.
    {
        int speed = 0;
        std::vector<int> opens;
        auto open_at = [&](int hz) {
            speed = hz;
            opens.push_back(hz);
            return true;
        };
        assert(probe_with_fallback(3000000, open_at, [&] { return speed == 3000000; }) == ProbeOutcome::Ok);
        assert(opens.size() == 1 && opens[0] == 3000000);
        assert(probe_ok(ProbeOutcome::Ok) && probe_ok(ProbeOutcome::Recovered));
        assert(!probe_ok(ProbeOutcome::Offline) && !probe_ok(ProbeOutcome::FallbackOnly));

        opens.clear();
        bool unlocked = false;
        const auto recovered = probe_with_fallback(3000000, open_at, [&] {
            if (speed == spi_probe_fallback_hz) {
                unlocked = true;
                return true;
            }
            return unlocked;
        });
        assert(recovered == ProbeOutcome::Recovered);
        assert((opens == std::vector<int>{3000000, spi_probe_fallback_hz, 3000000}));

        opens.clear();
        const auto fallback_only = probe_with_fallback(3000000, open_at, [&] {
            return speed == spi_probe_fallback_hz;
        });
        assert(fallback_only == ProbeOutcome::FallbackOnly);
        assert((opens == std::vector<int>{3000000, spi_probe_fallback_hz, 3000000}));

        opens.clear();
        assert(probe_with_fallback(3000000, open_at, [] { return false; }) == ProbeOutcome::Offline);
        assert((opens == std::vector<int>{3000000, spi_probe_fallback_hz}));

        opens.clear();
        assert(probe_with_fallback(spi_probe_fallback_hz, open_at, [] { return false; }) == ProbeOutcome::Offline);
        assert((opens == std::vector<int>{spi_probe_fallback_hz}));
    }
    assert(stream_advance(255, 0) == 1 && stream_advance(211, 215) == 1 && stream_advance(251, 127) == 1);
    assert(stream_advance(10, 10) == 0 && stream_advance(10, 255) == 0);
    TofConfig config;
    const Time base = Time{} + 1s;
    assert(!idle_due(config, base + 1h, base));
    config.idle_sleep_ms = 1000;
    assert(!idle_due(config, base, Time{}) && !idle_due(config, base + 999ms, base));
    assert(idle_due(config, base + 1s, base));
    StatusJson json;
    Status status;
    const auto offline = json.encode(status, config, -1, true);
    assert(offline.find(R"("state":"sleeping")") != offline.npos && offline.find("distance_mm") == offline.npos);
    config.device = "/" + std::string(254, '"');
    status.state = TofState::Ranging;
    status.valid = true;
    status.frame = matrix(64);
    status.fps = 14.9;
    std::fill_n(status.frame.signal_kcps, 64, UINT32_MAX);
    std::fill_n(status.frame.distance_mm, 64, INT16_MAX);
    std::fill_n(status.frame.sigma_mm, 64, UINT16_MAX);
    std::fill_n(status.frame.target_status, 64, UINT8_MAX);
    const auto live = json.encode(status, config, 4);
    assert(live.size() < 3200 && live.find("4294967295") != live.npos && live.find(R"("actual_fps":14.9)") != live.npos);
    assert(live.find("\\\"") != live.npos && live.find(R"("online":true)") != live.npos);
}
} // namespace

int main() try {
    spidev();
    scheduler();
    settings();
    geometry_and_wire();
    probe();
    service_logic();
} catch (...) {
    std::fputs("ToF driver test threw an exception\n", stderr);
    return 1;
}
