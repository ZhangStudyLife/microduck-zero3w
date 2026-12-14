#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace microduck::tof {

enum class TargetOrder { Closest, Strongest };
enum class RangingMode { Continuous, Autonomous };
enum class TofState { Sleeping, Debouncing, Initializing, Ranging, PowerSaved, Error };

inline constexpr int spi_min_hz = 500000;
inline constexpr int spi_probe_fallback_hz = 1000000;
inline constexpr int spi_max_hz = 3000000;

struct TofConfig {
    std::string device = "/dev/spidev3.0";
    int spi_hz = spi_max_hz;
    int resolution = 64;
    int freq_hz = 15;
    int integration_ms = 5;
    int sharpener_pct = 14;
    TargetOrder target_order = TargetOrder::Closest;
    RangingMode ranging_mode = RangingMode::Continuous;
    int idle_sleep_ms = 0;
    bool hflip = false;
    bool vflip = false;
    int rotate_deg = 0;
};

struct TofSettings {
    static bool valid(const TofConfig& config);
    // A whitespace-separated list of key=value assignments. Commit only after validation.
    static bool apply(TofConfig& config, std::string_view assignments, bool allow_device = false);
    static std::string serialize(const TofConfig& config);
};

constexpr std::string_view name(TargetOrder order) {
    return order == TargetOrder::Closest ? "closest" : "strongest";
}
constexpr std::string_view name(RangingMode mode) {
    return mode == RangingMode::Continuous ? "continuous" : "autonomous";
}
std::string_view name(TofState state);

struct TofFrame {
    uint64_t timestamp_ns;
    uint32_t seq;
    uint8_t resolution;
    uint8_t stream_count;
    int16_t distance_mm[64];
    uint8_t target_status[64];
    uint16_t sigma_mm[64];
    uint32_t signal_kcps[64];
    uint32_t spi_read_us;
    int16_t min_mm;
    int16_t center_mm;
    uint8_t valid_count;
};

// Fixed little-endian IPC packet. The trailing CRC32 covers every preceding byte.
struct TofBinaryPacket {
    static constexpr uint32_t magic = 0x464F544D;
    static constexpr uint16_t version = 1;
    static constexpr size_t size = 609;
    std::array<uint8_t, size> bytes;
    static TofBinaryPacket encode(const TofFrame& frame);
    static bool decode(const uint8_t* data, size_t length, TofFrame& frame);
};

class SpiTransport {
public:
    virtual ~SpiTransport() = default;
    virtual bool open(const std::string& device, int hz) = 0;
    virtual void close() = 0;
    virtual bool is_open() const = 0;
    virtual bool read_regs(uint16_t reg, uint8_t* data, size_t size) = 0;
    virtual bool write_regs(uint16_t reg, const uint8_t* data, size_t size) = 0;
    virtual void sleep_ms(unsigned ms) = 0;
};

class LinuxSpidevTransport final : public SpiTransport {
public:
    LinuxSpidevTransport() = default;
    ~LinuxSpidevTransport() override;
    LinuxSpidevTransport(const LinuxSpidevTransport&) = delete;
    LinuxSpidevTransport& operator=(const LinuxSpidevTransport&) = delete;
    bool open(const std::string& device, int hz) override;
    void close() override;
    bool is_open() const override { return fd_ >= 0; }
    bool read_regs(uint16_t reg, uint8_t* data, size_t size) override;
    bool write_regs(uint16_t reg, const uint8_t* data, size_t size) override;
    void sleep_ms(unsigned ms) override;
private:
    int fd_ = -1;
    uint32_t speed_hz_ = 0;
    std::array<uint8_t, 4096> tx_buf_{};
    std::array<uint8_t, 4096> rx_buf_{};
};

class MockSpiTransport final : public SpiTransport {
public:
    bool open(const std::string&, int) override { open_ = true; return true; }
    void close() override { open_ = false; }
    bool is_open() const override { return open_; }
    bool read_regs(uint16_t reg, uint8_t* data, size_t size) override;
    bool write_regs(uint16_t reg, const uint8_t* data, size_t size) override;
    void sleep_ms(unsigned) override {}
    std::array<uint8_t, 0x8000> registers{};
private:
    bool open_ = false;
};

class TofPollScheduler {
public:
    using Clock = std::chrono::steady_clock;
    using Time = Clock::time_point;
    void reset(const TofConfig& config, Time now);
    void observed(Time now, unsigned frames = 1);
    void not_ready(Time now);
    bool expired(Time now) const;
    Time next() const { return next_; }
    double fps() const;

private:
    Clock::duration nominal_{};
    Clock::duration period_{};
    Time last_{};
    Time next_{};
    bool has_frame_ = false;
    unsigned misses_ = 0;
};

// Mirror before clockwise rotation. Center is the mean of the valid central four zones.
void orient_and_summarize(TofFrame& frame, const TofConfig& config);

// Access a sensor from one thread at a time. Long ULD operations may block.
class TofSensor {
public:
    explicit TofSensor(SpiTransport& transport);
    ~TofSensor();
    bool probe_alive();
    bool soft_stop_and_init();
    bool apply_config(const TofConfig& config);
    bool start_ranging();
    bool stop_ranging();
    bool set_power_mode(bool sleep);
    bool data_ready(bool& ready);
    bool read_frame(TofFrame& frame);
private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace microduck::tof
