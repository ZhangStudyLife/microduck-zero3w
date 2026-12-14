#include <microduck/ipc/paths.hpp>
#include <microduck/ipc/unix_address.hpp>
#include <microduck/at32_imu.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <future>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <linux/serial.h>
#include <poll.h>
#include <sstream>
#include <stdexcept>
#include <string>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <vector>

namespace {
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
using Byte = std::uint8_t;

struct Socket {
    int fd;
    explicit Socket(int type, const char* path) {
        sockaddr_un address{};
        if (!unix_address(address, path)) throw std::runtime_error(std::strerror(errno));
        fd = socket(AF_UNIX, type | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        if (fd < 0) throw std::runtime_error(std::strerror(errno));
        unlink(path); // systemd owns and protects the socket directory.
        if (bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) < 0 ||
            (type == SOCK_SEQPACKET && listen(fd, 16) < 0)) {
            const std::runtime_error error(std::strerror(errno));
            close(fd);
            throw error;
        }
    }
    ~Socket() { close(fd); }
    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;
};

void send_to_subscribers(std::vector<int>& clients, const void* data, std::size_t size) {
    clients.erase(std::remove_if(clients.begin(), clients.end(), [&](int fd) {
        if (send(fd, data, size, MSG_DONTWAIT | MSG_NOSIGNAL) == ssize_t(size)) return false;
        close(fd);
        return true;
    }), clients.end());
}

void accept_subscribers(int listener, std::vector<int>& clients) {
    while (true) {
        int fd = accept4(listener, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (fd < 0) {
            if (errno == EINTR) continue;
            return;
        }
        if (clients.size() >= 16) {
            close(fd);
            continue;
        }
        constexpr int bytes = 8192;
        setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &bytes, sizeof(bytes));
        clients.push_back(fd);
    }
}

template<std::size_t N>
void array_json(std::ostream& out, const std::array<float, N>& values) {
    out << '[';
    for (std::size_t i = 0; i < N; ++i) {
        if (i) out << ',';
        if (std::isfinite(values[i])) out << values[i]; else out << "null";
    }
    out << ']';
}

std::string metadata(const At32ImuStatus& s, int fd) {
    serial_icounter_struct serial{};
    const bool have_counters = ioctl(fd, TIOCGICOUNT, &serial) == 0;
    std::ostringstream out;
    out << "{\"baud\":" << s.config.baud << ",\"rate\":" << s.config.rate_hz
        << ",\"mask\":" << unsigned(s.config.mask) << ",\"flags\":" << s.flags
        << ",\"sensor_id\":" << s.sensor_id << ",\"sensor_phase\":" << s.sensor_phase
        << ",\"sensor_error\":" << s.sensor_error
        << ",\"cal_mode\":" << s.cal_mode << ",\"cal_state\":" << s.cal_state
        << ",\"poses\":" << s.poses << ",\"samples\":" << s.samples
        << ",\"stable\":" << s.stable << ",\"total_samples\":" << s.total_samples
        << ",\"cal_error\":" << s.cal_error << ",\"save_result\":" << s.save_result
        << ",\"missed\":" << s.missed << ",\"late\":" << s.late
        << ",\"no_data\":" << s.no_data << ",\"invalid\":" << s.invalid
        << ",\"dma_timeouts\":" << s.dma_timeouts << ",\"dma_errors\":" << s.dma_errors
        << ",\"overlaps\":" << s.overlaps << ",\"tx_dropped\":" << s.tx_dropped
        << ",\"tx_errors\":" << s.tx_errors << ",\"rx_errors\":" << s.rx_errors
        << ",\"crc_errors\":" << s.crc_errors << ",\"fit_rms\":";
    if (std::isfinite(s.fit_rms)) out << s.fit_rms; else out << "null";
    out << ",\"max_norm_error\":";
    if (std::isfinite(s.max_norm_error)) out << s.max_norm_error; else out << "null";
    if (have_counters)
        out << ",\"host_overruns\":" << serial.overrun
            << ",\"host_frame_errors\":" << serial.frame
            << ",\"host_buffer_overruns\":" << serial.buf_overrun;
    out << '}';
    return out.str();
}

std::string result_json(int result, bool changes_device = false) {
    if (result == 0) return R"({"ok":true})";
    if (result > 0) return "{\"ok\":false,\"error\":\"mcu\",\"result\":" + std::to_string(result) + "}";
    const char* error = errno == ETIMEDOUT ? "timeout" : errno == EPROTO ? "protocol" : "serial";
    return std::string("{\"ok\":false,\"error\":\"") + error + "\",\"uncertain\":" +
           (changes_device ? "true}" : "false}");
}

struct FlashResult {
    const char* stage;
    int result, host_errno;
};

class ImuService {
public:
    explicit ImuService(const char* device) : device_(device) {}
    void run();

private:
    void on_frame(const At32ImuState& state, const Byte* wire, std::size_t size);
    bool probe();
    void refresh();
    void publish();
    void control();
    void observe();
    std::string start_flash(const std::string& packet);
    void finish_flash();
    std::string execute(const std::string& command);

