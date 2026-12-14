#include "tof_service_logic.hpp"
#include <microduck/ipc/paths.hpp>
#include <microduck/ipc/unix_address.hpp>

#include <algorithm>
#include <array>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <limits>
#include <poll.h>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>
#include <fcntl.h>
#include <sys/eventfd.h>
#include <sys/signalfd.h>
#include <sys/stat.h>
#include <sys/timerfd.h>
#include <unistd.h>

namespace {
using namespace microduck::tof;
using Clock = TofPollScheduler::Clock;
namespace fs = std::filesystem;
constexpr size_t max_clients = 32;
constexpr int state_send_buffer = 8192;

class Fd {
public:
    explicit Fd(int fd) : fd_(fd) {
        if (fd < 0) throw std::system_error(errno, std::generic_category());
    }
    ~Fd() { close(fd_); }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    int get() const { return fd_; }
private:
    int fd_;
};

class Endpoint {
public:
    Endpoint(const fs::path& directory, const char* path, int type)
        : path_(directory / fs::path(path).filename()), fd_(socket(AF_UNIX, type | SOCK_NONBLOCK | SOCK_CLOEXEC, 0)) {
        sockaddr_un address{};
        if (!unix_address(address, path_.string())) throw std::system_error(errno, std::generic_category());
        unlink(path_.c_str());
        if (bind(fd(), reinterpret_cast<sockaddr*>(&address), sizeof(address)) < 0) {
            throw std::system_error(errno, std::generic_category(), path_.string());
        }
        if (type == SOCK_SEQPACKET && listen(fd(), max_clients) < 0) {
            const int error = errno;
            unlink(path_.c_str());
            throw std::system_error(error, std::generic_category(), path_.string());
        }
        clients.reserve(max_clients);
    }

    ~Endpoint() {
        for (int client : clients) close(client);
        unlink(path_.c_str());
    }

    int fd() const { return fd_.get(); }

    bool accept_new() {
        bool added = false;
        for (size_t i = 0; i < max_clients; ++i) {
            const int client = accept4(fd(), nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
            if (client < 0) break;
            if (clients.size() == max_clients) {
                close(client);
                continue;
            }
            setsockopt(client, SOL_SOCKET, SO_SNDBUF, &state_send_buffer, sizeof(state_send_buffer));
            clients.push_back(client);
            added = true;
        }
        return added;
    }

    void remove(int client) {
        auto it = std::find(clients.begin(), clients.end(), client);
        if (it == clients.end()) return;
        close(*it);
        clients.erase(it);
    }

    void broadcast(const void* data, size_t size) {
        const auto expired = std::remove_if(clients.begin(), clients.end(), [&](int client) {
            if (send(client, data, size, MSG_DONTWAIT | MSG_NOSIGNAL) == static_cast<ssize_t>(size)) return false;
            close(client);
            return true;
        });
        clients.erase(expired, clients.end());
    }

private:
    fs::path path_;
    Fd fd_;

public:
    std::vector<int> clients;
};

enum class Job { Init, Configure, Sleep, Wake };

class Chip {
public:
    explicit Chip(bool mock) : mock_(mock), driver_(spi_) {}

    ProbeOutcome probe(const TofConfig& config) {
        if (mock_) return present_ ? ProbeOutcome::Ok : ProbeOutcome::Offline;
        const auto outcome = probe_with_fallback(
            config.spi_hz,
            [&](int hz) { return open_speed(config.device, hz); },
            [&] { return driver_.probe_alive(); });
        if (outcome == ProbeOutcome::Recovered) {
            logged_fallback_only_ = false;
            std::cerr << "tofd: SPI probe recovered via " << spi_probe_fallback_hz
                      << " Hz fallback; resuming " << config.spi_hz << " Hz\n";
        } else if (outcome == ProbeOutcome::FallbackOnly) {
            if (!logged_fallback_only_) {
                logged_fallback_only_ = true;
                std::cerr << "tofd: sensor responded at " << spi_probe_fallback_hz
                          << " Hz but failed at " << config.spi_hz << " Hz\n";
            }
        } else {
            logged_fallback_only_ = false;
        }
        return outcome;
    }

