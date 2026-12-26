// Only the Zero 3W systemd unit touches the CPU policy. The unprivileged
// UART service can signal activity, but cannot choose a frequency or path.
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <poll.h>
#include <unistd.h>
#include <systemd/sd-daemon.h>

namespace {
constexpr const char* minimum = "/sys/devices/system/cpu/cpufreq/policy0/scaling_min_freq";
constexpr const char* maximum = "/sys/devices/system/cpu/cpufreq/policy0/scaling_max_freq";
constexpr const char* previous = "/run/microduck-bridge-latency/previous";
constexpr unsigned floor_khz = 1104000;

unsigned value(const char* path) {
    FILE* f = std::fopen(path, "r");
    if (!f)
        return 0;
    unsigned n = 0;
    const auto parsed = std::fscanf(f, "%u", &n);
    std::fclose(f);
    return parsed == 1 ? n : 0;
}
bool set_value(const char* path, unsigned n) {
    FILE* f = std::fopen(path, "w");
    if (!f)
        return false;
    const int rc = std::fprintf(f, "%u\n", n);
    return std::fclose(f) == 0 && rc > 0;
}
int restore() {
    const auto old = value(previous);
    // Only undo this process's own change. Preserve subsequent manual tuning.
    if (old && old < floor_khz && value(minimum) == floor_khz && !set_value(minimum, old))
        return 1;
    return 0;
}
} // namespace
int main(int argc, char** argv) {
    if (argc == 2 && !std::strcmp(argv[1], "restore"))
        return restore();
    constexpr int input = SD_LISTEN_FDS_START;
    if (argc != 1 || sd_listen_fds(0) != 1 || sd_is_fifo(input, nullptr) != 1)
        return 2;
    char bytes[128];
    if (read(input, bytes, sizeof(bytes)) <= 0)
        return 0;
    const auto old = value(minimum);
    if (old && old < floor_khz && value(maximum) >= floor_khz && set_value(previous, old))
        if (!set_value(minimum, floor_khz))
            std::perror("bridge CPU minimum");
    // A PM QoS request belongs to this descriptor, including on SIGKILL.
    int qos = open("/dev/cpu_dma_latency", O_WRONLY | O_CLOEXEC);
    constexpr int32_t wake_us = 49;
    if (qos >= 0 && write(qos, &wake_us, sizeof(wake_us)) != ssize_t(sizeof(wake_us)))
        std::perror("CPU wake latency");
    pollfd activity{input, POLLIN, 0};
    for (;;) {
        int rc = poll(&activity, 1, 1000);
        if (rc < 0 && errno == EINTR)
            continue;
        if (rc <= 0 || !(activity.revents & POLLIN) || read(input, bytes, sizeof(bytes)) <= 0)
            break;
    }
    if (qos >= 0)
        close(qos);
    return restore();
}