    const char* device_;
    At32Imu imu_;
    Socket state_socket_{SOCK_SEQPACKET, IMU_STATE_SOCK};
    Socket fast_socket_{SOCK_SEQPACKET, IMU_FAST_SOCK};
    Socket control_socket_{SOCK_DGRAM, IMU_CONTROL_SOCK};
    std::vector<int> regular_, fast_;
    At32ImuState sample_{};
    At32ImuStatus status_{};
    std::string metadata_ = "null";
    Clock::time_point last_frame_{}, next_scan_{}, next_query_{};
    bool online_ = false, scanning_ = false, confirmation_pending_ = false;
    unsigned flash_total_ = 0;
    std::atomic<unsigned> flash_written_{0};
    FlashResult flash_result_{"idle", 0, 0};
    // Destroy the future before any state used by its worker.
    std::future<FlashResult> flash_job_;
};

void ImuService::on_frame(const At32ImuState& state, const Byte* wire, std::size_t size) {
    if (scanning_ || !online_) return;
    const auto now = Clock::now();
    sample_ = state;
    last_frame_ = now;

    if (state.mask == 0 || fast_.empty()) return;
    // Packet: little-endian CLOCK_MONOTONIC ns, followed by the original AT32 frame.
    const auto ns = std::uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(
        now.time_since_epoch()).count());
    std::array<Byte, 8 + 265> packet;
    for (int i = 0; i < 8; ++i) packet[i] = Byte(ns >> (8 * i));
    std::memcpy(packet.data() + 8, wire, size);
    send_to_subscribers(fast_, packet.data(), size + 8);
}

bool ImuService::probe() {
    online_ = false;
    scanning_ = true;
    confirmation_pending_ = false;
    const bool found = imu_.native_handle() < 0 ? imu_.scan(status_, device_) : imu_.rescan(status_);
    scanning_ = false;
    online_ = found;
    sample_ = {};
    const auto now = Clock::now();
    last_frame_ = found ? now : Clock::time_point{};
    next_scan_ = now + 3s;
    next_query_ = now + 1s;
    metadata_ = found ? metadata(status_, imu_.native_handle()) : "null";
    return found;
}

void ImuService::refresh() {
    if (imu_.query(status_) == 0) metadata_ = metadata(status_, imu_.native_handle());
    const bool calibrating = status_.cal_state >= 1 && status_.cal_state <= 4;
    next_query_ = Clock::now() + (calibrating ? 500ms : 1000ms);
}

