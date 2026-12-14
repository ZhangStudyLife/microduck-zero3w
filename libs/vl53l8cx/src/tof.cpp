#include <microduck/tof.hpp>

extern "C" {
#include "vl53l8cx_api.h"
}

#include <algorithm>
#include <array>
#include <cstring>
#include <type_traits>
#include <zlib.h>

namespace {
using namespace microduck::tof;
using namespace std::chrono_literals;

struct PlatformIo {
    SpiTransport& spi;
    bool failed = false;
};

PlatformIo& io(VL53L8CX_Platform* platform) {
    return *static_cast<PlatformIo*>(platform->context);
}

bool ready_header(const uint8_t* data) {
    return data[0] != 255 && data[1] == 5 && (data[2] & 5) == 5 && (data[3] & 0x10) != 0;
}

template <typename T>
void put(uint8_t*& out, T value) {
    auto bits = static_cast<std::make_unsigned_t<T>>(value);
    for (size_t i = 0; i < sizeof(T); ++i) {
        *out++ = static_cast<uint8_t>(bits);
        bits = bits >> 8;
    }
}

template <typename T>
void get(const uint8_t*& in, T& value) {
    std::make_unsigned_t<T> bits = 0;
    for (size_t i = 0; i < sizeof(T); ++i) {
        bits |= static_cast<decltype(bits)>(static_cast<uint64_t>(*in++) << (8 * i));
    }
    static_assert(sizeof(value) == sizeof(bits));
    std::memcpy(&value, &bits, sizeof(value));
}

uint32_t checksum(const uint8_t* data) {
    return crc32(0, data, TofBinaryPacket::size - sizeof(uint32_t));
}

bool valid_range(int16_t distance, uint8_t status) {
    return distance >= 0 && (status == 5 || status == 9);
}
} // namespace

uint8_t VL53L8CX_RdMulti(VL53L8CX_Platform* platform, uint16_t reg, uint8_t* data, uint32_t size) {
    auto& bus = io(platform);
    if (!bus.failed && bus.spi.read_regs(reg, data, size)) return VL53L8CX_STATUS_OK;
    std::fill_n(data, size, 0);
    bus.failed = true;
    return VL53L8CX_STATUS_ERROR;
}

uint8_t VL53L8CX_RdByte(VL53L8CX_Platform* platform, uint16_t reg, uint8_t* data) {
    return VL53L8CX_RdMulti(platform, reg, data, 1);
}

uint8_t VL53L8CX_WrMulti(VL53L8CX_Platform* platform, uint16_t reg, uint8_t* data, uint32_t size) {
    auto& bus = io(platform);
    if (!bus.failed && bus.spi.write_regs(reg, data, size)) return VL53L8CX_STATUS_OK;
    bus.failed = true;
    return VL53L8CX_STATUS_ERROR;
}

uint8_t VL53L8CX_WrByte(VL53L8CX_Platform* platform, uint16_t reg, uint8_t data) {
    return VL53L8CX_WrMulti(platform, reg, &data, 1);
}

uint8_t VL53L8CX_WaitMs(VL53L8CX_Platform* platform, uint32_t ms) {
    auto& bus = io(platform);
    if (bus.failed) return VL53L8CX_STATUS_ERROR;
    bus.spi.sleep_ms(ms);
    return VL53L8CX_STATUS_OK;
}

void VL53L8CX_SwapBuffer(uint8_t* buffer, uint16_t size) {
    for (size_t i = 0; i + 4 <= size; i += 4) std::reverse(buffer + i, buffer + i + 4);
}

