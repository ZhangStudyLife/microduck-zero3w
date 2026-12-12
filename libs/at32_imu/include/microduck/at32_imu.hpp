#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>

struct At32ImuState {
    std::uint32_t seq{}, time_us{};
    std::uint8_t flags{}, mask{}; // mask == 0 is a diagnostic frame.
    std::array<float, 3> euler_deg{}; // mask bit 0: roll, pitch, yaw
    std::array<float, 4> quaternion{}; // mask bit 1: w, x, y, z
    // gx, gy, gz (deg/s), ax, ay, az (g)
    std::array<float, 6> raw{}, filtered{}; // mask bits 2 and 3
    std::uint32_t boot_error{}, sensor_phase{}, sensor_error{}; // diagnostics only

    bool valid() const { return mask != 0 && (flags & 1); }
};

struct At32ImuConfig {
    std::uint32_t baud{};
    std::uint16_t rate_hz{};
    std::uint8_t mask{};
};

struct At32ImuStatus {
    At32ImuConfig config{};
    std::uint32_t flags{}, frames{}, time_us{}, heartbeat{};
    std::uint32_t sensor_id{}, sensor_phase{}, sensor_error{};
    std::uint32_t missed{}, late{}, no_data{}, invalid{}, dma_timeouts{}, dma_errors{}, overlaps{};
    std::uint32_t tx_dropped{}, tx_errors{}, rx_errors{}, crc_errors{};
    std::uint32_t cal_mode{}, cal_state{}, poses{}, samples{}, stable{}, total_samples{};
    std::uint32_t cal_error{}, solve_steps{}, save_result{};
    float fit_rms{}, max_norm_error{};
};

struct At32ImuDiagnostic {
    std::uint32_t boot_error{}, core_hz{}, sensor_phase{}, sensor_error{}, sensor_id{};
    std::uint32_t drdy_edges{}, fallback_reads{}, last_status{}, pb0_level{};
    std::uint32_t sample_age_us{}, flags{}, config_index{}, frames{};
};

enum class At32ImuCalAction : std::uint8_t { Gyro = 1, Accel, Capture, Solve, Cancel };

struct At32ImuCalParams {
    std::uint32_t flags{};
    std::array<float, 3> gyro_bias_dps{}, accel_bias_g{};
    std::array<float, 9> matrix{}; // row-major
};

struct At32ImuTiming {
    std::uint32_t core_hz{}, elapsed_us{};
    std::uint64_t idle_cycles{};
    std::uint32_t count{}, last{}, min{}, max{};
    std::uint64_t total{};
};

struct At32ImuTemperature {
    float raw_c{}, duty_percent{};
    std::int16_t offset_tenths{};
    std::uint8_t target_c{}, heater_state{}, fresh{};
};

enum class At32ImuHeaterAction : std::uint8_t { Stop, Start, Unlock };

struct At32ImuFirmware {
    std::uint32_t size{}, crc{};
};

struct At32ImuBootState {
    At32ImuFirmware staged{}, active{};
    std::uint32_t next{};
};

inline constexpr unsigned at32_package_limit = 12 + 56 * 1024;

class At32Imu {
public:
    At32Imu() = default;
    ~At32Imu() { close(); }
    At32Imu(const At32Imu&) = delete;
    At32Imu& operator=(const At32Imu&) = delete;

    bool open(const char* device = "/dev/ttyS3", unsigned baud = 2000000);
    // Opens the port at the speed confirmed by a status reply.
    bool scan(At32ImuStatus& status, const char* device = "/dev/ttyS3");
    // Probe an already open port without releasing its exclusive lock.
    bool rescan(At32ImuStatus& status);
    int native_handle() const { return fd_; }
    using FrameObserver = void (*)(void*, const At32ImuState&, const std::uint8_t*, std::size_t);
    // The frame bytes are valid for the duration of the callback.
    void observe_frames(FrameObserver observer, void* context) {
        observer_ = observer;
        observer_context_ = context;
    }
    void close();
    // Returns the latest decoded frame from a read batch.
    // On failure, state is unchanged and errno is set (including ETIMEDOUT).
    bool read(At32ImuState& state, int timeout_ms = 200);
    bool discard_input();
    std::optional<std::uint32_t> received_bytes() const;

    // Command results: 0 success, positive MCU result, -1 host error (errno).
    // Call methods sequentially on the same port.
    int query(At32ImuStatus& status);
    int diagnose(At32ImuDiagnostic& diagnostic);
    // Applies the settings in RAM and confirms them at the new speed.
    int configure(const At32ImuConfig& config);
    int set_output(bool enabled);
    int timing(std::uint8_t stage, At32ImuTiming& timing);
    int reset_timing();
    int reinitialize();
    int heater(At32ImuHeaterAction action, std::uint8_t target_c = 0, std::int16_t offset_tenths = 0);
    // Wait for a fresh type 0x13 frame. Pose and diagnostic frames still reach the observer.
    bool read_temperature(At32ImuTemperature& temperature, int timeout_ms = 1000);
    int calibrate(At32ImuCalAction action);
    int calibration(At32ImuCalParams& params);
    // Saves both the current communication settings and the calibration.
    int save();
    int firmware(At32ImuFirmware& info);
    int enter_bootloader();
    int boot_info(At32ImuBootState& state);
    int boot_begin(const At32ImuFirmware& image, At32ImuBootState& state);
    int boot_data(unsigned offset, const std::uint8_t* bytes, unsigned size, At32ImuBootState& state);
    int boot_finish(At32ImuBootState& state);
    int boot_run(At32ImuBootState& state);
    bool set_baud(unsigned baud);

private:
    struct Reply;
    int boot_command(std::uint8_t op, const std::uint8_t* args, unsigned size,
                     At32ImuBootState& state, int timeout_ms);
    bool receive(std::chrono::steady_clock::time_point deadline, At32ImuState* state, Reply* reply,
                 At32ImuTemperature* temperature = nullptr);
    int command(std::uint8_t op, const std::uint8_t* args, std::size_t args_size,
                std::uint8_t* data, std::size_t data_size, int timeout_ms = 100);
    int exchange(std::uint8_t type, std::uint8_t op, const std::uint8_t* args, std::size_t args_size,
                 std::uint8_t* data, std::size_t data_size, int timeout_ms);

    FrameObserver observer_ = nullptr;
    void* observer_context_ = nullptr;
    int fd_ = -1;
    unsigned baud_ = 0;
    std::uint32_t command_seq_ = 0;
    std::array<std::uint8_t, 4096 + 265> buffer_{}; // read batch + partial frame
    std::size_t pending_ = 0;
};

// View of a validated .imu package. The caller owns the bytes throughout the transfer.
bool at32_package(const std::uint8_t* bytes, std::size_t length, At32ImuFirmware& info);
using At32FlashProgress = void (*)(void*, unsigned);
// Uses the already locked port. Success leaves it at the running application's speed.
// Failure closes it. Only an explicit new invocation initiates another BEGIN.
int at32_flash(At32Imu& imu, unsigned preferred_baud, const At32ImuFirmware& image,
               const std::uint8_t* payload, const char*& stage, At32FlashProgress progress, void* context);
