#include "ipc.hpp"
#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

std::string json_escape(const std::string& s) {
    std::string out;
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') out += '\\';
        if (c < 32) {
            char hex[7];
            std::snprintf(hex, sizeof hex, "\\u%04x", unsigned(c));
            out += hex;
        } else out += char(c);
    }
    return out;
}

bool IpcServer::open(const std::string& path) {
    close();
    sockaddr_un addr{};
    if (path.empty() || path.size() >= sizeof addr.sun_path) { errno = EINVAL; return false; }
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, path.c_str(), path.size() + 1);
    fd_ = socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (fd_ < 0) return false;
    unlink(path.c_str());
    if (bind(fd_, reinterpret_cast<sockaddr*>(&addr), sizeof addr) == 0) {
        path_ = path;
        if (listen(fd_, 16) == 0) return true;
    }
    int error = errno;
    close();
    errno = error;
    return false;
}

void IpcServer::close() {
    for (auto& c : clients_) if (c.fd >= 0) ::close(c.fd);
    clients_.clear();
    if (fd_ >= 0) ::close(fd_);
    fd_ = -1;
    if (!path_.empty()) unlink(path_.c_str());
    path_.clear();
}

void IpcServer::poll(const std::function<void(int, const std::string&)>& on_cmd) {
    for (int i = 0; i < 16; ++i) {
        int fd = accept4(fd_, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
        if (fd < 0) break;
        if (clients_.size() < 16) clients_.push_back({fd, {}});
        else ::close(fd);
    }
    char buf[512];
    for (auto& c : clients_) {
        if (c.fd < 0) continue;
        ssize_t n = recv(c.fd, buf, sizeof buf, 0);
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) continue;
        if (n > 0) {
            c.pending.append(buf, n);
            size_t end;
            while (c.fd >= 0 && (end = c.pending.find('\n')) != std::string::npos) {
                if (end > 4096) break;
                auto line = c.pending.substr(0, end);
                c.pending.erase(0, end + 1);
                on_cmd(c.fd, line);
            }
            if (c.pending.size() <= 4096) continue;
        }
        if (c.fd >= 0) ::close(c.fd);
        c.fd = -1;
    }
    clients_.erase(std::remove_if(clients_.begin(), clients_.end(),
                   [](const Client& c) { return c.fd < 0; }), clients_.end());
}

void IpcServer::send(Client& c, const std::string& wire) {
    if (c.fd >= 0 && ::send(c.fd, wire.data(), wire.size(), MSG_NOSIGNAL) != ssize_t(wire.size())) {
        ::close(c.fd);
        c.fd = -1;
    }
}

void IpcServer::send_line(int fd, const std::string& line) {
    for (auto& c : clients_) if (fd == c.fd)
        send(c, !line.empty() && line.back() == '\n' ? line : line + '\n');
}

void IpcServer::broadcast(const std::string& line) {
    auto wire = !line.empty() && line.back() == '\n' ? line : line + '\n';
    for (auto& c : clients_) send(c, wire);
}
