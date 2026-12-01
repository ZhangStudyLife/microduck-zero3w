#include <microduck/at32_imu.hpp>

#include <asm/termbits.h>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <thread>
#include <unistd.h>

namespace {
using Clock = std::chrono::steady_clock;
using Byte = std::uint8_t;

std::uint32_t u32(const Byte* data) {
    return std::uint32_t(data[0]) | (std::uint32_t(data[1]) << 8) |
           (std::uint32_t(data[2]) << 16) | (std::uint32_t(data[3]) << 24);
}

float f32(const Byte* data) {
    const auto bits = u32(data);
    float value;
    std::memcpy(&value, &bits, sizeof(bits));
    return value;
}

std::uint64_t u64(const Byte* data) {
    return u32(data) | (std::uint64_t(u32(data + 4)) << 32);
}

template<std::size_t N>
void read_floats(const Byte* data, std::array<float, N>& values) {
    for (std::size_t i = 0; i < N; ++i)
        values[i] = f32(data + 4 * i);
}

bool wait_port(int fd, short events, Clock::time_point deadline) {
    for (;;) {
        const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now()).count();
        pollfd port{fd, events, 0};
        const int ready = poll(&port, 1, remaining > 0 ? int(remaining) : 0);
        if (ready < 0 && errno == EINTR) continue;
        if (ready < 0) return false;
        if (ready == 0) {
            errno = ETIMEDOUT;
            return false;
        }
        if (port.revents & (POLLERR | POLLHUP | POLLNVAL)) {
            errno = EIO;
            return false;
        }
        return true;
    }
}

std::uint16_t crc16(const Byte* data, std::size_t size) {
    std::uint16_t crc = 0xffff;
    while (size--) {
        crc ^= std::uint16_t(*data++) << 8;
        for (int bit = 0; bit < 8; ++bit)
            crc = (crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0);
    }
    return crc;
}

bool decode(const Byte* frame, At32ImuState& state) {
    const Byte* payload = frame + 8;
    At32ImuState sample{};
    sample.seq = u32(frame + 4);

    if (frame[2] == 0x12 && frame[3] == 56 && u32(payload) == 1) {
        sample.boot_error = u32(payload + 4);
        sample.sensor_phase = u32(payload + 12);
        sample.sensor_error = u32(payload + 16);
        sample.flags = u32(payload + 44);
        state = sample;
        return true;
    }
    if (frame[2] != 0x01 || frame[3] < 6) return false;

    sample.time_us = u32(payload);
    sample.flags = payload[4];
    sample.mask = payload[5];
    if (sample.mask == 0 || sample.mask > 0x0f) return false;

    float* groups[] = {
        sample.euler_deg.data(), sample.quaternion.data(),
        sample.raw.data(), sample.filtered.data()
    };
    constexpr std::ptrdiff_t sizes[] = {3, 4, 6, 6};
    const Byte* cursor = payload + 6;
    const Byte* end = payload + frame[3];
    for (int group = 0; group < 4; ++group) {
        if (!(sample.mask & (1 << group))) continue;
        if (end - cursor < sizes[group] * 4) return false;
        for (int i = 0; i < sizes[group]; ++i, cursor += 4)
            groups[group][i] = f32(cursor);
    }
    if (cursor != end) return false;
    state = sample;
    return true;
}
}

struct At32Imu::Reply {
    std::uint32_t seq;
    Byte op;
    Byte* data;
    std::size_t size;
    int result = -1;
};