    bool change(Job job, const TofConfig& config, bool reconfigure) {
        if (mock_) {
            // Exercise in-flight status/control without making tests wait for a real firmware upload.
            if (job == Job::Init) std::this_thread::sleep_for(150ms);
            if (job == Job::Sleep) std::this_thread::sleep_for(100ms);
            if (!present_) return false;
            next_mock_frame_ = Clock::now() + Clock::duration(1s) / config.freq_hz;
            if (job == Job::Init) mock_stream_ = 0;
            return true;
        }
        switch (job) {
        case Job::Init:
            return open(config) && driver_.soft_stop_and_init() && driver_.apply_config(config) && driver_.start_ranging();
        case Job::Configure:
            return driver_.stop_ranging() && open(config) && driver_.apply_config(config) && driver_.start_ranging();
        case Job::Sleep:
            return driver_.stop_ranging() && driver_.set_power_mode(true);
        case Job::Wake:
            return open(config) && driver_.set_power_mode(false) &&
                   (!reconfigure || driver_.apply_config(config)) && driver_.start_ranging();
        }
        return false;
    }

    bool ready(bool& ready) {
        if (!mock_) return driver_.data_ready(ready);
        ready = Clock::now() >= next_mock_frame_;
        return present_;
    }

    bool read(TofFrame& frame, const TofConfig& config) {
        if (!mock_) return driver_.read_frame(frame);
        if (!present_) return false;
        const auto now = Clock::now();
        next_mock_frame_ += Clock::duration(1s) / config.freq_hz;
        frame = {};
        frame.timestamp_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count();
        frame.resolution = config.resolution;
        frame.stream_count = mock_stream_;
        mock_stream_ = (mock_stream_ + 1) % 255;
        frame.spi_read_us = 2180;
        for (int i = 0; i < frame.resolution; ++i) {
            frame.distance_mm[i] = 300 + i * 25 + mock_stream_ % 10;
            frame.target_status[i] = i % 15 ? 5 : 255;
            frame.signal_kcps[i] = 100 + i;
            frame.sigma_mm[i] = 2 + i % 8;
        }
        orient_and_summarize(frame, config);
        return true;
    }

    void mock_present(bool present) { present_ = present; }

    void disconnect() {
        spi_.close();
        speed_ = 0;
    }

    void shutdown() {
        if (!mock_ && spi_.is_open()) driver_.stop_ranging();
    }

private:
    bool open_speed(const std::string& device, int hz) {
        if (spi_.is_open() && speed_ == hz) return true;
        if (!spi_.open(device, hz)) {
            speed_ = 0;
            return false;
        }
        speed_ = hz;
        return true;
    }

    bool open(const TofConfig& config) { return open_speed(config.device, config.spi_hz); }

    bool mock_;
    bool present_ = true;
    bool logged_fallback_only_ = false;
    int speed_ = 0;
    Time next_mock_frame_{};
    uint8_t mock_stream_ = 0;
    LinuxSpidevTransport spi_;
    TofSensor driver_;
};

TofConfig load_config(const fs::path& path, const std::string& device) {
    TofConfig config;
    std::ifstream input(path);
    if (input) {
        std::string text;
        for (std::string line; std::getline(input, line);) {
            text += line.substr(0, line.find('#')) + '\n';
        }
        if (text.find_first_not_of(" \r\n\t") != text.npos && !TofSettings::apply(config, text, true)) {
            throw std::runtime_error("invalid configuration: " + path.string());
        }
    } else if (fs::exists(path)) {
        throw std::runtime_error("cannot read configuration: " + path.string());
    }
    if (!device.empty()) config.device = device;
    if (!TofSettings::valid(config)) throw std::runtime_error("invalid device path");
    return config;
}

bool save_config(const fs::path& path, const TofConfig& config) {
    const auto parent = path.has_parent_path() ? path.parent_path() : fs::path(".");
    const int directory = open(parent.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (directory < 0) return false;
    auto temporary = path.string() + ".tmp.XXXXXX";
    const auto data = TofSettings::serialize(config);
    const int fd = mkostemp(temporary.data(), O_CLOEXEC);
    bool saved = false;
    if (fd >= 0) {
        saved = fchmod(fd, 0640) == 0 &&
                write(fd, data.data(), data.size()) == static_cast<ssize_t>(data.size()) && fsync(fd) == 0;
        const bool closed = close(fd) == 0;
        saved = saved && closed && rename(temporary.c_str(), path.c_str()) == 0 && fsync(directory) == 0;
        if (!saved) unlink(temporary.c_str());
    }
    close(directory);
    return saved;
}

int signal_fd() {
    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGINT);
    sigaddset(&mask, SIGTERM);
    const int error = pthread_sigmask(SIG_BLOCK, &mask, nullptr);
    if (error) throw std::system_error(error, std::generic_category());
    return signalfd(-1, &mask, SFD_NONBLOCK | SFD_CLOEXEC);
}

void consume_counter(int fd) {
    uint64_t counter = 0;
    if (read(fd, &counter, sizeof(counter)) != sizeof(counter)) throw std::system_error(errno, std::generic_category());
}

void arm_timer(int fd, Time at) {
    itimerspec timer{};
    if (at != Time::max()) {
        const auto duration = at.time_since_epoch();
        const auto whole = std::chrono::duration_cast<std::chrono::seconds>(duration);
        timer.it_value.tv_sec = whole.count();
        timer.it_value.tv_nsec = std::chrono::duration_cast<std::chrono::nanoseconds>(duration - whole).count();
    }
    if (timerfd_settime(fd, TFD_TIMER_ABSTIME, &timer, nullptr) < 0) {
        throw std::system_error(errno, std::generic_category());
    }
}

class Service {
public:
    Service(const fs::path& directory, fs::path path, const std::string& device, bool mock)
        : config_(load_config(path, device)), config_path_(std::move(path)), mock_(mock),
          regular_(directory, TOF_STATE_SOCK, SOCK_SEQPACKET),
          fast_(directory, TOF_FAST_SOCK, SOCK_SEQPACKET),
          control_(directory, TOF_CONTROL_SOCK, SOCK_DGRAM),
          signal_(signal_fd()), timer_(timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC)),
          done_(eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC)), chip_(mock) {}

