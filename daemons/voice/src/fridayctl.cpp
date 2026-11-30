#include <microduck/ipc/paths.hpp>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

int main(int argc, char** argv) {
    std::string cmd = argc > 1 ? argv[1] : "";
    if ((cmd != "watch" && cmd != "status" && cmd != "wake" && cmd != "stop" && cmd != "quit") ||
        !(argc == 2 || (argc == 4 && std::strcmp(argv[2], "--sock") == 0))) {
        std::fputs("usage: fridayctl <watch|status|wake|stop|quit> [--sock PATH]\n", stderr);
        return 2;
    }
    const char* path = argc == 4 ? argv[3] : VOICE_SOCK;
    sockaddr_un addr{};
    if (std::strlen(path) >= sizeof addr.sun_path) { std::fputs("socket path too long\n", stderr); return 2; }
    addr.sun_family = AF_UNIX;
    std::strcpy(addr.sun_path, path);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) { std::perror("socket"); return 1; }
    struct Socket { int fd; ~Socket() { close(fd); } } socket_owner{fd};
    if (connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr) < 0) {
        std::perror(path);
        return 1;
    }
    if (cmd != "watch") {
        std::string msg = "{\"cmd\":\"" + cmd + "\"}\n";
        size_t pos = 0;
        while (pos < msg.size()) {
            ssize_t n = send(fd, msg.data() + pos, msg.size() - pos, MSG_NOSIGNAL);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) { std::perror("send"); return 1; }
            pos += n;
        }
    }
    std::string pending;
    char buf[2048];
    for (;;) {
        ssize_t n = read(fd, buf, sizeof buf);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) { std::perror("read"); return 1; }
        if (!n) return cmd == "watch" || cmd == "quit" ? 0 : 1;
        pending.append(buf, n);
        size_t end;
        while ((end = pending.find('\n')) != std::string::npos) {
            std::string line = pending.substr(0, end);
            pending.erase(0, end + 1);
            if (cmd != "watch" && line.find("\"ev\":\"" + cmd + "\"") == std::string::npos) continue;
            std::puts(line.c_str());
            std::fflush(stdout);
            if (cmd != "watch") return 0;
        }
    }
}
