#include "rpc.hpp"
#include <microduck/ipc/unix_address.hpp>
#include <algorithm>
#include <cerrno>
#include <cmath>
#include <fcntl.h>
#include <poll.h>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <unistd.h>

namespace microduck::bridge::wire {
bool wait_fd(int fd, short events, Time end) {
    pollfd p{fd, events, 0};
    for (;;) {
        auto left = std::chrono::duration_cast<std::chrono::nanoseconds>(end - Clock::now()).count();
        if (left <= 0)
            return false;
        timespec t{left / 1000000000, left % 1000000000};
        int r = ppoll(&p, 1, &t, nullptr);
        if (r < 0 && errno == EINTR)
            continue;
        if (!r)
            return false;
        if (r < 0 || !(p.revents & events))
            throw std::system_error(r < 0 ? errno : ENOTCONN, std::generic_category(), "transport");
        return true;
    }
}
void send_request(int fd, const Request& req, int image) {
    require(req.count <= max_axes, "group too large");
    iovec vec{const_cast<Request*>(&req), request_size(req)};
    msghdr msg{};
    msg.msg_iov = &vec;
    msg.msg_iovlen = 1;
    alignas(cmsghdr) char buf[CMSG_SPACE(sizeof(int))]{};
    if (image >= 0) {
        msg.msg_control = buf;
        msg.msg_controllen = sizeof(buf);
        auto* c = CMSG_FIRSTHDR(&msg);
        c->cmsg_level = SOL_SOCKET;
        c->cmsg_type = SCM_RIGHTS;
        c->cmsg_len = CMSG_LEN(sizeof(int));
        std::memcpy(CMSG_DATA(c), &image, sizeof(image));
    }
    if (sendmsg(fd, &msg, MSG_NOSIGNAL | MSG_DONTWAIT) != ssize_t(vec.iov_len))
        throw std::system_error(errno, std::generic_category(), "bridge request");
}
int receive_request(int fd, Request& req) {
    iovec vec{&req, sizeof(req)};
    alignas(cmsghdr) char buf[CMSG_SPACE(sizeof(int))]{};
    msghdr m{};
    m.msg_iov = &vec;
    m.msg_iovlen = 1;
    m.msg_control = buf;
    m.msg_controllen = sizeof(buf);
    auto size = recvmsg(fd, &m, MSG_DONTWAIT | MSG_CMSG_CLOEXEC);
    if (size <= 0)
        throw std::runtime_error("closed");
    int image = -1;
    bool extra = false;
    for (auto* h = CMSG_FIRSTHDR(&m); h; h = CMSG_NXTHDR(&m, h)) {
        if (h->cmsg_level != SOL_SOCKET || h->cmsg_type != SCM_RIGHTS)
            continue;
        for (unsigned off = 0; CMSG_LEN(off + sizeof(int)) <= h->cmsg_len; off += sizeof(int)) {
            int f;
            std::memcpy(&f, CMSG_DATA(h) + off, sizeof(f));
            if (image < 0)
                image = f;
            else {
                close(f);
                extra = true;
            }
        }
    }
    if (extra || (m.msg_flags & (MSG_TRUNC | MSG_CTRUNC)) || size < ssize_t(offsetof(Request, targets)) ||
        req.magic != abi || req.count > max_axes || size != ssize_t(request_size(req)) ||
        (req.op == Upgrade) != (image >= 0)) {
        if (image >= 0)
            close(image);
        throw std::runtime_error("invalid MBC1 request");
    }
    return image;
}
} // namespace microduck::bridge::wire