namespace microduck::tof {

TofBinaryPacket TofBinaryPacket::encode(const TofFrame& frame) {
    TofBinaryPacket packet{};
    auto* out = packet.bytes.data();
    put(out, magic);
    put(out, version);
    put(out, frame.resolution);
    put(out, frame.stream_count);
    put(out, frame.timestamp_ns);
    put(out, frame.seq);
    put(out, frame.spi_read_us);
    put(out, frame.min_mm);
    put(out, frame.center_mm);
    put(out, frame.valid_count);
    for (auto value : frame.distance_mm) put(out, value);
    for (auto value : frame.target_status) put(out, value);
    for (auto value : frame.sigma_mm) put(out, value);
    for (auto value : frame.signal_kcps) put(out, value);
    put(out, checksum(packet.bytes.data()));
    return packet;
}

bool TofBinaryPacket::decode(const uint8_t* data, size_t length, TofFrame& frame) {
    if (length != size) return false;
    auto* end = data + size - sizeof(uint32_t);
    uint32_t crc = 0;
    get(end, crc);
    if (crc != checksum(data)) return false;

    auto* in = data;
    uint32_t marker = 0;
    uint16_t revision = 0;
    get(in, marker);
    get(in, revision);
    if (marker != magic || revision != version) return false;

    TofFrame received{};
    get(in, received.resolution);
    get(in, received.stream_count);
    if ((received.resolution != 16 && received.resolution != 64) || received.stream_count == 255) return false;
    get(in, received.timestamp_ns);
    get(in, received.seq);
    get(in, received.spi_read_us);
    get(in, received.min_mm);
    get(in, received.center_mm);
    get(in, received.valid_count);
    if (received.valid_count > received.resolution) return false;
    for (auto& value : received.distance_mm) get(in, value);
    for (auto& value : received.target_status) get(in, value);
    for (auto& value : received.sigma_mm) get(in, value);
    for (auto& value : received.signal_kcps) get(in, value);
    frame = received;
    return true;
}

void TofPollScheduler::reset(const TofConfig& config, Time now) {
    nominal_ = Clock::duration(1s) / std::max(config.freq_hz, 1);
    if (config.ranging_mode == RangingMode::Autonomous) {
        const int integration_slots = config.resolution == 64 ? 4 : 1;
        const auto integration_budget = std::chrono::milliseconds(integration_slots * config.integration_ms + 1);
        nominal_ = std::max(nominal_, Clock::duration(integration_budget));
    }
    period_ = nominal_;
    last_ = now;
    next_ = now + nominal_ * 88 / 100;
    has_frame_ = false;
    misses_ = 0;
}

void TofPollScheduler::observed(Time now, unsigned frames) {
    if (has_frame_) {
        const auto interval = (now - last_) / std::max(frames, 1u);
        const auto measured = std::clamp(interval, nominal_ * 85 / 100, nominal_ * 115 / 100);
        period_ += (measured - period_) / 8;
    }
    last_ = now;
    misses_ = 0;
    const auto lead = has_frame_ ? std::min(period_ * 12 / 100, Clock::duration(4ms)) : period_ * 12 / 100;
    next_ = now + period_ - lead;
    has_frame_ = true;
}

void TofPollScheduler::not_ready(Time now) {
    const auto retry = misses_ == 0 ? 2ms : 4ms;
    misses_ = 1;
    next_ = std::min(now + retry, last_ + std::max(period_ * 3, Clock::duration(400ms)));
}

bool TofPollScheduler::expired(Time now) const {
    return now - last_ >= std::max(period_ * 3, Clock::duration(400ms));
}

double TofPollScheduler::fps() const {
    return has_frame_ ? 1.0 / std::chrono::duration<double>(period_).count() : 0;
}

void orient_and_summarize(TofFrame& frame, const TofConfig& config) {
    if (frame.resolution != 64 && frame.resolution != 16) return;
    const auto grid = frame.resolution == 64 ? 8 : 4;
    const auto input = frame;
    frame.min_mm = -1;
    frame.center_mm = -1;
    frame.valid_count = 0;
    int center_sum = 0, center_count = 0;
    for (int index = 0; index < frame.resolution; ++index) {
        int row = index / grid, col = index % grid;
        if (config.hflip) col = grid - 1 - col;
        if (config.vflip) row = grid - 1 - row;
        for (int turn = 0; turn < config.rotate_deg / 90; ++turn) {
            const int old_row = row;
            row = col;
            col = grid - 1 - old_row;
        }
        const int dest = row * grid + col;
        const int16_t mm = input.distance_mm[index];
        const auto status = input.target_status[index];
        frame.target_status[dest] = status;
        frame.sigma_mm[dest] = input.sigma_mm[index];
        frame.signal_kcps[dest] = input.signal_kcps[index];
        const bool valid = valid_range(mm, status);
        frame.distance_mm[dest] = valid ? mm : -1;
        if (!valid) continue;
        if (frame.min_mm < 0 || mm < frame.min_mm) frame.min_mm = mm;
        ++frame.valid_count;
        if (row >= grid / 2 - 1 && row <= grid / 2 && col >= grid / 2 - 1 && col <= grid / 2) {
            center_sum += mm;
            ++center_count;
        }
    }
    if (center_count) frame.center_mm = static_cast<int16_t>(center_sum / center_count);
}

struct TofSensor::Impl {
    PlatformIo bus;
    VL53L8CX_Configuration uld{};
    TofConfig config;
    bool initialized = false;
    bool configured = false;
    bool running = false;

