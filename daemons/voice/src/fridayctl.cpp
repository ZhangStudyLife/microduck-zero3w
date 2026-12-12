#include <microduck/ipc/paths.hpp>
#include <microduck/ipc/unix_address.hpp>
#include "voice_logic.hpp"
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

namespace {
class VadDisplay {
public:
    bool update(const std::string& line) {
        auto fields = microduck::voice::parse_flat_json(line);
        if (fields["ev"] != "telemetry") return true;
        const auto& state = fields["vad_state"];
        if (state.empty()) {
            std::fputs("当前 fridayd 未提供 VAD 遥测，请检查服务版本。\n", stderr);
            return false;
        }
        const char* label = "未知";
        if (state == "sleep") label = "休眠";
        if (state == "candidate") label = "确认中";
        if (state == "active") label = "检测到声音";
        if (state == "hangover") label = "延迟休眠";
        if (state == "suspended") label = "暂停检测";
        if (state == "bypass") label = "已关闭";
        if (state == "waiting") label = "等待音频";
        const auto& frames = fields["kws_frames"];
        const char* kws = last_frames_.empty() ? "采样中" : frames == last_frames_ ? "未处理" : "处理中";
        last_frames_ = frames;
        if (last_state_.empty())
            std::puts("  音量    底噪   信噪比  VAD 状态          剩余     KWS       触发次数");
        if (tty_ && state == last_state_) std::fputs("\033[1A\r\033[2K", stdout);
        last_state_ = state;
        if (fields["vad_ratio"] == "null") {
            std::fputs("    --      --       --  ", stdout);
        } else {
            std::printf("%6.1f  %6.1f  %6.2fx  ", std::strtod(fields["vad_dbfs"].c_str(), nullptr),
                        std::strtod(fields["vad_noise_dbfs"].c_str(), nullptr),
                        std::strtod(fields["vad_ratio"].c_str(), nullptr));
        }
        const auto timer = state == "hangover" ? fields["vad_remaining_ms"] + "ms" : "--";
        // The Chinese labels occupy two terminal cells per UTF-8 character.
        const int padding = 14 - 2 * int(std::strlen(label) / 3);
        std::printf("%s%*s%8s     %s    %s 次\n", label, padding, "", timer.c_str(), kws, fields["vad_triggers"].c_str());
        std::fflush(stdout);
        return true;
    }
private:
    bool tty_ = isatty(STDOUT_FILENO);
    std::string last_state_, last_frames_;
};
} // namespace

int main(int argc, char** argv) {
    std::string cmd = argc > 1 ? argv[1] : "";
    const bool follow = cmd == "watch" || cmd == "vad";
    if ((!follow && cmd != "status" && cmd != "wake" && cmd != "stop" && cmd != "quit") ||
        !(argc == 2 || (argc == 4 && std::strcmp(argv[2], "--sock") == 0))) {
        std::fputs("usage: fridayctl <watch|vad|status|wake|stop|quit> [--sock PATH]\n", stderr);
        return 2;
    }
    const char* path = argc == 4 ? argv[3] : VOICE_SOCK;
    sockaddr_un addr{};
    if (!unix_address(addr, path)) { std::fputs("socket path too long\n", stderr); return 2; }
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) { std::perror("socket"); return 1; }
    struct Socket { int fd; ~Socket() { close(fd); } } socket_owner{fd};
    if (connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof addr) < 0) {
        std::perror(path);
        return 1;
    }
    if (!follow) {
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
    VadDisplay display;
    char buf[2048];
    for (;;) {
        ssize_t n = read(fd, buf, sizeof buf);
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) { std::perror("read"); return 1; }
        if (!n) return follow || cmd == "quit" ? 0 : 1;
        pending.append(buf, n);
        size_t end;
        while ((end = pending.find('\n')) != std::string::npos) {
            std::string line = pending.substr(0, end);
            pending.erase(0, end + 1);
            if (cmd == "vad") {
                if (!display.update(line)) return 1;
                continue;
            }
            if (!follow && line.find("\"ev\":\"" + cmd + "\"") == std::string::npos) continue;
            std::puts(line.c_str());
            std::fflush(stdout);
            if (!follow) return 0;
        }
    }
}