void ImuService::publish() {
    const auto age = last_frame_ == Clock::time_point{} ? -1 :
        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - last_frame_).count();
    std::ostringstream out;
    out << "{\"online\":" << (online_ ? "true" : "false")
        << ",\"pending\":" << (confirmation_pending_ ? "true" : "false")
        << ",\"valid\":" << (online_ && sample_.valid() && age >= 0 && age <= 200 ? "true" : "false")
        << ",\"age_ms\":" << age << ",\"seq\":" << sample_.seq << ",\"time_us\":" << sample_.time_us
        << ",\"flags\":" << unsigned(sample_.flags) << ",\"mask\":" << unsigned(sample_.mask)
        << ",\"status\":" << metadata_
        << ",\"flash\":{\"stage\":\"" << flash_result_.stage << "\",\"written\":" << flash_written_.load()
        << ",\"total\":" << flash_total_ << ",\"result\":" << flash_result_.result
        << ",\"errno\":" << flash_result_.host_errno << '}';
    if (sample_.mask & 1) { out << ",\"euler\":"; array_json(out, sample_.euler_deg); }
    if (sample_.mask & 2) { out << ",\"quaternion\":"; array_json(out, sample_.quaternion); }
    if (sample_.mask & 4) { out << ",\"raw\":"; array_json(out, sample_.raw); }
    if (sample_.mask & 8) { out << ",\"filtered\":"; array_json(out, sample_.filtered); }
    if (online_ && sample_.mask == 0) {
        out << ",\"boot_error\":" << sample_.boot_error << ",\"sensor_phase\":" << sample_.sensor_phase
            << ",\"sensor_error\":" << sample_.sensor_error;
    }
    out << '}';
    const auto json = out.str();
    send_to_subscribers(regular_, json.data(), json.size());
}

std::string ImuService::start_flash(const std::string& packet) {
    At32ImuFirmware image;
    const auto* bytes = reinterpret_cast<const Byte*>(packet.data() + 6);
    if (!at32_package(bytes, packet.size() - 6, image)) return R"({"ok":false,"error":"package"})";
    if (imu_.native_handle() < 0 && !imu_.open(device_, 115200)) return result_json(-1);

    const unsigned preferred = status_.config.baud ? status_.config.baud : 2000000;
    std::vector<Byte> payload(bytes + 12, bytes + 12 + image.size);
    imu_.observe_frames(nullptr, nullptr);
    online_ = false;
    confirmation_pending_ = false;
    metadata_ = "null";
    sample_ = {};
    last_frame_ = {};
    flash_total_ = image.size;
    flash_written_ = 0;
    flash_result_ = {"flashing", 0, 0};
    flash_job_ = std::async(std::launch::async, [this, image, preferred, payload = std::move(payload)] {
        const char* stage;
        const int rc = at32_flash(imu_, preferred, image, payload.data(), stage, [](void* context, unsigned written) {
            static_cast<ImuService*>(context)->flash_written_ = written;
        }, this);
        return FlashResult{stage, rc, rc < 0 ? errno : 0};
    });
    return R"({"ok":true})";
}

void ImuService::finish_flash() {
    if (flash_job_.valid() && flash_job_.wait_for(0ms) == std::future_status::ready) {
        flash_result_ = flash_job_.get();
        observe();
        next_scan_ = Clock::now();
    }
}