    ~Service() {
        if (job_.valid()) job_.wait();
        chip_.shutdown();
    }

    void run();

private:
    bool has_clients() const { return !regular_.clients.empty() || !fast_.clients.empty(); }
    void tick(Time now);
    void probe(Time now);
    void offline(Time now, std::string_view error, bool disconnected);
    void launch(Job operation);
    void finish(Time now);
    void publish(Time now);
    void clear_frame() {
        status_.valid = false;
        status_.frame = {};
        status_.fps = 0;
    }
    int64_t age(Time now) const {
        if (!status_.valid) return -1;
        const auto stamp = std::chrono::nanoseconds(status_.frame.timestamp_ns);
        return std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch() - stamp).count();
    }
    void serve_controls();
    std::string_view command(std::string_view message, Time now);

    TofConfig config_;
    fs::path config_path_;
    bool mock_;
    bool wake_after_sleep_ = false;
    Endpoint regular_, fast_, control_;
    Fd signal_, timer_, done_;
    Chip chip_;
    Status status_;
    StatusJson json_;
    TofPollScheduler scheduler_;
    Time due_ = Clock::now(), next_status_{}, idle_since_ = Clock::now();
    uint32_t seq_ = 0;
    uint8_t previous_stream_ = 255;
    unsigned absent_ = 0, read_errors_ = 0;
    Job operation_ = Job::Init;
    bool was_online_ = false;
    bool pending_config_ = false;
    std::future<bool> job_;
};

void Service::publish(Time now) {
    if (!regular_.clients.empty()) {
        const auto packet = json_.encode(status_, config_, age(now));
        regular_.broadcast(packet.data(), packet.size());
    }
    next_status_ = now + 1s;
}

void Service::offline(Time now, std::string_view error, bool disconnected) {
    if (disconnected) ++status_.disconnects;
    status_.state = TofState::Sleeping;
    status_.error = error;
    clear_frame();
    chip_.disconnect();
    due_ = now + probe_delay(status_.state, absent_);
    publish(now);
}

void Service::launch(Job operation) {
    was_online_ = online(status_.state);
    operation_ = operation;
    status_.state = TofState::Initializing;
    status_.error = "-";
    clear_frame();
    due_ = Time::max();
    const auto config = config_;
    const bool reconfigure = pending_config_;
    job_ = std::async(std::launch::async, [this, operation, config, reconfigure] {
        bool ok = false;
        try {
            ok = chip_.change(operation, config, reconfigure);
        } catch (const std::exception& error) {
            std::cerr << "tofd: " << error.what() << '\n';
        }
        const uint64_t notification = 1;
        while (write(done_.get(), &notification, sizeof(notification)) < 0 && errno == EINTR) {}
        return ok;
    });
    publish(Clock::now());
}

void Service::finish(Time now) {
    consume_counter(done_.get());
    const bool wake_after_sleep = std::exchange(wake_after_sleep_, false);
    if (!job_.get()) {
        ++status_.spi_errors;
        offline(now, "sensor operation failed", was_online_ && !probe_ok(chip_.probe(config_)));
        return;
    }
    if (operation_ == Job::Sleep) {
        status_.state = TofState::PowerSaved;
        due_ = now + probe_delay(status_.state, 0);
        if (wake_after_sleep && has_clients()) {
            launch(Job::Wake);
            return;
        }
    } else {
        if (operation_ == Job::Init) ++status_.reconnects;
        status_.state = TofState::Ranging;
        pending_config_ = false;
        previous_stream_ = 255;
        read_errors_ = 0;
        scheduler_.reset(config_, now);
        due_ = scheduler_.next();
    }
    idle_since_ = has_clients() ? Time{} : now;
    publish(now);
}