bool At32Imu::open(const char* device, unsigned baud) {
    close();
    fd_ = ::open(device, O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    if (fd_ < 0) return false;
    if (flock(fd_, LOCK_EX | LOCK_NB) < 0 || !set_baud(baud)) {
        close();
        return false;
    }
    command_seq_ = std::uint32_t(Clock::now().time_since_epoch().count());
    return true;
}

bool At32Imu::set_baud(unsigned baud) {
    termios2 config{};
    if (ioctl(fd_, TCGETS2, &config) < 0) return false;

    config.c_iflag = config.c_oflag = config.c_lflag = 0;
    config.c_cflag = BOTHER | CS8 | CLOCAL | CREAD;
    config.c_ispeed = config.c_ospeed = baud;
    config.c_cc[VMIN] = config.c_cc[VTIME] = 0;
    if (ioctl(fd_, TCSETSF2, &config) < 0) return false;

    baud_ = baud;
    pending_ = 0;
    return true;
}

bool At32Imu::scan(At32ImuStatus& status, const char* device) {
    if (!open(device)) return false;
    if (rescan(status)) return true;
    close();
    return false;
}

bool At32Imu::rescan(At32ImuStatus& status) {
    if (fd_ < 0) {
        errno = EBADF;
        return false;
    }
    constexpr unsigned speeds[] = {2000000, 1000000, 3000000, 6000000, 115200};
    for (const unsigned baud : speeds) {
        if (baud != baud_ && !set_baud(baud)) return false;
        At32ImuStatus candidate;
        const int result = query(candidate);
        if (result == 0 && candidate.config.baud == baud) {
            status = candidate;
            return true;
        }
        if (result < 0 && errno != ETIMEDOUT && errno != EPROTO) return false;
    }
    errno = ETIMEDOUT;
    return false;
}

void At32Imu::close() {
    const int saved = errno;
    if (fd_ >= 0) ::close(fd_);
    fd_ = -1;
    baud_ = 0;
    pending_ = 0;
    errno = saved;
}

bool At32Imu::read(At32ImuState& state, int timeout_ms) {
    if (fd_ < 0 || timeout_ms < 0) {
        errno = fd_ < 0 ? EBADF : EINVAL;
        return false;
    }
    return receive(Clock::now() + std::chrono::milliseconds(timeout_ms), &state, nullptr);
}

bool At32Imu::read_temperature(At32ImuTemperature& temperature, int timeout_ms) {
    if (fd_ < 0 || timeout_ms < 0) {
        errno = fd_ < 0 ? EBADF : EINVAL;
        return false;
    }
    return receive(Clock::now() + std::chrono::milliseconds(timeout_ms), nullptr, nullptr, &temperature);
}

bool At32Imu::receive(Clock::time_point deadline, At32ImuState* state, Reply* reply,
                      At32ImuTemperature* temperature) {
    do {
        if (!wait_port(fd_, POLLIN, deadline)) return false;

        const ssize_t count = ::read(fd_, buffer_.data() + pending_, 4096);
        if (count < 0 && (errno == EINTR || errno == EAGAIN)) continue;
        if (count < 0) return false;

        const std::size_t total = pending_ + count;
        std::size_t offset = 0;
        bool received = false;
        while (offset < total) {
            const Byte* frame = buffer_.data() + offset;
            const std::size_t left = total - offset;
            if (frame[0] != 0xa5 || (left >= 2 && frame[1] != 0x5a)) {
                ++offset;
                continue;
            }
            if (left < 4) break;
            const std::size_t size = frame[3] + 10;
            if (left < size) break;

            const auto expected = frame[size - 2] | (frame[size - 1] << 8);
            if (crc16(frame + 2, size - 4) != expected) {
                ++offset;
                continue;
            }
            if (temperature && frame[2] == 0x13 && frame[3] == 13) {
                const Byte* p = frame + 8;
                *temperature = {f32(p), f32(p + 4), std::int16_t(p[8] | (p[9] << 8)),
                                p[10], p[11], p[12]};
                received = true;
            }
            if (state || observer_) {
                At32ImuState sample;
                if (decode(frame, sample)) {
                    if (state) {
                        *state = sample;
                        received = true;
                    }
                    if (observer_) observer_(observer_context_, sample, frame, size);
                }
            }
            if (reply && frame[2] == 0x11 && frame[3] >= 2 && frame[8] == reply->op &&
                u32(frame + 4) == reply->seq) {
                const std::size_t reply_size = frame[9] == 0 ? reply->size : 0;
                if (frame[3] == reply_size + 2) {
                    reply->result = frame[9];
                    if (reply_size) std::memcpy(reply->data, frame + 10, reply_size);
                }
                received = true;
            }
            offset += size;
        }
        pending_ = total - offset;
        std::memmove(buffer_.data(), buffer_.data() + offset, pending_);
        if (received) return true;
    } while (Clock::now() < deadline);

    errno = ETIMEDOUT;
    return false;
}

int At32Imu::command(Byte op, const Byte* args, std::size_t args_size,
                     Byte* data, std::size_t data_size, int timeout_ms) {
    if (fd_ < 0) {
        errno = EBADF;
        return -1;
    }
    const auto seq = ++command_seq_;
    Byte frame[18] = {0xa5, 0x5a, 0x10, Byte(1 + args_size)};
    for (int i = 0; i < 4; ++i) frame[4 + i] = Byte(seq >> (8 * i));
    frame[8] = op;
    if (args_size) std::memcpy(frame + 9, args, args_size);
    const auto crc = crc16(frame + 2, 7 + args_size);
    frame[9 + args_size] = Byte(crc);
    frame[10 + args_size] = Byte(crc >> 8);

    const auto deadline = Clock::now() + std::chrono::milliseconds(timeout_ms);
    const std::size_t size = 11 + args_size;
    for (std::size_t sent = 0; sent < size;) {
        if (!wait_port(fd_, POLLOUT, deadline)) return -1;
        const auto count = ::write(fd_, frame + sent, size - sent);
        if (count < 0 && (errno == EINTR || errno == EAGAIN) && Clock::now() < deadline)
            continue;
        if (count < 0) return -1;
        if (count == 0) {
            errno = EIO;
            return -1;
        }
        sent += count;
    }

    Reply reply{seq, op, data, data_size};
    if (!receive(deadline, nullptr, &reply)) return -1;
    if (reply.result < 0) errno = EPROTO;
    return reply.result;
}

int At32Imu::query(At32ImuStatus& status) {
    Byte data[132];
    const int result = command(0x01, nullptr, 0, data, sizeof(data));
    if (result != 0) return result;

    const auto word = [&](std::size_t i) { return u32(data + 4 * i); };
    if (word(0) != 1) {
        errno = EPROTO;
        return -1;
    }
    status.config = {word(1), std::uint16_t(word(2)), Byte(word(3))};
    status.flags = word(4);
    status.frames = word(5);
    status.time_us = word(6);
    status.heartbeat = word(7);
    status.sensor_id = word(8);
    status.sensor_phase = word(9);
    status.sensor_error = word(10);
    status.missed = word(11);
    status.late = word(12);
    status.no_data = word(13);
    status.invalid = word(14);
    status.dma_timeouts = word(15);
    status.dma_errors = word(16);
    status.overlaps = word(17);
    status.tx_dropped = word(18);
    status.tx_errors = word(19);
    status.rx_errors = word(20);
    status.crc_errors = word(21);
    status.cal_mode = word(22);
    status.cal_state = word(23);
    status.poses = word(24);
    status.samples = word(25);
    status.stable = word(26);
    status.total_samples = word(27);
    status.cal_error = word(28);
    status.solve_steps = word(29);
    status.save_result = word(30);
    status.fit_rms = f32(data + 124);
    status.max_norm_error = f32(data + 128);
    return 0;
}

int At32Imu::diagnose(At32ImuDiagnostic& diagnostic) {
    Byte data[56];
    const int result = command(0x08, nullptr, 0, data, sizeof(data));
    if (result != 0) return result;

    const auto word = [&](std::size_t i) { return u32(data + 4 * i); };
    if (word(0) != 1) {
        errno = EPROTO;
        return -1;
    }
    diagnostic = {word(1), word(2), word(3), word(4), word(5), word(6), word(7),
                  word(8), word(9), word(10), word(11), word(12), word(13)};
    return 0;
}

int At32Imu::configure(const At32ImuConfig& config) {
    const Byte args[] = {Byte(config.baud), Byte(config.baud >> 8), Byte(config.baud >> 16),
                         Byte(config.baud >> 24), Byte(config.rate_hz), Byte(config.rate_hz >> 8),
                         config.mask};
    const int result = command(0x02, args, sizeof(args), nullptr, 0);
    if (result != 0) return result;
    if (config.baud != baud_) {
        if (!set_baud(config.baud)) return -1;
        // The MCU switches 20 ms after transmitting the ACK at the old speed.
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
    }
    At32ImuStatus confirmed;
    const int query_result = query(confirmed);
    if (query_result != 0) return query_result;

    if (confirmed.config.baud != config.baud || confirmed.config.rate_hz != config.rate_hz ||
        confirmed.config.mask != config.mask) {
        errno = EPROTO;
        return -1;
    }
    return 0;
}

int At32Imu::calibrate(At32ImuCalAction action) {
    const Byte arg = Byte(action);
    return command(0x04, &arg, 1, nullptr, 0);
}

int At32Imu::set_output(bool enabled) {
    const Byte arg = enabled;
    return command(0x03, &arg, 1, nullptr, 0);
}

int At32Imu::timing(Byte stage, At32ImuTiming& timing) {
    Byte data[41];
    const int result = command(0x06, &stage, 1, data, sizeof(data));
    if (result != 0) return result;
    if (data[0] != stage) {
        errno = EPROTO;
        return -1;
    }
    timing = {u32(data + 1), u32(data + 5), u64(data + 9),
              u32(data + 17), u32(data + 21), u32(data + 25), u32(data + 29), u64(data + 33)};
    return 0;
}

int At32Imu::reset_timing() {
    return command(0x07, nullptr, 0, nullptr, 0);
}

int At32Imu::reinitialize() {
    return command(0x0a, nullptr, 0, nullptr, 0);
}

int At32Imu::heater(At32ImuHeaterAction action, Byte target_c, std::int16_t offset_tenths) {
    const auto offset = std::uint16_t(offset_tenths);
    const Byte args[] = {Byte(action), target_c, Byte(offset), Byte(offset >> 8)};
    return command(0x0b, args, sizeof(args), nullptr, 0);
}

int At32Imu::calibration(At32ImuCalParams& params) {
    Byte data[64];
    const int result = command(0x09, nullptr, 0, data, sizeof(data));
    if (result != 0) return result;

    params.flags = u32(data);
    read_floats(data + 4, params.gyro_bias_dps);
    read_floats(data + 16, params.accel_bias_g);
    read_floats(data + 28, params.matrix);
    return 0;
}

int At32Imu::save() {
    return command(0x05, nullptr, 0, nullptr, 0, 1000);
}

#ifdef AT32_IMU_CLI
#include <charconv>
#include <cstdio>
#include <string_view>

namespace {
template<std::size_t N>
void print_group(const char* name, const std::array<float, N>& values, int digits = 3) {
    std::printf(" %s=", name);
    for (std::size_t i = 0; i < N; ++i)
        std::printf("%s%.*f", i == 0 ? "" : ",", digits, values[i]);
}

void print_status(const At32ImuState& state) {
    std::printf("online=1 valid=%d seq=%u flags=0x%02x mask=0x%02x",
                state.valid(), state.seq, unsigned(state.flags), unsigned(state.mask));
    if (state.mask == 0) {
        std::printf(" boot_error=%u sensor_phase=%u sensor_error=%u",
                    state.boot_error, state.sensor_phase, state.sensor_error);
    } else {
        std::printf(" time_us=%u", state.time_us);
        if (state.mask & 1) print_group("roll_pitch_yaw_deg", state.euler_deg);
        if (state.mask & 2) print_group("quaternion_wxyz", state.quaternion);
        if (state.mask & 4) print_group("raw_gxyz_axyz", state.raw);
        if (state.mask & 8) print_group("filtered_gxyz_axyz", state.filtered);
    }
    std::puts("");
    std::fflush(stdout);
}

int usage(FILE* stream = stderr) {
    std::fputs(
        "Usage: at32_imu [--device PATH] [--baud CURRENT] COMMAND\n"
        "J2/IMU1: /dev/ttyS3 (default); J4/IMU2: /dev/ttyS5.\n"
        "Commands: scan | status | watch | debug | save | reinit\n"
        "          set [baud=N] [rate=N] [data=GROUPS]\n"
        "          cal gyro|accel|capture|solve|cancel|status|params\n"
        "          output on|off | timing 0..13|reset | temperature\n"
        "          heater stop|unlock | heater start TARGET_C OFFSET_TENTHS\n"
        "Groups: euler,quat,raw,filtered (comma-separated), or all\n"
        "Default current baud: 2000000. Save writes both settings and calibration to Flash.\n",
        stream);
    return stream == stdout ? 0 : 2;
}

bool number(std::string_view text, unsigned& value) {
    const auto end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, value);
    return parsed.ec == std::errc{} && parsed.ptr == end;
}

Byte data_mask(std::string_view text) {
    if (text == "all") return 0x0f;

    constexpr std::string_view names[] = {"euler", "quat", "raw", "filtered"};
    Byte mask = 0;
    for (;;) {
        const auto comma = text.find(',');
        const auto group = text.substr(0, comma);
        int bit = 0;
        while (bit < 4 && group != names[bit]) ++bit;
        if (bit == 4) return 0;
        mask |= Byte(1 << bit);
        if (comma == std::string_view::npos) return mask;
        text.remove_prefix(comma + 1);
    }
}

int report(int result, const char* action) {
    if (result == 0) return 0;
    if (result < 0) {
        std::perror(action);
        return 1;
    }
    constexpr const char* reasons[] = {
        "ok", "busy", "too few poses", "motion detected", "duplicate pose",
        "singular fit", "calibration quality too low", "calibration timeout",
        "unsupported command or wrong calibration step", "invalid arguments",
        "UART bandwidth limit exceeded", "Flash write or verification failed", "IMU not ready"
    };
    const char* reason = result < int(sizeof(reasons) / sizeof(reasons[0])) ?
                         reasons[result] : "unknown result";
    std::fprintf(stderr, "%s: MCU result %d (%s)\n", action, result, reason);
    return 1;
}

void print_config(const At32ImuConfig& config) {
    std::printf("baud=%u rate_hz=%u mask=0x%02x\n",
                config.baud, unsigned(config.rate_hz), unsigned(config.mask));
}

void print_cal(const At32ImuStatus& s) {
    constexpr const char* states[] = {
        "idle", "waiting_pose", "waiting_stable", "collecting", "solving", "done", "failed"
    };
    const char* state = s.cal_state < sizeof(states) / sizeof(states[0]) ? states[s.cal_state] : "unknown";
    std::printf("cal_mode=%u cal_state=%u(%s) poses=%u samples=%u stable=%u total_samples=%u "
                "cal_error=%u solve_steps=%u fit_rms=%.5f max_norm_error=%.5f save_result=%u\n",
                s.cal_mode, s.cal_state, state, s.poses, s.samples, s.stable, s.total_samples,
                s.cal_error, s.solve_steps, s.fit_rms, s.max_norm_error, s.save_result);
}

int debug(At32Imu& imu) {
    At32ImuStatus s;
    At32ImuDiagnostic d;
    if (report(imu.query(s), "status query") || report(imu.diagnose(d), "diagnostic query")) return 1;

    print_config(s.config);
    std::printf("flags=0x%02x frames=%u time_us=%u heartbeat=%u\n", s.flags, s.frames, s.time_us, s.heartbeat);
    std::printf("sensor_id=0x%02x sensor_phase=%u sensor_error=%u boot_error=%u core_hz=%u\n",
                d.sensor_id, d.sensor_phase, d.sensor_error, d.boot_error, d.core_hz);
    std::printf("drdy_edges=%u fallback_reads=%u last_status=0x%02x pb0_level=%u sample_age_us=%u config_index=%u\n",
                d.drdy_edges, d.fallback_reads, d.last_status, d.pb0_level, d.sample_age_us, d.config_index);
    std::printf("missed=%u late=%u no_data=%u invalid=%u dma_timeouts=%u dma_errors=%u overlaps=%u\n",
                s.missed, s.late, s.no_data, s.invalid, s.dma_timeouts, s.dma_errors, s.overlaps);
    std::printf("tx_dropped=%u tx_errors=%u rx_errors=%u crc_errors=%u\n",
                s.tx_dropped, s.tx_errors, s.rx_errors, s.crc_errors);
    print_cal(s);
    return 0;
}

int set_config(At32Imu& imu, int count, char** args) {
    At32ImuStatus status;
    if (report(imu.query(status), "status query")) return 1;
    auto config = status.config;

    for (int i = 0; i < count; ++i) {
        const std::string_view arg = args[i];
        const auto equals = arg.find('=');
        if (equals == std::string_view::npos) return usage();
        const auto key = arg.substr(0, equals);
        const auto text = arg.substr(equals + 1);
        unsigned value;
        if (key == "data") {
            config.mask = data_mask(text);
            if (!config.mask) return usage();
        } else if (key == "baud" && number(text, value) && value > 0) {
            config.baud = value;
        } else if (key == "rate" && number(text, value) && value <= 65535) {
            config.rate_hz = std::uint16_t(value);
        } else {
            return usage();
        }
    }
    if (report(imu.configure(config), "configure")) return 1;
    print_config(config);
    return 0;
}

int calibration(At32Imu& imu, std::string_view action) {
    if (action == "status") {
        At32ImuStatus s;
        if (report(imu.query(s), "calibration status")) return 1;
        print_cal(s);
        return 0;
    }
    if (action == "params") {
        At32ImuCalParams p;
        if (report(imu.calibration(p), "calibration parameters")) return 1;
        std::printf("flags=0x%02x", p.flags);
        print_group("gyro_bias_dps", p.gyro_bias_dps, 6);
        print_group("accel_bias_g", p.accel_bias_g, 6);
        print_group("matrix", p.matrix, 6);
        std::puts("");
        return 0;
    }

    constexpr std::string_view actions[] = {"gyro", "accel", "capture", "solve", "cancel"};
    for (unsigned i = 0; i < sizeof(actions) / sizeof(actions[0]); ++i) {
        if (action == actions[i]) {
            if (report(imu.calibrate(At32ImuCalAction(i + 1)), "calibration")) return 1;
            std::puts("accepted");
            return 0;
        }
    }
    return usage();
}

int telemetry(At32Imu& imu, bool watch) {
    At32ImuState state;
    auto next_print = Clock::now();
    do {
        if (!imu.read(state, 1200)) {
            if (errno != ETIMEDOUT) return report(-1, "telemetry");
            std::puts("online=0 valid=0");
            std::fflush(stdout);
            if (!watch) return 1;
        } else if (Clock::now() >= next_print) {
            print_status(state);
            next_print = Clock::now() + std::chrono::milliseconds(100);
        }
    } while (watch);
    return 0;
}
}

