#include <microduck/bridge.hpp>
#include <microduck/ipc/unix_address.hpp>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <sys/socket.h>
#include <unistd.h>

namespace {
std::string query(const char* op) {
    const char* runtime = std::getenv("RUNTIME_DIRECTORY");
    auto path = runtime ? std::string(runtime) + "/control.sock" : std::string(CONTROL_CLI_SOCK);
    sockaddr_un addr{};
    if (!unix_address(addr, path.c_str()))
        throw std::runtime_error("invalid control socket");
    int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (fd < 0)
        throw std::runtime_error(std::strerror(errno));
    timeval limit{1, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof(limit));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof(limit));
    char data[16384];
    ssize_t n = -1;
    if (connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0 &&
        send(fd, op, std::strlen(op), MSG_NOSIGNAL) == ssize_t(std::strlen(op)))
        n = recv(fd, data, sizeof(data), MSG_TRUNC);
    int saved = errno;
    close(fd);
    if (n <= 0 || n > ssize_t(sizeof(data)))
        throw std::runtime_error(n < 0 ? std::strerror(saved) : "invalid robotd response");
    return {data, std::size_t(n)};
}
} // namespace
int main(int argc, char** argv) {
    std::string_view op = argc > 1 ? argv[1] : "--help";
    if (op == "--help") {
        std::cout << "robotctl status | joint status ID_OR_NAME | stop\n";
        return 0;
    }
    try {
        if (argc == 2 && op == "stop") {
            // Always request power off, even if robotd isn't running.
            try {
                query("stop");
            } catch (const std::exception&) {
            }
            microduck::bridge::Client().stop();
            std::cout << "servo power off\n";
            return 0;
        }
        if (argc == 2 && op == "status") {
            std::cout << query("status") << '\n';
            return 0;
        }
        if (argc == 4 && op == "joint" && std::string_view(argv[2]) == "status") {
            const std::string key = argv[3];
            std::istringstream in(query("status"));
            std::string line;
            while (std::getline(in, line)) {
                std::istringstream fields(line);
                std::string word;
                while (fields >> word)
                    if (word == "id=" + key || word == "name=" + key) {
                        std::cout << line << '\n';
                        return 0;
                    }
            }
            throw std::runtime_error("unknown joint");
        }
        return 2;
    } catch (const std::exception& e) {
        std::cerr << "robotctl: " << e.what() << '\n';
        return 1;
    }
}
