#include "ipc.hpp"
#include <microduck/ipc/unix_address.hpp>
#include <array>
#include <cassert>
#include <cstdlib>
#include <sys/socket.h>
#include <unistd.h>

int main() {
    char dir[] = "/tmp/microduck-ipc-XXXXXX";
    assert(mkdtemp(dir));
    const auto path = std::string(dir) + "/voice.sock";
    IpcServer server;
    assert(server.open(path));
    auto connect_client = [&] {
        sockaddr_un address{};
        assert(unix_address(address, path));
        int fd = socket(AF_UNIX, SOCK_STREAM, 0);
        assert(fd >= 0 && connect(fd, reinterpret_cast<sockaddr*>(&address), sizeof address) == 0);
        return fd;
    };
    std::vector<std::string> lines;
    auto poll = [&] {
        server.poll([&](int fd, const std::string& line) {
            lines.push_back(line);
            if (line == "slow") {
                const int buffer = 4096;
                assert(setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &buffer, sizeof buffer) == 0);
                server.send_line(fd, std::string(16384, 's'));
            } else server.send_line(fd, "ok");
        });
    };
    int fd = connect_client();
    assert(write(fd, "one\ntwo\nthr", 11) == 11);
    poll();
    assert(write(fd, "ee\n", 3) == 3);
    poll();
    assert((lines == std::vector<std::string>{"one", "two", "three"}));
    char reply[16];
    assert(recv(fd, reply, 9, MSG_WAITALL) == 9 && std::string(reply, 9) == "ok\nok\nok\n");
    std::string limit(4096, 'a');
    auto send_line = [&](const std::string& s) { assert(write(fd, s.data(), s.size()) == ssize_t(s.size())); };
    send_line(limit + "\n");
    for (int i = 0; i < 9; ++i) poll();
    assert(lines.back() == limit && read(fd, reply, 3) == 3);
    send_line(limit + "x\n");
    for (int i = 0; i < 9; ++i) poll();
    assert(lines.size() == 4 && read(fd, reply, sizeof reply) == 0);
    close(fd);

    std::array<int, 16> clients{};
    for (auto& client : clients) { client = connect_client(); poll(); }
    const int extra = connect_client();
    poll();
    assert(read(extra, reply, sizeof reply) == 0);
    close(extra);
    server.broadcast("ready");
    for (int client : clients) assert(recv(client, reply, 6, MSG_WAITALL) == 6 && std::string(reply, 6) == "ready\n");

    assert(write(clients[0], "slow\n", 5) == 5);
    poll();
    char buffered[8192];
    ssize_t n;
    size_t bytes = 0;
    while ((n = read(clients[0], buffered, sizeof buffered)) > 0) bytes += n;
    assert(n == 0 && bytes < 16385);
    assert(write(clients[1], "ping\n", 5) == 5);
    poll();
    assert(read(clients[1], reply, 3) == 3 && lines.back() == "ping");
    for (int client : clients) close(client);
    server.close();
    assert(rmdir(dir) == 0);
}