int main(int argc, char** argv) {
    if (argc == 2 && std::string_view(argv[1]) == "--help") return usage(stdout);

    At32Imu imu;
    unsigned baud = 2000000;
    const char* device = "/dev/ttyS3";
    while (argc >= 4) {
        const std::string_view option = argv[1];
        if (option == "--device") device = argv[2];
        else if (option == "--baud") {
            if (!number(argv[2], baud) || !baud) return usage();
        } else break;
        argc -= 2;
        argv += 2;
    }
    if (argc == 2 && std::string_view(argv[1]) == "scan") {
        At32ImuStatus status;
        if (!imu.scan(status, device)) return report(-1, device);
        print_config(status.config);
        return 0;
    }

    if (argc < 2) return usage();

    const std::string_view op = argv[1];
    if (!imu.open(device, baud)) return report(-1, device);
    if (argc == 2) {
        if (op == "status" || op == "watch") return telemetry(imu, op == "watch");
        if (op == "debug") return debug(imu);
        if (op == "save") {
            if (report(imu.save(), "save")) return 1;
            std::puts("saved");
            return 0;
        }
        if (op == "reinit") return report(imu.reinitialize(), "reinit");
        if (op == "temperature") {
            At32ImuTemperature t;
            if (!imu.read_temperature(t)) return report(-1, "temperature");
            std::printf("raw_c=%.2f duty_percent=%.2f offset_tenths=%d target_c=%u state=%u fresh=%u\n",
                        t.raw_c, t.duty_percent, int(t.offset_tenths), unsigned(t.target_c),
                        unsigned(t.heater_state), unsigned(t.fresh));
            return 0;
        }
    }
    if (op == "set" && argc >= 3) return set_config(imu, argc - 2, argv + 2);
    if (argc == 3) {
        const std::string_view arg = argv[2];
        if (op == "cal") return calibration(imu, arg);
        if (op == "output" && (arg == "on" || arg == "off"))
            return report(imu.set_output(arg == "on"), "output");
        if (op == "timing") {
            if (arg == "reset") return report(imu.reset_timing(), "timing reset");
            unsigned stage;
            if (!number(arg, stage) || stage > 13) return usage();
            At32ImuTiming t;
            if (report(imu.timing(Byte(stage), t), "timing")) return 1;
            std::printf("stage=%u core_hz=%u elapsed_us=%u idle_cycles=%llu count=%u last=%u min=%u max=%u total=%llu\n",
                        stage, t.core_hz, t.elapsed_us, static_cast<unsigned long long>(t.idle_cycles),
                        t.count, t.last, t.min, t.max, static_cast<unsigned long long>(t.total));
            return 0;
        }
        if (op == "heater" && arg == "stop") return report(imu.heater(At32ImuHeaterAction::Stop), "heater");
        if (op == "heater" && arg == "unlock") return report(imu.heater(At32ImuHeaterAction::Unlock), "heater");
    }
    if (op == "heater" && argc == 5 && std::string_view(argv[2]) == "start") {
        unsigned target;
        int offset;
        const char* end = argv[4] + std::strlen(argv[4]);
        const auto parsed = std::from_chars(argv[4], end, offset);
        if (!number(argv[3], target) || target < 35 || target > 55 || parsed.ec != std::errc{} ||
            parsed.ptr != end || offset < -150 || offset > 150) return usage();
        return report(imu.heater(At32ImuHeaterAction::Start, Byte(target), std::int16_t(offset)), "heater");
    }
    return usage();
}
#endif