std::string ImuService::execute(const std::string& command) {
    if (flash_job_.valid()) return R"({"ok":false,"error":"busy"})";
    if (command.compare(0, 6, "flash ") == 0) return start_flash(command);
    if (command == "scan") {
        if (!probe()) return result_json(-1);
        return "{\"ok\":true,\"status\":" + metadata_ + "}";
    }
    if (!online_) return R"({"ok":false,"error":"offline"})";

    if (command == "firmware") {
        At32ImuFirmware info;
        const int rc = imu_.firmware(info);
        if (rc) return result_json(rc);
        return "{\"ok\":true,\"size\":" + std::to_string(info.size) + ",\"crc32\":" + std::to_string(info.crc) + "}";
    }
    std::istringstream in(command);
    std::string op, extra;
    in >> op;
    if (command == "debug") {
        refresh();
        At32ImuDiagnostic d;
        const int result = imu_.diagnose(d);
        if (result != 0) return result_json(result);
        std::ostringstream out;
        out << "{\"ok\":true,\"status\":" << metadata_
            << ",\"diagnostic\":{\"boot_error\":" << d.boot_error
            << ",\"core_hz\":" << d.core_hz << ",\"drdy_edges\":" << d.drdy_edges
            << ",\"fallback_reads\":" << d.fallback_reads << ",\"last_status\":" << d.last_status
            << ",\"pb0_level\":" << d.pb0_level << ",\"sample_age_us\":" << d.sample_age_us
            << ",\"config_index\":" << d.config_index << "}}";
        return out.str();
    }
    if (command == "params") {
        At32ImuCalParams p;
        const int result = imu_.calibration(p);
        if (result != 0) return result_json(result);
        std::ostringstream out;
        out << "{\"ok\":true,\"flags\":" << p.flags << ",\"gyro_bias_dps\":";
        array_json(out, p.gyro_bias_dps);
        out << ",\"accel_bias_g\":";
        array_json(out, p.accel_bias_g);
        out << ",\"matrix\":";
        array_json(out, p.matrix);
        out << '}';
        return out.str();
    }
    if (op == "set") {
        unsigned baud, rate, mask;
        if (in >> baud >> rate >> mask && !(in >> extra) && rate <= 65535 && mask >= 1 && mask <= 15) {
            const int result = imu_.configure({baud, std::uint16_t(rate), Byte(mask)});
            const auto reply = result_json(result, true);
            if (result < 0) {
                online_ = false;
                confirmation_pending_ = true;
                sample_ = {};
                metadata_ = "null";
            } else if (result == 0) {
                // Invalidate the previous mask and pose until a frame from the new settings arrives.
                sample_ = {};
                refresh();
                return "{\"ok\":true,\"status\":" + metadata_ + "}";
            }
            return reply;
        }
    }
    if (op == "cal") {
        unsigned action;
        if (in >> action && !(in >> extra) && action >= 1 && action <= 5) {
            const int result = imu_.calibrate(At32ImuCalAction(action));
            const auto reply = result_json(result, true);
            if (result == 0) refresh();
            return reply;
        }
    }
    if (command == "save") {
        const int result = imu_.save();
        const auto reply = result_json(result, true);
        if (result == 0) {
            sample_ = {};
            refresh();
        }
        return reply;
    }
    return R"({"ok":false,"error":"arguments"})";
}

void ImuService::control() {
    char request[6 + at32_package_limit];
    sockaddr_un peer{};
    socklen_t peer_length = sizeof(peer);
    const auto size = recvfrom(control_socket_.fd, request, sizeof(request), MSG_DONTWAIT | MSG_TRUNC,
                               reinterpret_cast<sockaddr*>(&peer), &peer_length);
    if (size <= 0 || peer_length <= offsetof(sockaddr_un, sun_path)) return;

    const auto reply = size <= ssize_t(sizeof(request)) ? execute({request, std::size_t(size)}) :
        R"({"ok":false,"error":"arguments"})";
    sendto(control_socket_.fd, reply.data(), reply.size(), MSG_DONTWAIT | MSG_NOSIGNAL,
           reinterpret_cast<const sockaddr*>(&peer), peer_length);
    // Only one command that arrived during this turn may execute.
    while (true) {
        peer_length = sizeof(peer);
        const auto pending = recvfrom(control_socket_.fd, request, sizeof(request), MSG_DONTWAIT,
                                      reinterpret_cast<sockaddr*>(&peer), &peer_length);
        if (pending < 0) break;
        constexpr char busy[] = R"({"ok":false,"error":"busy"})";
        sendto(control_socket_.fd, busy, sizeof(busy) - 1, MSG_DONTWAIT | MSG_NOSIGNAL,
               reinterpret_cast<const sockaddr*>(&peer), peer_length);
    }
}