void Service::probe(Time now) {
    const auto outcome = chip_.probe(config_);
    const bool alive = probe_ok(outcome);
    const auto next = probe_state(status_.state, alive);
    if (!alive) {
        absent_ = std::min(5u, absent_ + 1);
        if (outcome == ProbeOutcome::FallbackOnly) ++status_.spi_errors;
        const std::string_view error = outcome == ProbeOutcome::FallbackOnly ? "spi speed probe failed" : "-";
        offline(now, error, online(status_.state));
    } else if (next == TofState::Initializing) {
        absent_ = 0;
        launch(Job::Init);
    } else {
        absent_ = 0;
        status_.state = next;
        status_.error = "-";
        due_ = now + probe_delay(next, 0);
        publish(now);
    }
}

void Service::tick(Time now) {
    if (status_.state != TofState::Ranging) {
        if (now >= due_) probe(now);
        return;
    }
    if (idle_due(config_, now, idle_since_)) {
        launch(Job::Sleep);
        return;
    }
    if (now < due_) return;
    if (scheduler_.expired(now)) {
        ++status_.spi_errors;
        probe(now);
        return;
    }
    bool ready = false;
    TofFrame frame{};
    const bool ok = chip_.ready(ready) && (!ready || chip_.read(frame, config_));
    const unsigned advance = ok && ready ? stream_advance(previous_stream_, frame.stream_count) : 0;
    if (advance) {
        read_errors_ = 0;
        previous_stream_ = frame.stream_count;
        frame.seq = (seq_ += advance);
        const Time observed{std::chrono::nanoseconds(frame.timestamp_ns)};
        scheduler_.observed(observed, advance);
        due_ = scheduler_.next();
        status_.valid = true;
        status_.frame = frame;
        status_.fps = scheduler_.fps();
        if (!fast_.clients.empty()) {
            const auto packet = TofBinaryPacket::encode(frame);
            fast_.broadcast(packet.bytes.data(), packet.bytes.size());
        }
        publish(Clock::now());
        return;
    }
    if (!ok || ready) {
        ++status_.spi_errors;
        if (++read_errors_ >= 2) {
            probe(now);
            return;
        }
    } else {
        read_errors_ = 0;
    }
    scheduler_.not_ready(now);
    due_ = scheduler_.next();
}

std::string_view Service::command(std::string_view message, Time now) {
    constexpr std::string_view arguments = R"({"ok":false,"error":"arguments"})";
    constexpr std::string_view offline_reply = R"({"ok":false,"error":"offline"})";
    const auto split = message.find(' ');
    const auto action = parse_command(message.substr(0, split), mock_);
    if (action != Command::Set && split != message.npos) return arguments;
    if (action == Command::Status) return json_.encode(status_, config_, age(now), true);
    if (action == Command::Invalid) return arguments;
    if (job_.valid()) return R"({"ok":false,"error":"busy"})";

    switch (action) {
    case Command::Set:
        if (split == message.npos || !TofSettings::apply(config_, message.substr(split + 1))) return arguments;
        if (status_.state == TofState::Ranging) launch(Job::Configure);
        if (status_.state == TofState::PowerSaved) pending_config_ = true;
        break;
    case Command::Save:
        if (!save_config(config_path_, config_)) return R"({"ok":false,"error":"save"})";
        break;
    case Command::Reset:
        if (!probe_ok(chip_.probe(config_))) {
            offline(now, "-", online(status_.state));
            return offline_reply;
        }
        launch(Job::Init);
        break;
    case Command::Scan:
        if (status_.state == TofState::Ranging && probe_ok(chip_.probe(config_))) break;
        probe(now);
        break;
    case Command::Sleep:
        if (status_.state == TofState::PowerSaved) break;
        if (status_.state != TofState::Ranging) return offline_reply;
        launch(Job::Sleep);
        break;
    case Command::Wake:
        if (status_.state == TofState::PowerSaved) launch(Job::Wake);
        else if (status_.state != TofState::Ranging) probe(now);
        break;
    case Command::MockUnplug:
        chip_.mock_present(false);
        offline(now, "-", online(status_.state));
        break;
    case Command::MockPlug:
        chip_.mock_present(true);
        if (status_.state == TofState::Sleeping) probe(now);
        break;
    default:
        return arguments;
    }
    return json_.encode(status_, config_, age(Clock::now()), true);
}