namespace microduck::bridge {
using namespace wire;
struct Client::Reply : Response {};
static int connect_socket(const char* path) {
    sockaddr_un a{};
    if (!unix_address(a, path))
        throw std::runtime_error("bad bridge socket path");
    int fd_ = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd_ < 0 || ::connect(fd_, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0) {
        const int err = errno;
        if (fd_ >= 0)
            close(fd_);
        throw std::system_error(err, std::generic_category(), "bridge service");
    }
    return fd_;
}
Stream::Stream(const char* path) : fd_(connect_socket(path)) {
}
Stream::~Stream() {
    close(fd_);
}
bool Stream::read(Observation& out, std::chrono::milliseconds timeout) {
    if (timeout.count() > 0 && !wait_fd(fd_, POLLIN, Clock::now() + timeout))
        return false;
    std::array<uint8_t, 64> data{};
    auto size = recv(fd_, data.data(), data.size(), MSG_TRUNC | MSG_DONTWAIT);
    if (size < 0 && (errno == EAGAIN || errno == EINTR))
        return false;
    const auto* p = data.data() + 8;
    require(size == 64 && p[0] == 0xa5 && p[1] == 0x5a && p[2] == 1 && p[3] == 46 &&
                crc16(p + 2, 52) == u16(p + 54),
            "invalid or closed IMU stream");
    std::memcpy(&out.received_ns, data.data(), 8);
    auto now = ns();
    require(out.received_ns > 0 && out.received_ns <= now, "invalid IMU timestamp");
    out.delivery_us = uint32_t(std::min<int64_t>((now - out.received_ns) / 1000, UINT32_MAX));
    out.imu = sample(p + 8, 46, u32(p + 4));
    return true;
}
Client::Client(const char* path) : fd_(connect_socket(path)) {
}
Client::~Client() {
    if (fd_ >= 0)
        close(fd_);
}
Client::Reply Client::call(uint32_t op, uint32_t value, const Target* data, std::size_t count, int image,
                           const Progress& progress) {
    if (count > max_axes || (count && !data))
        throw std::invalid_argument("invalid group size");
    Request r{};
    r.serial = ++sequence_;
    r.op = op;
    r.value = value;
    r.count = uint32_t(count);
    auto deadline = Clock::now() + (op == Upgrade ? 120000ms
                                    : op == Drive ? 25ms
                                    : op == Baud  ? 6000ms
                                                  : 3000ms);
    r.deadline_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(deadline.time_since_epoch()).count();
    if (count)
        std::copy_n(data, count, r.targets.begin());
    const auto start = ns();
    send_request(fd_, r, image);
    while (wait_fd(fd_, POLLIN, deadline)) {
        Reply resp{};
        auto n = recv(fd_, &resp, sizeof(resp), MSG_DONTWAIT | MSG_TRUNC);
        if (n < 0 && errno == EINTR)
            continue;
        require(n >= ssize_t(offsetof(Response, group)) && resp.magic == abi, "lost bridge service");
        if (resp.serial != r.serial)
            continue;
        require(resp.group.count <= max_axes && n == ssize_t(response_size(op, resp)),
                "invalid bridge reply");
        if (resp.progress) {
            if (progress)
                progress(resp.written, resp.total);
            continue;
        }
        resp.explanation[sizeof(resp.explanation) - 1] = 0;
        const auto end = ns();
        if (resp.received_ns >= start && resp.sent_ns >= resp.received_ns && end >= resp.sent_ns)
            timing_ = {uint32_t((resp.received_ns - start) / 1000),
                       uint32_t((resp.sent_ns - resp.received_ns) / 1000),
                       uint32_t((end - resp.sent_ns) / 1000)};
        if (resp.error)
            throw std::system_error(int(resp.error), std::generic_category(), resp.explanation);
        return resp;
    }
    throw std::system_error(ETIMEDOUT, std::generic_category(), "bridge deadline");
}
Identity Client::version() {
    return call(Version).identity;
}
Identity Client::baud(uint32_t b) {
    return call(Baud, b).identity;
}
Report Client::status() {
    return call(Read).report;
}
Imu Client::sample() {
    return call(Latest).group.imu;
}
Status Client::control(Setting op, unsigned arg) {
    if (arg > 255)
        throw std::invalid_argument("bad argument");
    return call(Control, (unsigned(op) << 8) | arg).report.status;
}
Calibration Client::calibration() {
    return call(Parameters).parameters;
}
Group Client::motors() {
    return call(Motors).group;
}
void Client::start(unsigned seconds) {
    if (seconds > 180)
        throw std::invalid_argument("use 1..180 s, or 0 for streaming");
    call(Begin, seconds);
}
Group Client::first() {
    return call(First).group;
}
Group Client::begin(unsigned seconds) {
    start(seconds);
    try {
        const auto end = Clock::now() + 5s;
        std::this_thread::sleep_for(3s);
        while (Clock::now() < end) {
            auto g = first();
            if (g.powered && g.count)
                return g;
            std::this_thread::sleep_for(5ms);
        }
        throw std::runtime_error("no fresh motor group");
    } catch (...) {
        try {
            stop();
        } catch (...) {
        }
        throw;
    }
}
Group Client::drive(const Target* v, std::size_t n, bool imu) {
    return call(Drive, imu, v, n).group;
}
void Client::stop() {
    call(Stop);
}
Identity Client::upgrade(const char* path, bool recovery, bool allow, Progress progress) {
    int f = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
    if (f < 0)
        throw std::system_error(errno, std::generic_category(), "open OTA package");
    try {
        auto i = call(Upgrade, unsigned(recovery) | (unsigned(allow) << 1), nullptr, 0, f, progress).identity;
        close(f);
        return i;
    } catch (...) {
        close(f);
        throw;
    }
}
const Joint* Group::find(Axis a) const {
    for (unsigned i = 0; i < count && i < joints.size(); i++)
        if (joints[i].axis.id == a.id && joints[i].axis.bus == a.bus)
            return &joints[i];
    return nullptr;
}
std::string stop_reason(uint32_t code, const Group& g) {
    if (code == 5)
        for (unsigned i = 0; i < g.count && i < max_axes; i++) {
            const auto& m = g.joints[i];
            auto key = "bus " + std::to_string(m.axis.bus) + " ID " + std::to_string(m.axis.id);
            if (m.shell_c >= 50)
                return key + " shell " + std::to_string(m.shell_c) + " C >= 50 C";
            if (m.winding_c >= 55)
                return key + " winding " + std::to_string(m.winding_c) + " C >= 55 C";
            if (m.voltage < 9 || m.voltage > 13)
                return key + " voltage outside 9..13 V";
            if (m.errors || m.warning)
                return key + " motor warning/fault";
        }
    switch (code) {
    case 0:
        return "none";
    case 1:
        return "timeout";
    case 2:
        return "stopped";
    case 5:
        return "motor protection";
    case 8:
        return "no valid topology";
    case 15:
        return "unexpected mode or device timeout";
    case 16:
        return "motor task stalled";
    case 17:
        return "no command in 500 ms";
    default:
        return "unknown stop";
    }
}
} // namespace microduck::bridge