    explicit Impl(SpiTransport& transport) : bus{transport} { uld.platform.context = &bus; }
};

TofSensor::TofSensor(SpiTransport& transport) : impl_(std::make_unique<Impl>(transport)) {}
TofSensor::~TofSensor() = default;

bool TofSensor::probe_alive() {
    auto& spi = impl_->bus.spi;
    constexpr uint8_t page0 = 0, page2 = 2;
    std::array<uint8_t, 2> ids{};
    bool alive = false;
    // Retry once on the open handle so a single post-boot or post-idle bus
    // glitch does not falsely mark a connected sensor offline.
    for (int attempt = 0; attempt < 2 && !alive; ++attempt) {
        if (!spi.write_regs(0x7fff, &page0, 1) || !spi.read_regs(0, ids.data(), ids.size())) {
            alive = false;
            break;
        }
        alive = ids[0] == 0xf0 && ids[1] == 0x0c;
    }
    const bool restored = spi.write_regs(0x7fff, &page2, 1);
    return alive && restored;
}

bool TofSensor::soft_stop_and_init() {
    auto& state = *impl_;
    state.initialized = state.configured = false;
    if (!probe_alive()) {
        state.running = false;
        return false;
    }
    std::array<uint8_t, 4> header{};
    // The SPI file can outlive the module. Use the current sensor header to
    // decide whether a previous ranging session needs stopping.
    state.running = state.bus.spi.read_regs(0, header.data(), header.size()) && ready_header(header.data());
    if (state.running) stop_ranging();
    // Without a hardware LPn GPIO, an aborted firmware upload can leave the
    // sensor MCU held in reset (page 0 reg 0x0B = 0). Release it before init.
    constexpr uint8_t page0 = 0, page2 = 2, zero = 0, one = 1;
    state.bus.spi.write_regs(0x7fff, &page0, 1);
    state.bus.spi.write_regs(0x000c, &zero, 1);
    state.bus.spi.write_regs(0x000b, &one, 1);
    state.bus.spi.write_regs(0x7fff, &page2, 1);
    state.uld = {};
    state.uld.platform.context = &state.bus;
    state.bus.failed = false;
    state.initialized = vl53l8cx_init(&state.uld) == VL53L8CX_STATUS_OK;
    return state.initialized;
}

bool TofSensor::apply_config(const TofConfig& config) {
    auto& state = *impl_;
    if (!state.initialized || state.running || !TofSettings::valid(config)) return false;
    state.bus.failed = false;
    state.configured = false;
    auto* uld = &state.uld;
    const auto order = config.target_order == TargetOrder::Closest ? VL53L8CX_TARGET_ORDER_CLOSEST : VL53L8CX_TARGET_ORDER_STRONGEST;
    const auto mode = config.ranging_mode == RangingMode::Continuous ? VL53L8CX_RANGING_MODE_CONTINUOUS : VL53L8CX_RANGING_MODE_AUTONOMOUS;
    if (vl53l8cx_set_resolution(uld, config.resolution) || vl53l8cx_set_ranging_frequency_hz(uld, config.freq_hz) ||
        vl53l8cx_set_ranging_mode(uld, mode) || vl53l8cx_set_integration_time_ms(uld, config.integration_ms) ||
        vl53l8cx_set_sharpener_percent(uld, config.sharpener_pct) || vl53l8cx_set_target_order(uld, order)) return false;
    state.config = config;
    state.configured = true;
    return true;
}

bool TofSensor::start_ranging() {
    auto& state = *impl_;
    if (!state.configured) return false;
    state.bus.failed = false;
    state.running = vl53l8cx_start_ranging(&state.uld) == VL53L8CX_STATUS_OK;
    return state.running;
}

bool TofSensor::stop_ranging() {
    auto& state = *impl_;
    if (!state.running) return true;
    state.running = false;
    state.bus.failed = false;
    return vl53l8cx_stop_ranging(&state.uld) == VL53L8CX_STATUS_OK;
}

bool TofSensor::set_power_mode(bool sleep) {
    auto& state = *impl_;
    if (!state.initialized || state.running) return false;
    state.bus.failed = false;
    return vl53l8cx_set_power_mode(&state.uld, sleep ? VL53L8CX_POWER_MODE_SLEEP : VL53L8CX_POWER_MODE_WAKEUP) == VL53L8CX_STATUS_OK;
}

bool TofSensor::data_ready(bool& ready) {
    auto& state = *impl_;
    ready = false;
    if (!state.running) return false;
    state.bus.failed = false;
    uint8_t value = 0;
    const bool ok = vl53l8cx_check_data_ready(&state.uld, &value) == VL53L8CX_STATUS_OK;
    ready = ok && value != 0;
    return ok;
}

bool TofSensor::read_frame(TofFrame& frame) {
    auto& state = *impl_;
    if (!state.running) return false;
    const auto start = TofPollScheduler::Clock::now();
    state.bus.failed = false;
    VL53L8CX_ResultsData results{};
    if (vl53l8cx_get_ranging_data(&state.uld, &results) != VL53L8CX_STATUS_OK ||
        state.uld.streamcount == 255) return false;
    frame = {};
    frame.timestamp_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(start.time_since_epoch()).count();
    frame.spi_read_us = std::chrono::duration_cast<std::chrono::microseconds>(TofPollScheduler::Clock::now() - start).count();
    frame.resolution = state.config.resolution;
    frame.stream_count = state.uld.streamcount;
    std::copy_n(results.distance_mm, frame.resolution, frame.distance_mm);
    std::copy_n(results.target_status, frame.resolution, frame.target_status);
    std::copy_n(results.range_sigma_mm, frame.resolution, frame.sigma_mm);
    std::copy_n(results.signal_per_spad, frame.resolution, frame.signal_kcps);
    orient_and_summarize(frame, state.config);
    return true;
}
} // namespace microduck::tof