void Service::serve_controls() {
    for (unsigned i = 0; i < max_clients; ++i) {
        std::array<char, 1024> message{};
        sockaddr_un peer{};
        socklen_t length = sizeof(peer);
        const auto count = recvfrom(control_.fd(), message.data(), message.size(), MSG_TRUNC,
                                    reinterpret_cast<sockaddr*>(&peer), &length);
        if (count < 0) break;
        // Datagram clients bind an abstract return address before sending commands.
        if (length <= offsetof(sockaddr_un, sun_path)) continue;
        const auto reply = static_cast<size_t>(count) <= message.size() ?
            command({message.data(), static_cast<size_t>(count)}, Clock::now()) :
            std::string_view(R"({"ok":false,"error":"arguments"})");
        sendto(control_.fd(), reply.data(), reply.size(), MSG_DONTWAIT | MSG_NOSIGNAL,
               reinterpret_cast<const sockaddr*>(&peer), length);
    }
}

void Service::run() {
    for (;;) {
        std::array<pollfd, 6 + 2 * max_clients> events{{
            {regular_.fd(), POLLIN, 0}, {fast_.fd(), POLLIN, 0}, {control_.fd(), POLLIN, 0},
            {timer_.get(), POLLIN, 0}, {done_.get(), POLLIN, 0}, {signal_.get(), POLLIN, 0}}};
        size_t count = 6;
        for (int client : regular_.clients) events[count++] = {client, POLLIN, 0};
        const auto fast_start = count;
        for (int client : fast_.clients) events[count++] = {client, POLLIN, 0};
        auto deadline = due_;
        if (!regular_.clients.empty()) deadline = std::min(deadline, next_status_);
        if (status_.state == TofState::Ranging && config_.idle_sleep_ms > 0 && idle_since_ != Time{}) {
            deadline = std::min(deadline, idle_since_ + std::chrono::milliseconds(config_.idle_sleep_ms));
        }
        arm_timer(timer_.get(), deadline);
        const int result = poll(events.data(), count, -1);
        if (result < 0 && errno == EINTR) continue;
        if (result < 0) throw std::system_error(errno, std::generic_category());
        if (events[5].revents & POLLIN) return;
        const auto now = Clock::now();
        for (size_t i = 6; i < count; ++i) {
            if (events[i].revents) (i < fast_start ? regular_ : fast_).remove(events[i].fd);
        }
        if (events[3].revents & POLLIN) consume_counter(timer_.get());
        if (events[4].revents & POLLIN) finish(now);
        const bool regular_added = (events[0].revents & POLLIN) && regular_.accept_new();
        const bool fast_added = (events[1].revents & POLLIN) && fast_.accept_new();
        if (regular_added || fast_added) {
            if (status_.state == TofState::PowerSaved) launch(Job::Wake);
            else if (job_.valid() && operation_ == Job::Sleep) wake_after_sleep_ = true;
        }
        if (regular_added) publish(now);
        if (events[2].revents & POLLIN) serve_controls();
        if (has_clients()) idle_since_ = {};
        else if (idle_since_ == Time{}) idle_since_ = now;
        tick(Clock::now());
        if (Clock::now() >= next_status_ && !regular_.clients.empty()) publish(Clock::now());
    }
}
} // namespace

int main(int argc, char** argv) {
    try {
        const char* runtime = std::getenv("RUNTIME_DIRECTORY");
        const char* mock_env = std::getenv("MICRODUCK_TOF_MOCK");
        bool mock = mock_env && std::string_view(mock_env) == "1";
        fs::path config = TOF_CONFIG;
        std::string device;
        for (int i = 1; i < argc; ++i) {
            const std::string_view arg(argv[i]);
            if (arg == "--mock") mock = true;
            else if (arg == "--config" && i + 1 < argc) config = argv[++i];
            else if (arg == "--device" && i + 1 < argc) device = argv[++i];
            else {
                std::cerr << "Usage: tofd [--device /dev/spidev3.0] [--config /etc/microduck/tof.conf] [--mock]\n";
                return 2;
            }
        }
        const auto directory = runtime ? fs::path(runtime) : fs::path(TOF_STATE_SOCK).parent_path();
        fs::create_directories(directory);
        Service service(directory, config, device, mock);
        service.run();
    } catch (const std::exception& error) {
        std::cerr << "tofd: " << error.what() << '\n';
        return 1;
    }
}
