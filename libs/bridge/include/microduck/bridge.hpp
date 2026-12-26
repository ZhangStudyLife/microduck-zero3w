#pragma once

#include <microduck/ipc/paths.hpp>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

namespace microduck::bridge {

constexpr std::size_t max_axes = 15;
constexpr double gear_ratio = 70070.0 / 243.0;
constexpr unsigned package_limit = 140 * 1024;
constexpr unsigned default_baud = 3000000;
struct Identity {
    uint32_t protocol{}, firmware{}, revision{}, baud{}, time_us{}, slot{}, generation{}, flags{};
    uint32_t size{}, crc32{};
    bool confirmed{};
    std::array<uint32_t, 8> supported{};
    bool powered() const { return flags & 2; }
};
struct Imu {
    uint32_t sample{}, time_us{}, age_us{};
    uint8_t flags{};
    std::array<float, 4> quaternion{}; // wxyz, IMU to world
    std::array<float, 3> gyro_rad_s{}, accel_g{}, gravity{};
    bool valid() const { return flags & 1; }
};
// A pushed frame contains a sequence and MCU timestamp. Its host timestamp
// is taken after reading the frame, so delivery_us excludes the UART.
struct Observation {
    Imu imu{};
    int64_t received_ns{};
    uint32_t delivery_us{};
};
class Stream {
  public:
    explicit Stream(const char* path = IMU_FAST_SOCK);
    ~Stream();
    Stream(const Stream&) = delete;
    Stream& operator=(const Stream&) = delete;
    // false on timeout. Zero timeout consumes an already queued frame only.
    bool read(Observation& out, std::chrono::milliseconds timeout);

  private:
    int fd_;
};
struct Body {
    std::array<float, 3> angular_velocity{}, projected_gravity{};
};
// Apply the measured sensor-to-trunk mounting rotation once, after decoding.
Body body(const Imu&, const std::array<float, 4>& sensor_to_body);
std::array<float, 4> mounting(const std::array<float, 3>& level, const std::array<float, 3>& nose_up);

struct Axis {
    uint8_t bus{}, id{};
};
struct Target {
    Axis axis{};
    // Output-equivalent SI units. q = continuous rotor angle / gear ratio.
    double q{}, kp{}, kd{}, velocity{}, feedforward_nm{};
};
struct Joint {
    Axis axis{};
    uint8_t flags{}, mode{};
    int16_t speed_raw{}, torque_raw{};
    int32_t rotor_raw{};
    uint16_t output_raw{};
    uint32_t errors{}, replies{}, losses{};
    int8_t shell_c{};
    uint8_t winding_c{}, warning{};
    double q{}, velocity{}, output_deg{}, voltage{}, torque_nm{};
    bool fresh() const { return flags & 1; }
    bool healthy() const { return (flags & 15) == 1 && mode == 1 && !errors && !warning; }
};
struct Group {
    uint32_t sequence{}, time_us{}, accepted_us{}, sent_us{}, roundtrip_us{};
    uint8_t count{};
    bool powered{}, retried{};
    Imu imu{};
    std::array<Joint, max_axes> joints{};
    const Joint* find(Axis axis) const;
};
struct Status {
    uint32_t board{}, op{}, result{}, rate{}, samples{}, missed{}, overruns{}, dma_errors{}, stalls{},
        imu_error{}, valid{}, gyro_calibrated{}, fault{}, uptime_us{}, busy_permil{}, min_us{}, max_us{},
        peak_latency_cycles{}, peak_compute_cycles{}, tx_dropped{}, uart_errors{}, crc_errors{},
        uart_restarts{}, motor_active{}, disabled_buses{}, cal_state{}, poses{}, cal_error{}, clock_hz{},
        external{}, stack_imu{}, stack_motor{}, stack_host{}, tilt_adaptive{};
};
struct BusStats {
    uint32_t detected{}, queried{}, good{}, bad{}, skipped{}, peak_us{}, idle_high{}, tx_low{}, timeouts{},
        crc{};
};
struct Diagnostics {
    uint32_t format{}, state{}, stop{}, rounds{}, late_rounds{}, session{}, active_targets{}, expired{},
        rejected{}, peak_us{}, isolated{}, powered{};
    std::array<BusStats, 3> bus{};
};
struct Calibration {
    uint32_t flags{};
    std::array<float, 3> gyro_dps{}, accel_g{};
    std::array<float, 9> matrix{};
};
struct Counters {
    uint32_t frames{}, gaps{}, crc_errors{}, recovered{}, host_overruns{}, host_frame_errors{},
        buffer_overruns{};
};
struct Report {
    Status status{};
    Diagnostics diagnostics{};
    Counters counters{};
};
enum class Setting : uint8_t {
    status = 0,
    rate = 1,
    reboot = 2,
    recover_imu = 4,
    calibrate = 5,
    poll = 6,
    save_cal = 8,
    tilt = 9,
    gap = 11
};
using Progress = std::function<void(uint32_t written, uint32_t total)>;

// One connection per caller. The service alone owns UART5. A driving connection
// holds a single lease and gets synchronous per-command feedback.
class Client {
  public:
    explicit Client(const char* socket = BRIDGE_SOCK);
    ~Client();
    Client(const Client&) = delete;
    Client& operator=(const Client&) = delete;
    struct Timing {
        uint32_t dispatch_us{}, service_us{}, return_us{};
    };
    Timing timing() const { return timing_; }
    Identity version();
    Identity baud(uint32_t rate);
    Report status();
    Status control(Setting op, unsigned arg = 0);
    Imu sample();
    Calibration calibration();
    Group motors();                     // cached diagnostic feedback, never treated as a fresh command
    void start(unsigned seconds = 20);  // starts scan without waiting for motor boot
    Group first();                      // count==0 while scanning
    Group begin(unsigned seconds = 20); // explicit zero-torque scan; 0 selects streaming
    Group drive(const Target* targets, std::size_t count, bool with_imu = true);
    Group drive(const std::array<Target, max_axes>& targets, std::size_t count, bool with_imu = true) {
        return drive(targets.data(), count, with_imu);
    }
    void stop();
    Identity upgrade(const char* package, bool recovery = false, bool allow_missing_imu = false,
                     Progress progress = {});

  private:
    Timing timing_{};
    int fd_ = -1;
    uint32_t sequence_ = 0;
    struct Reply;
    Reply call(uint32_t op, uint32_t value = 0, const Target* data = nullptr, std::size_t count = 0,
               int image = -1, const Progress& progress = {});
};
std::string stop_reason(uint32_t code, const Group&);
} // namespace microduck::bridge
