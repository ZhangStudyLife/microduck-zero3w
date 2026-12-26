#include <microduck/ipc/paths.hpp>
#include <microduck/ipc/unix_address.hpp>
#include <microduck/at32_imu.hpp>

#include <algorithm>
#include <array>
#include "device.hpp"
#include <csignal>
#include <atomic>
#include <future>
#include <sys/mman.h>
#include <cstdio>
#include <cstdlib>
#include <system_error>

#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <linux/serial.h>
#include <fcntl.h>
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
using namespace microduck::bridge;
using namespace microduck::bridge::wire;
using namespace std::chrono_literals;
using Byte = std::uint8_t;

struct Socket {
    int fd;
    explicit Socket(int type, const std::string& name) {
        const char* path = name.c_str();
        sockaddr_un address{};
        if (!unix_address(address, path))
            throw std::runtime_error(std::strerror(errno));
        fd = socket(AF_UNIX, type | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        if (fd < 0)
            throw std::runtime_error(std::strerror(errno));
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
    clients.erase(std::remove_if(clients.begin(), clients.end(),
                                 [&](int fd) {
                                     if (send(fd, data, size, MSG_DONTWAIT | MSG_NOSIGNAL) == ssize_t(size))
                                         return false;
                                     close(fd);
                                     return true;
                                 }),
                  clients.end());
}

void accept_subscribers(int listener, std::vector<int>& clients) {
    while (true) {
        int fd = accept4(listener, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (fd < 0) {
            if (errno == EINTR)
                continue;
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

template <std::size_t N> void array_json(std::ostream& out, const std::array<float, N>& values) {
    out << '[';
    for (std::size_t i = 0; i < N; ++i) {
        if (i)
            out << ',';
        if (std::isfinite(values[i]))
            out << values[i];
        else
            out << "null";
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
        << ",\"sensor_error\":" << s.sensor_error << ",\"cal_mode\":" << s.cal_mode
        << ",\"cal_state\":" << s.cal_state << ",\"poses\":" << s.poses << ",\"samples\":" << s.samples
        << ",\"stable\":" << s.stable << ",\"total_samples\":" << s.total_samples
        << ",\"cal_error\":" << s.cal_error << ",\"save_result\":" << s.save_result
        << ",\"missed\":" << s.missed << ",\"late\":" << s.late << ",\"no_data\":" << s.no_data
        << ",\"invalid\":" << s.invalid << ",\"dma_timeouts\":" << s.dma_timeouts
        << ",\"dma_errors\":" << s.dma_errors << ",\"overlaps\":" << s.overlaps
        << ",\"tx_dropped\":" << s.tx_dropped << ",\"tx_errors\":" << s.tx_errors
        << ",\"rx_errors\":" << s.rx_errors << ",\"crc_errors\":" << s.crc_errors << ",\"fit_rms\":";
    if (std::isfinite(s.fit_rms))
        out << s.fit_rms;
    else
        out << "null";
    out << ",\"max_norm_error\":";
    if (std::isfinite(s.max_norm_error))
        out << s.max_norm_error;
    else
        out << "null";
    if (have_counters)
        out << ",\"host_overruns\":" << serial.overrun << ",\"host_frame_errors\":" << serial.frame
            << ",\"host_buffer_overruns\":" << serial.buf_overrun;
    out << '}';
    return out.str();
}

volatile std::sig_atomic_t running = 1;
void quit(int) {
    running = 0;
}

std::string endpoint(const char* file) {
    const auto* dir = std::getenv("RUNTIME_DIRECTORY");
    return dir && *dir
               ? std::string(dir) + "/" + std::string(file).substr(std::string(file).find_last_of('/') + 1)
               : file;
}
class ImuService {
    Device dev_;
    const bool board_uart_;
    Time last_input_{}, next_notice_{};
    void activity(bool motor);
    Socket state_socket_{SOCK_SEQPACKET, endpoint(IMU_STATE_SOCK)};
    Socket fast_socket_{SOCK_SEQPACKET, endpoint(IMU_FAST_SOCK)};
    Socket control_socket_{SOCK_DGRAM, endpoint(IMU_CONTROL_SOCK)};
    Socket bridge_socket_{SOCK_SEQPACKET, endpoint(BRIDGE_SOCK)};
    std::vector<int> regular_, fast_, clients_;
    int owner_ = -1;
    Time last_frame_{}, next_scan_{}, next_query_{}, next_publish_{};
    At32ImuState sample_{};
    bool online_ = false;
    std::string metadata_ = "null";
    struct Upload {
        const char* stage = "idle";
        uint32_t written = 0, total = 0;
        int result = 0, error = 0;
    } upload_;
    int updater_ = -1;
    uint32_t update_seq_ = 0;
    std::atomic<uint32_t> written_{}, total_{};
    std::future<Identity> job_;
    void start_upload(Package, int, uint32_t, unsigned);
    void progress();

    void on_frame(const Frame&, const Imu&);
    void ensure();
    void refresh();
    void publish();
    void dispatch(int fd, const Request& request, Response& response, int image);
    void control();
    std::string execute(const std::string& command);
    void disconnected(int fd);
    void failed();

  public:
    explicit ImuService(const char* path) : dev_(path), board_uart_(std::strcmp(path, BRIDGE_TTY) == 0) {
        dev_.on_sample = [this](const Frame& f, const Imu& s) { on_frame(f, s); };
        for (auto* v : {&regular_, &fast_, &clients_})
            v->reserve(16);
    }
    void run();
};

// Send at most four one-byte notices per second. Neither a missing BSP
// nor a full pipe can block a motor command. A single read leaves the CPU idle.
void ImuService::activity(bool motor) {
    if (!board_uart_)
        return;
    const auto now = Clock::now();
    const bool busy = motor || now - last_input_ <= 40ms;
    last_input_ = now;
    if (!busy || now < next_notice_)
        return;
    next_notice_ = now + 250ms;
    const int fd = open(BRIDGE_ACTIVITY_FIFO, O_WRONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0)
        return;
    const auto sent = write(fd, "1", 1);
    (void)sent;
    close(fd);
}

void ImuService::on_frame(const Frame& frame, const Imu& v) {
    At32ImuState state{};
    state.seq = frame.seq();
    state.flags = v.flags;
    state.mask = 10;
    state.time_us = v.time_us;
    state.quaternion = v.quaternion;
    for (unsigned i = 0; i < 3; i++) {
        state.filtered[i] = v.gyro_rad_s[i] * float(360 / tau);
        state.filtered[i + 3] = v.accel_g[i];
    }
    auto now = Clock::now();
    sample_ = state;
    last_frame_ = now;
    if (fast_.empty())
        return;
    activity(false);
    std::array<Byte, 64> bytes{};
    const auto stamp = std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count();
    std::memcpy(bytes.data(), &stamp, 8);
    std::memcpy(bytes.data() + 8, frame.raw.data(), 56);
    send_to_subscribers(fast_, bytes.data(), bytes.size());
}
void ImuService::ensure() {
    if (online_)
        return;
    dev_.connect();
    auto id = dev_.discover();
    if ((id.protocol >> 16) != 1 || (id.protocol & 65535) < 3)
        throw std::runtime_error("MDB1 protocol 1.3 required");
    online_ = true;
    next_query_ = Clock::now();
}
void ImuService::failed() {
    online_ = false;
    sample_ = {};
    metadata_ = "null";
    last_frame_ = {};
    owner_ = -1;
    dev_.close_port();
    next_scan_ = Clock::now() + 500ms;
}
void ImuService::refresh() {
    auto f = dev_.information(1);
    const auto* p = f.data() + 2;
    const auto word = [p](std::size_t i) { return u32(p + 4 * i); };
    At32ImuStatus v{};
    v.config = {word(1), uint16_t(word(2)), Byte(word(3))};
    static_assert(offsetof(At32ImuStatus, max_norm_error) - offsetof(At32ImuStatus, flags) == 112);
    std::memcpy(reinterpret_cast<uint8_t*>(&v) + offsetof(At32ImuStatus, flags), p + 16, 116);
    metadata_ = metadata(v, dev_.fd());
    next_query_ = Clock::now() + 1s;
}
void ImuService::publish() {
    if (regular_.empty())
        return;
    auto age =
        last_frame_ == Time{}
            ? -1
            : std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - last_frame_).count();
    std::ostringstream out;
    out << "{\"online\":" << (online_ ? "true" : "false") << ",\"pending\":false,\"valid\":"
        << (online_ && sample_.valid() && age >= 0 && age <= 100 ? "true" : "false") << ",\"age_ms\":" << age
        << ",\"seq\":" << sample_.seq << ",\"time_us\":" << sample_.time_us
        << ",\"flags\":" << unsigned(sample_.flags) << ",\"mask\":" << unsigned(sample_.mask)
        << ",\"status\":" << metadata_ << ",\"flash\":{\"stage\":\"" << upload_.stage
        << "\",\"written\":" << upload_.written << ",\"total\":" << upload_.total
        << ",\"result\":" << upload_.result << ",\"errno\":" << upload_.error << "}";
    if (sample_.mask == 10) {
        out << ",\"quaternion\":";
        array_json(out, sample_.quaternion);
        out << ",\"filtered\":";
        array_json(out, sample_.filtered);
    }
    out << '}';
    auto s = out.str();
    send_to_subscribers(regular_, s.data(), s.size());
}
void ImuService::disconnected(int fd) {
    if (fd == updater_)
        updater_ = -1;
    if (fd == owner_) {
        owner_ = -1;
        try {
            dev_.stop();
        } catch (const std::exception&) {
            failed();
        }
    }
    close(fd);
}
void ImuService::start_upload(Package pkg, int client, uint32_t serial, unsigned options) {
    require(owner_ < 0 && !job_.valid() && options <= 3, "stop motors before update");
    if (!(options & 1)) {
        ensure();
        auto current = dev_.hello();
        require(current.confirmed && !current.powered(), "need idle confirmed application");
    }
    online_ = false;
    sample_ = {};
    last_frame_ = {};
    metadata_ = "null";
    written_ = total_ = 0;
    upload_ = {"flashing", 0, 0, 0};
    updater_ = client;
    update_seq_ = serial;
    publish();
    // The update worker exclusively owns Device until get(). The socket loop
    // remains responsive and explicitly rejects commands during maintenance.
    dev_.on_sample = {};
    job_ = std::async(std::launch::async, [this, pkg = std::move(pkg), options] {
        return dev_.upgrade(pkg, options & 1, options & 2, [this](uint32_t done, uint32_t total) {
            total_ = total;
            written_ = done;
        });
    });
}
void ImuService::progress() {
    if (!job_.valid())
        return;
    const auto done = written_.load(), total = total_.load();
    Response reply{};
    reply.serial = update_seq_;
    if (done != upload_.written || total != upload_.total) {
        upload_.written = done;
        upload_.total = total;
        reply.progress = 1;
        reply.written = done;
        reply.total = total;
        if (updater_ >= 0)
            send(updater_, &reply, sizeof(reply), MSG_NOSIGNAL | MSG_DONTWAIT);
        publish();
    }
    if (job_.wait_for(0ms) != std::future_status::ready)
        return;
    reply.progress = 0;
    try {
        reply.identity = job_.get();
        upload_.stage = "verified";
        online_ = true;
        next_query_ = Clock::now();
    } catch (const std::exception& e) {
        const auto* error = dynamic_cast<const std::system_error*>(&e);
        reply.error = error ? error->code().value() : EPROTO;
        std::snprintf(reply.explanation, sizeof(reply.explanation), "%s", e.what());
        upload_.stage = "verify";
        upload_.result = -1;
        upload_.error = reply.error;
        failed();
    }
    dev_.on_sample = [this](const Frame& f, const Imu& s) { on_frame(f, s); };
    if (updater_ >= 0)
        send(updater_, &reply, sizeof(reply), MSG_NOSIGNAL | MSG_DONTWAIT);
    updater_ = -1;
    publish();
}
void ImuService::dispatch(int fd, const Request& r, Response& resp, int image) {
    const auto arg = r.value;
    if (job_.valid())
        throw std::system_error(EBUSY, std::generic_category(), "upgrade in progress");
    if (ns() > r.deadline_ns)
        throw std::system_error(ETIMEDOUT, std::generic_category(), "expired request");
    if (r.op == Upgrade) {
        start_upload(read_package(image), fd, r.serial, arg);
        return;
    }
    ensure();
    if (ns() > r.deadline_ns)
        throw std::system_error(ETIMEDOUT, std::generic_category(), "expired request");
    switch (r.op) {
    case Version:
        resp.identity = dev_.version();
        break;
    case Read:
        resp.report = dev_.status();
        break;
    case Latest:
        resp.group.imu = dev_.latest();
        activity(false);
        break;
    case Parameters:
        resp.parameters = dev_.calibration();
        break;
    case Motors:
        resp.group = dev_.motors();
        break;
    case Stop:
        owner_ = -1;
        dev_.stop();
        break;
    case Begin:
        if (owner_ >= 0)
            throw std::system_error(EBUSY, std::generic_category(), "another drive session is active");
        dev_.begin(arg);
        owner_ = fd;
        break;
    case First:
        require(fd == owner_, "not drive owner");
        resp.group = dev_.first();
        activity(true);
        break;
    case Drive:
        require(fd == owner_, "not drive owner");
        require(arg <= 1, "invalid drive format");
        resp.group = dev_.drive(r.targets.data(), r.count, arg != 0);
        activity(true);
        break;
    case Baud:
        require(owner_ < 0, "drive session active");
        resp.identity = dev_.baud(arg);
        next_query_ = {};
        break;
    case Control: {
        const unsigned op = arg >> 8, n = arg & 255;
        require(op == 0 || op == 1 || op == 2 || op == 4 || op == 5 || op == 6 || op == 8 || op == 9 ||
                    op == 11,
                "invalid operation");
        require(owner_ < 0 || op == 0 || op == 4 || (op == 6 && !n), "drive session active");
        require(op != 6 || !n, "use a leased begin session for zero torque");
        if (op == 6 && !n)
            owner_ = -1;
        resp.report.status = dev_.control(op, n);
        if (op == 2) {
            failed();
            next_scan_ = Clock::now() + 350ms;
        } else if (op != 0)
            next_query_ = {};
        break;
    }
    default:
        throw std::runtime_error("unknown bridge request");
    }
}

std::string ImuService::execute(const std::string& command) {
    if (job_.valid() || owner_ >= 0)
        return R"({"ok":false,"error":"busy"})";
    ensure();
    if (command.rfind("flash ", 0) == 0) {
        const int fd = memfd_create("bridge-http", MFD_CLOEXEC);
        if (fd < 0)
            throw std::system_error(errno, std::generic_category(), "staging");
        Package pkg;
        try {
            require(write(fd, command.data() + 6, command.size() - 6) == ssize_t(command.size() - 6),
                    "staging");
            pkg = read_package(fd);
        } catch (const std::exception&) {
            close(fd);
            return R"({"ok":false,"error":"package"})";
        }
        close(fd);
        start_upload(std::move(pkg), -1, 0, 0);
        return R"({"ok":true})";
    }
    if (command == "firmware") {
        auto v = dev_.version();
        std::ostringstream out;
        out << "{\"ok\":true,\"board\":\"MDB1\",\"version\":\"" << (v.firmware >> 16) << '.'
            << ((v.firmware >> 8) & 255) << '.' << (v.firmware & 255) << "\",\"size\":" << v.size
            << ",\"crc32\":" << v.crc32 << ",\"revision\":" << v.revision << ",\"slot\":\""
            << (v.slot == a ? "A" : "B") << "\",\"generation\":" << v.generation
            << ",\"confirmed\":" << (v.confirmed ? "true" : "false") << '}';
        return out.str();
    }
    if (command == "debug") {
        refresh();
        auto f = dev_.information(8);
        auto word = [&](std::size_t i) { return u32(f.data() + 2 + 4 * i); };
        std::ostringstream out;
        out << "{\"ok\":true,\"status\":" << metadata_ << ",\"diagnostic\":{\"boot_error\":" << word(1)
            << ",\"core_hz\":" << word(2) << ",\"drdy_edges\":" << word(6)
            << ",\"fallback_reads\":" << word(7) << ",\"last_status\":" << word(8)
            << ",\"pb0_level\":" << word(9) << ",\"sample_age_us\":" << word(10)
            << ",\"config_index\":" << word(12) << "}}";
        return out.str();
    }
    if (command == "params") {
        auto p = dev_.calibration();
        std::ostringstream out;
        out << "{\"ok\":true,\"flags\":" << p.flags << ",\"gyro_bias_dps\":";
        array_json(out, p.gyro_dps);
        out << ",\"accel_bias_g\":";
        array_json(out, p.accel_g);
        out << ",\"matrix\":";
        array_json(out, p.matrix);
        out << '}';
        return out.str();
    }
    std::istringstream in(command);
    std::string op, extra;
    unsigned x, y, z;
    in >> op;
    if (command == "save")
        dev_.control(8);
    else if (op == "cal" && in >> x && !(in >> extra) && x > 0 && x <= 5) {
        constexpr Byte actions[] = {0, 5, 1, 2, 3, 4};
        dev_.control(5, actions[x]);
    } else if (op == "set" && in >> x >> y >> z && !(in >> extra) && (y == 50 || y == 100) && z == 10) {
        if (x != dev_.rate())
            dev_.baud(x);
        dev_.control(1, y);
        sample_ = {};
    } else if (command != "scan" && command != "status")
        return R"({"ok":false,"error":"arguments"})";
    refresh();
    return "{\"ok\":true,\"status\":" + metadata_ + "}";
}
void ImuService::control() {
    char request[6 + package_limit];
    sockaddr_un peer{};
    socklen_t len = sizeof(peer);
    auto n = recvfrom(control_socket_.fd, request, sizeof(request), MSG_DONTWAIT | MSG_TRUNC,
                      reinterpret_cast<sockaddr*>(&peer), &len);
    if (n <= 0 || len <= offsetof(sockaddr_un, sun_path))
        return;
    std::string reply = R"({"ok":false,"error":"arguments"})";
    try {
        if (n <= ssize_t(sizeof(request)))
            reply = execute({request, std::size_t(n)});
    } catch (const std::system_error&) {
        failed();
        reply = R"({"ok":false,"error":"offline"})";
    } catch (const std::exception&) {
        reply = R"({"ok":false,"error":"command rejected"})";
    }
    sendto(control_socket_.fd, reply.data(), reply.size(), MSG_DONTWAIT | MSG_NOSIGNAL,
           reinterpret_cast<const sockaddr*>(&peer), len);
}

void ImuService::run() {
    Time last_active = Clock::now();
    while (running || job_.valid()) {
        progress();
        const bool updating = job_.valid();
        // A serial read may end with a complete second frame after the RPC reply.
        // No new POLLIN edge is guaranteed when those bytes are in userspace.
        if (!updating && online_ && dev_.buffered()) {
            try {
                dev_.drain();
            } catch (const std::exception&) {
                failed();
            }
        }
        const bool listening = !regular_.empty() || !fast_.empty();
        auto now = Clock::now();
        if (updating || listening || !clients_.empty())
            last_active = now;
        else if (dev_.fd() >= 0 && now - last_active > 1s)
            failed();
        if (!updating && listening && owner_ < 0 && now >= next_scan_ && now >= next_query_) {
            try {
                ensure();
                refresh();
            } catch (const std::exception&) {
                failed();
            }
        }
        if (!regular_.empty() && now >= next_publish_) {
            publish();
            auto interval = online_ ? 10ms : 50ms;
            next_publish_ += interval;
            if (next_publish_ <= now)
                next_publish_ = now + interval;
        }
        // Only the RPC list is indexed by poll. UART callbacks can remove slow subscribers.
        std::array<pollfd, 21> fds{{{updating ? -1 : dev_.fd(), POLLIN, 0},
                                    {state_socket_.fd, POLLIN, 0},
                                    {fast_socket_.fd, POLLIN, 0},
                                    {control_socket_.fd, POLLIN, 0},
                                    {bridge_socket_.fd, POLLIN, 0}}};
        const auto count = clients_.size();
        for (std::size_t i = 0; i < count; i++)
            fds[5 + i] = {clients_[i], POLLIN, 0};
        int rc = poll(fds.data(), 5 + count,
                      updating                             ? 25
                      : !regular_.empty()                  ? 10
                      : (!fast_.empty() || dev_.fd() >= 0) ? 200
                                                           : -1);
        if (rc < 0) {
            if (errno == EINTR)
                continue;
            throw std::system_error(errno, std::generic_category(), "poll");
        }
        if (fds[0].revents) {
            try {
                if (fds[0].revents & (POLLHUP | POLLERR | POLLNVAL))
                    throw std::runtime_error("port lost");
                dev_.drain();
            } catch (const std::exception&) {
                failed();
            }
        }
        for (std::size_t pos = count; pos; --pos) {
            const auto i = pos - 1;
            auto fd = clients_[i];
            auto ready = fds[i + 5].revents;
            if (!ready)
                continue;
            bool alive = (ready & POLLIN) && !(ready & (POLLERR | POLLHUP | POLLNVAL));
            if (alive) {
                Request req{};
                Response resp{};
                int image = -1;
                try {
                    image = receive_request(fd, req);
                } catch (const std::exception&) {
                    alive = false;
                }
                if (alive) {
                    resp.serial = req.serial;
                    resp.received_ns = ns();
                    try {
                        dispatch(fd, req, resp, image);
                    } catch (const std::exception& e) {
                        const auto* err = dynamic_cast<const std::system_error*>(&e);
                        resp.error = err ? err->code().value() : EPROTO;
                        std::snprintf(resp.explanation, sizeof(resp.explanation), "%s", e.what());
                        if (fd == owner_ && req.op == Drive) {
                            owner_ = -1;
                            try {
                                dev_.stop();
                            } catch (const std::exception&) {
                                failed();
                            }
                        } else if (err && err->code().value() != EBUSY && owner_ < 0 && !job_.valid())
                            failed();
                    }
                    if (image >= 0)
                        close(image);
                    if (req.op == Upgrade && !resp.error)
                        continue;
                    resp.sent_ns = ns();
                    const auto bytes = response_size(req.op, resp);
                    alive = send(fd, &resp, bytes, MSG_DONTWAIT | MSG_NOSIGNAL) == ssize_t(bytes);
                }
            }
            if (!alive) {
                disconnected(fd);
                clients_.erase(clients_.begin() + i);
            }
        }
        if (fds[1].revents & POLLIN) {
            if (!listening) {
                sample_ = {};
                last_frame_ = {};
            }
            accept_subscribers(state_socket_.fd, regular_);
            next_publish_ = {};
        }
        if (fds[2].revents & POLLIN)
            accept_subscribers(fast_socket_.fd, fast_);
        if (fds[3].revents & POLLIN)
            control();
        if (fds[4].revents & POLLIN)
            accept_subscribers(bridge_socket_.fd, clients_);
    }
    for (auto fd : clients_)
        disconnected(fd);
    for (auto fd : regular_)
        close(fd);
    for (auto fd : fast_)
        close(fd);
}
} // namespace
int main(int argc, char** argv) {
    if (argc > 2) {
        std::cerr << "usage: at32-imud [serial-device]\n";
        return 2;
    }
    std::signal(SIGPIPE, SIG_IGN);
    std::signal(SIGINT, quit);
    std::signal(SIGTERM, quit);
    try {
        ImuService(argc == 2 ? argv[1] : BRIDGE_TTY).run();
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
    return 0;
}