void ImuService::observe() {
    imu_.observe_frames([](void* context, const At32ImuState& state, const Byte* data, std::size_t size) {
        static_cast<ImuService*>(context)->on_frame(state, data, size);
    }, this);
}
void ImuService::run() {
    observe();
    auto next_cycle = Clock::now();
    std::vector<pollfd> fds;
    fds.reserve(36);
    const auto idle = [&] { return online_ && regular_.empty() && fast_.empty() && !flash_job_.valid(); };
    std::uint32_t idle_rx = 0;
    bool have_idle_rx = false;
    auto next_discard = Clock::time_point{};

    while (true) {
        finish_flash();
        const bool was_idle = idle();
        fds.assign({
            {state_socket_.fd, POLLIN, 0}, {fast_socket_.fd, POLLIN, 0},
            {control_socket_.fd, POLLIN, 0},
            {fast_.empty() || flash_job_.valid() ? -1 : imu_.native_handle(), POLLIN, 0}
        });
        for (int fd : regular_) fds.push_back({fd, POLLIN, 0});
        for (int fd : fast_) fds.push_back({fd, POLLIN, 0});
        const auto deadline = was_idle && have_idle_rx ? std::min(next_cycle, next_discard) : next_cycle;
        const auto delay = std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now()).count();
        const int ready = poll(fds.data(), fds.size(), delay > 0 ? int(delay) : 0);
        if (ready < 0) {
            if (errno == EINTR) continue;
            throw std::runtime_error(std::strerror(errno));
        }

        auto remove_closed = [&](std::vector<int>& clients, std::size_t start) {
            std::size_t i = start;
            clients.erase(std::remove_if(clients.begin(), clients.end(), [&](int fd) {
                if (!fds[i++].revents) return false;
                close(fd);
                return true;
            }), clients.end());
        };
        const auto fast_start = 4 + regular_.size();
        remove_closed(regular_, 4);
        remove_closed(fast_, fast_start);
        if (fds[0].revents & POLLIN) accept_subscribers(state_socket_.fd, regular_);
        if (fds[1].revents & POLLIN) accept_subscribers(fast_socket_.fd, fast_);
        const bool resumed = was_idle && (!regular_.empty() || !fast_.empty());
        const bool control_ready = fds[2].revents & POLLIN;
        if (!was_idle || resumed || control_ready) have_idle_rx = false;
        if (resumed) sample_ = {};
        if (was_idle && (resumed || control_ready)) next_cycle = Clock::now();
        // Clear idle UART backlog before delivering fresh poses or waiting for a control reply.
        if (was_idle && (resumed || control_ready) && !imu_.discard_input()) {
            imu_.close();
            online_ = false;
            next_scan_ = Clock::now() + 1s;
        }
        if (control_ready) control();

        auto now = Clock::now();
        if (online_ && imu_.native_handle() >= 0 && (now >= next_cycle || fds[3].revents)) {
            if (const auto received = idle() ? imu_.received_bytes() : std::nullopt; received) {
                if (!have_idle_rx) next_discard = now;
                if (have_idle_rx && *received != idle_rx) last_frame_ = now;
                idle_rx = *received;
                have_idle_rx = true;
            } else {
                At32ImuState ignored;
                const bool ok = imu_.read(ignored, 0) || errno == ETIMEDOUT;
                if (!ok || (idle() && !imu_.discard_input())) {
                    imu_.close();
                    online_ = false;
                    next_scan_ = now + 1s;
                }
            }
        }
        if (idle() && have_idle_rx && now >= next_discard) {
            // A full 92-byte pose at 1 kHz fills N_TTY in 45 ms. Leave half the
            // buffer for scheduling jitter so flush_to_ldisc never spins on a full queue.
            const auto rate = std::max<unsigned>(status_.config.rate_hz, 1);
            next_discard = now + std::min(150ms, std::chrono::milliseconds(20000 / rate));
            if (!imu_.discard_input()) {
                imu_.close();
                online_ = false;
                next_scan_ = now + 1s;
            }
        }
        if (online_ && now - last_frame_ > 2500ms) {
            online_ = false;
            sample_ = {};
            metadata_ = "null";
        }
        if (!flash_job_.valid() && !online_ && !confirmation_pending_ && now >= next_scan_) probe();
        if (online_ && !regular_.empty() && now >= next_query_) refresh();
        now = Clock::now();
        if (now >= next_cycle) {
            if (!regular_.empty()) publish();
            const auto period = idle() ? 150ms : 10ms;
            next_cycle += period;
            if (next_cycle <= now) next_cycle = now + period;
        }
    }
}
} // namespace

int main(int argc, char** argv) {
    if (argc > 2) { std::cerr << "usage: at32-imud [serial-device]\n"; return 2; }
    try {
        ImuService service(argc == 2 ? argv[1] : "/dev/ttyS3");
        service.run();
    } catch (const std::exception& error) {
        std::cerr << "at32-imud: " << error.what() << '\n';
        return 1;
    }
}
