#include <microduck/ipc/unix_address.hpp>
#include <microduck/s288.hpp>
#include "controller.hpp"
#include "policy.hpp"
#include <algorithm>
#include <array>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>
#include <vector>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/ioctl.h>
#include <fcntl.h>
#include <unistd.h>
#include <poll.h>

namespace {
volatile std::sig_atomic_t running = 1;
void stop(int) { running = 0; }

int make_seqpacket_listener(const std::string& path) {
    int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    sockaddr_un address{};
    if (!unix_address(address, path)) {
        close(fd);
        return -1;
    }
    unlink(path.c_str());
    if (bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) < 0 || listen(fd, 16) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

void send_to_subscribers(std::vector<int>& clients, const std::string& payload) {
    clients.erase(std::remove_if(clients.begin(), clients.end(), [&](int fd) {
        if (send(fd, payload.data(), payload.size(), MSG_DONTWAIT | MSG_NOSIGNAL) == ssize_t(payload.size()))
            return false;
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
        constexpr int bytes = 16384;
        setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &bytes, sizeof(bytes));
        std::string snapshot;
        {
            std::lock_guard<std::mutex> guard(mutex);
            snapshot = status_json_locked();
        }
        if (send(fd, snapshot.data(), snapshot.size(), MSG_DONTWAIT | MSG_NOSIGNAL) != ssize_t(snapshot.size())) {
            close(fd);
            continue;
        }
        clients.push_back(fd);
    }
}

void serve(int control_listener, int state_listener) {
    std::vector<int> subscribers;
    std::vector<pollfd> fds;
    size_t journal_cursor = 0;
    auto next_pub = Clock::now();
    while (running) {
        policy.journal(journal_cursor);
        fds.assign({
            {control_listener, POLLIN, 0},
            {state_listener, POLLIN, 0}
        });
        for (int fd : subscribers) fds.push_back({fd, POLLIN, 0});
        const auto wait_ms = std::clamp<long long>(
            std::chrono::duration_cast<std::chrono::milliseconds>(next_pub - Clock::now()).count(), 5, 40);
        const int ready = poll(fds.data(), fds.size(), int(wait_ms));
        if (ready < 0 && errno == EINTR) continue;
        if (ready > 0) {
            // 清理对端关闭的订阅连接。
            size_t idx = 2;
            subscribers.erase(std::remove_if(subscribers.begin(), subscribers.end(), [&](int fd) {
                if (!fds[idx++].revents) return false;
                close(fd);
                return true;
            }), subscribers.end());
            if (fds[1].revents & POLLIN) accept_subscribers(state_listener, subscribers);
            if (fds[0].revents & POLLIN) {
                while (true) {
                    int client = accept4(control_listener, nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK);
                    if (client < 0) break;
                    pollfd q{client, POLLIN, 0};
                    if (poll(&q, 1, 100) > 0) {
                        char data[1024];
                        const ssize_t n = recv(client, data, sizeof(data), MSG_TRUNC);
                        const std::string cmd = (n > 0 && n < ssize_t(sizeof(data)))
                            ? std::string(data, size_t(n)) : std::string{};
                        const std::string reply = !cmd.empty() ? request(cmd) : "ERR invalid request size";
                        constexpr int reply_buf = 131072;
                        setsockopt(client, SOL_SOCKET, SO_SNDBUF, &reply_buf, sizeof(reply_buf));
                        send(client, reply.data(), reply.size(), MSG_NOSIGNAL);
                    }
                    close(client);
                }
            }
        }
        const auto now = Clock::now();
        if (now >= next_pub) {
            if (!subscribers.empty()) {
                std::string snapshot;
                {
                    std::lock_guard<std::mutex> guard(mutex);
                    snapshot = status_json_locked();
                }
                send_to_subscribers(subscribers, snapshot);
            }
            next_pub += 40ms; // 25 Hz 遥测推送给网页与孪生客户端。
            if (next_pub <= now) next_pub = now + 40ms;
        }
    }
    policy.journal(journal_cursor);
    for (int fd : subscribers) close(fd);
}

void close_serial(int& owner, S288Bus& bus) {
    if (owner >= 0) ioctl(owner, TIOCNXCL);
    bus.close();
    if (owner >= 0) close(owner);
    owner = -1;
}

bool open_serial(const char* path, const char* spi, int& owner, S288Bus& bus) {
    int fd = open(path, O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return false;
    if (flock(fd, LOCK_EX | LOCK_NB) < 0 || !bus.open(path, spi) || ioctl(fd, TIOCEXCL) < 0) {
        bus.close();
        close(fd);
        return false;
    }
    owner = fd;
    return true;
}
} // namespace

int main(int argc, char** argv) {
    if (argc != 2 && argc != 3) {
        puts("usage: robotd RX_TTY [TX_SPI]");
        return 1;
    }
    for (unsigned id = 0; id < 15; ++id) motors[id].joint.feedback.id = id;
    config_ok = joint::load(config_path, configs);
    if (!config_ok) std::fprintf(stderr, "invalid joints.conf: arm/move disabled\n");
    const char* runtime = std::getenv("RUNTIME_DIRECTORY");
    const std::string dir = runtime ? runtime : "/run/microduck/control";
    int lock = open((dir + "/owner.lock").c_str(), O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (lock < 0 || flock(lock, LOCK_EX | LOCK_NB) < 0) {
        puts("robotd already running");
        return 1;
    }
    const std::string control_path = dir + "/control.sock";
    const std::string state_path = dir + "/state.sock";
    int control_listener = make_seqpacket_listener(control_path);
    int state_listener = make_seqpacket_listener(state_path);
    if (control_listener < 0 || state_listener < 0) {
        perror("IPC listen");
        if (control_listener >= 0) close(control_listener);
        if (state_listener >= 0) close(state_listener);
        close(lock);
        return 1;
    }
    std::signal(SIGINT, stop);
    std::signal(SIGTERM, stop);
    policy.inputs(std::filesystem::path(dir).parent_path());
    policy.restore_model();
    std::thread ipc(serve, control_listener, state_listener);

    S288Bus bus;
    int owner = -1;
    auto retry = Clock::now(), next = retry;
    puts("robotd ready: 50Hz; default mode1 zero-torque relax; 30 deg/s, 0.25 Nm");
    fflush(stdout);
    while (running) {
        if (owner < 0 && Clock::now() >= retry) {
            const bool opened = open_serial(argv[1], argc == 3 ? argv[2] : nullptr, owner, bus);
            retry = Clock::now() + 500ms;
            std::lock_guard<std::mutex> guard(mutex);
            bus_fault = !opened;
            if (opened) {
                for (auto& m : motors) {
                    m.joint.disconnect();
                    m.offline = false;
                    m.misses = 0;
                }
                std::fprintf(stderr, "serial connected; all joints start in mode1 zero-torque relax\n");
            }
        }
        const auto deadline = next + 20ms;
        const auto cycle_begin = Clock::now();
        Policy::Sample sample;
        bool sending_goal = false;
        auto exchange_axis = [&](unsigned id, bool allow_offline) -> bool {
            std::lock_guard<std::mutex> guard(mutex);
            auto& m = motors[id];
            if (allow_offline && policy.state != Policy::IDLE) return false;
            if (!allow_offline && m.offline) return true;
            const auto now = Clock::now();
            auto budget = m.offline ? 1000us : 2000us;
            if (allow_offline) budget = std::min(budget,
                std::chrono::duration_cast<std::chrono::microseconds>(deadline - now - 1ms));
            if (budget <= 0us) return true;

            const auto cmd = policy.state != Policy::IDLE && id < joint::active_axes
                ? policy.command(id) : m.joint.command(configs[id], now, fast_mode);
            S288State f;
            bool transmitted = false;
            const bool received = bus.exchange(id, cmd, cmd.mode != 0, f, budget, transmitted);
            const int error = errno;
            if (!allow_offline && !sending_goal && received) sample.read_mask |= 1u << id;
            if (sending_goal && policy.executing(sample)) {
                if (transmitted) sample.tx_mask |= 1u << id;
                if (received) sample.ack_mask |= 1u << id;
            }
            const auto end = Clock::now();
            m.last_mode = cmd.mode;
            if (transmitted && cmd.mode == 1 && (cmd.kp > 0 || cmd.kd > 0 || cmd.torque != 0)) ++m.foc_sent;
            m.max_us = std::max(m.max_us,
                static_cast<long long>(std::chrono::duration_cast<std::chrono::microseconds>(end - now).count()));
            const bool was_enabled = m.joint.enabled;
            if (received) {
                m.offline = false;
                m.misses = 0;
                ++m.successes;
                m.joint.observe(f, end);
            } else if (error == ETIMEDOUT || error == EPROTO || error == EINVAL) {
                ++m.failures;
                if (!m.joint.fresh(end) || ++m.misses >= 3) {
                    m.joint.disconnect();
                    m.offline = true;
                    m.misses = 0;
                    m.probe = end + 500ms;
                }
            } else if (error != EINTR) {
                bus_fault = true;
                if (policy.state != Policy::IDLE) policy.stop("offline");
                for (auto& motor : motors) {
                    motor.joint.disconnect();
                    motor.offline = true;
                    motor.misses = 0;
                }
                close_serial(owner, bus);
                retry = end + 500ms;
                std::fprintf(stderr, "serial unavailable; retry in 500ms; all joints disarmed\n");
                return false;
            }
            policy.check_axis(id, end);
            if (was_enabled && !m.joint.enabled) {
                // 收到故障或丢失应答后立即发撤力帧，不等下次离线探测。
                if (bus.exchange(id, joint::relax_command(), true, f, 1ms)) {
                    m.joint.observe(f, Clock::now());
                    m.offline = false;
                }
                m.last_mode = 1;
            }
            return allow_offline || policy.state != Policy::IDLE;
        };
        bool policy_active = false;
        {
            std::lock_guard<std::mutex> guard(mutex);
            policy_active = policy.state != Policy::IDLE;
        }
        if (policy_active && owner >= 0) {
            // 策略运行态：先用上一拍目标刷新 10 轴最新 q/dq → 立即采样 IMU 并推理 → 立刻下发新目标。
            for (unsigned slot = 0; slot < joint::active_axes && running && owner >= 0; ++slot) {
                const unsigned id = (slot + unsigned(rounds % joint::active_axes)) % joint::active_axes;
                if (!exchange_axis(id, false)) break;
            }
            if (owner >= 0) {
                std::lock_guard<std::mutex> guard(mutex);
                const auto now = Clock::now();
                policy.poll_inputs(now);
                policy.tick(now, sample);
            }
            sending_goal = true;
            for (unsigned slot = 0; slot < joint::active_axes && running && owner >= 0; ++slot) {
                const unsigned id = (slot + unsigned(rounds % joint::active_axes)) % joint::active_axes;
                exchange_axis(id, false);
            }
        } else {
            {
                std::lock_guard<std::mutex> guard(mutex);
                const auto now = Clock::now();
                policy.poll_inputs(now);
            }
            bool probed = false;
            for (int pass = 0; pass < 2 && running && owner >= 0; ++pass) {
                for (unsigned slot = 0; slot < 15 && running && owner >= 0; ++slot) {
                    const unsigned id = (slot + unsigned(rounds % 15)) % 15;
                    bool skip = false;
                    {
                        std::lock_guard<std::mutex> guard(mutex);
                        auto& m = motors[id];
                        const auto now = Clock::now();
                        if (m.offline != (pass == 1)) skip = true;
                        else if (m.offline) {
                            if (probed || now < m.probe) skip = true;
                            else {
                                probed = true;
                                m.probe = now + 500ms;
                            }
                        }
                    }
                    if (!skip) exchange_axis(id, true);
                }
            }
        }
        {
            std::lock_guard<std::mutex> guard(mutex);
            ++rounds;
            const auto end = Clock::now();
            sample.cycle_ms = std::chrono::duration<double, std::milli>(end-cycle_begin).count();
            policy.record(sample);
            next += 20ms;
            if (end > next) {
                ++overruns;
                next = end;
            }
        }
        if (running) std::this_thread::sleep_until(next);
    }
    ipc.join();
    close(control_listener);
    close(state_listener);
    unlink(control_path.c_str());
    unlink(state_path.c_str());
    // 退出时统一发送 mode=1 零力矩释放（带硬件超时保护）。
    if (owner >= 0) {
        for (unsigned id = 0; id < 15; ++id) {
            S288State f;
            bus.exchange(id, joint::relax_command(), true, f, 1ms);
        }
    }
    close_serial(owner, bus);
    close(lock);
    return 0;
}
