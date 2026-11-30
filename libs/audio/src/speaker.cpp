#include <microduck/speaker.hpp>
#include <linux/gpio.h>
#include <cstring>
#include <csignal>
#include <sys/wait.h>
#include <sound/asound.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <algorithm>
#include <cerrno>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <fstream>
#include <string>
#include <vector>
static volatile sig_atomic_t stop_play = 0;
static int open_pcm(const char* card) {
    char link[32]; auto n = readlink((std::string("/proc/asound/") + card).c_str(), link, sizeof link);
    if (n < 5) return -1;
    auto path = "/dev/snd/pcmC" + std::string(link + 4, n - 4) + "D0p";
    int fd = ::open(path.c_str(), O_RDWR | O_CLOEXEC);
    if (fd < 0) return -1;
    snd_pcm_hw_params hw{};
    for (auto& mask : hw.masks) for (auto& word : mask.bits) word = ~0U;
    for (auto& interval : hw.intervals) interval.max = UINT_MAX;
    auto mask = [&](int param, unsigned value) {
        auto& m = hw.masks[param - SNDRV_PCM_HW_PARAM_FIRST_MASK]; m = {};
        m.bits[value / 32] = 1U << (value % 32);
    };
    auto exact = [&](int param, unsigned value) {
        auto& i = hw.intervals[param - SNDRV_PCM_HW_PARAM_FIRST_INTERVAL];
        i.min = i.max = value;
    };
    mask(SNDRV_PCM_HW_PARAM_ACCESS, SNDRV_PCM_ACCESS_RW_INTERLEAVED);
    mask(SNDRV_PCM_HW_PARAM_FORMAT, SNDRV_PCM_FORMAT_S32_LE);
    mask(SNDRV_PCM_HW_PARAM_SUBFORMAT, SNDRV_PCM_SUBFORMAT_STD);
    exact(SNDRV_PCM_HW_PARAM_CHANNELS, 2); exact(SNDRV_PCM_HW_PARAM_RATE, 48000);
    exact(SNDRV_PCM_HW_PARAM_PERIOD_SIZE, 960); exact(SNDRV_PCM_HW_PARAM_PERIODS, 4);
    hw.rmask = ~0U;
    snd_pcm_sw_params sw{}; sw.tstamp_mode = SNDRV_PCM_TSTAMP_NONE;
    sw.period_step = sw.xfer_align = 1; sw.avail_min = 960; sw.start_threshold = 960;
    sw.stop_threshold = 3840; sw.boundary = 3840UL * 1024;
    if (ioctl(fd, SNDRV_PCM_IOCTL_HW_PARAMS, &hw) == 0 &&
        ioctl(fd, SNDRV_PCM_IOCTL_SW_PARAMS, &sw) == 0) return fd;
    ::close(fd); return -1;
}
static bool transfer(int fd, int32_t* data, size_t frames) {
    while (frames) {
        snd_xferi x{0, data, frames};
        if (ioctl(fd, SNDRV_PCM_IOCTL_WRITEI_FRAMES, &x) == -1) {
            if (errno == EINTR) continue;
            if (errno == EPIPE && ioctl(fd, SNDRV_PCM_IOCTL_PREPARE) == 0) continue;
            return false;
        }
        if (x.result <= 0) return false;
        data += 2 * x.result; frames -= x.result;
    }
    return true;
}
bool Speaker::open(const char* card) {
    close(); pcm_ = open_pcm(card);
    if (pcm_ < 0) return false;
    int chip = ::open("/dev/gpiochip3", O_RDONLY);
    if (chip < 0) { close(); return false; }
    gpio_v2_line_request req{};
    req.offsets[0] = 20; req.num_lines = 1; req.config.flags = GPIO_V2_LINE_FLAG_OUTPUT;
    int rc = ioctl(chip, GPIO_V2_GET_LINE_IOCTL, &req); ::close(chip);
    if (rc < 0) { close(); return false; }
    gpio_ = req.fd; return true;
}
void Speaker::amp(bool on) {
    gpio_v2_line_values values{on ? 1ULL : 0ULL, 1ULL};
    ioctl(gpio_, GPIO_V2_LINE_SET_VALUES_IOCTL, &values);
}
void Speaker::close() {
    if (gpio_ >= 0) { amp(false); ::close(gpio_); gpio_ = -1; }
    if (pcm_ >= 0) { ::close(pcm_); pcm_ = -1; }
}
template<class Next, class Sample> bool Speaker::playback(Next next, Sample sample) {
    size_t pos = 0, count = next(pos); if (!count) return false;
    int32_t zero[960 * 2]{}, stereo[960 * 2]{};
    auto silence = [&](int periods) { while (periods--) if (!transfer(pcm_, zero, 960)) return false; return true; };
    if (ioctl(pcm_, SNDRV_PCM_IOCTL_PREPARE) < 0 || !silence(2)) return false;
    usleep(30000); amp(true); bool ok = silence(2);
    while (ok && count) {
        for (size_t i = 0; i < count; ++i)
            stereo[2*i] = int32_t(std::clamp(sample(pos, i), -1.0f, 1.0f) * 2147483647.0);
        ok = transfer(pcm_, stereo, count); pos += count;
        if (ok) count = next(pos);
    }
    ok = silence(5) && ok; amp(false);
    return ioctl(pcm_, SNDRV_PCM_IOCTL_DRAIN) == 0 && ok;
}
bool Speaker::play(const float* mono, size_t frames) {
    size_t fade = std::min<size_t>(480, frames / 2);
    return playback([&](size_t pos) { return std::min<size_t>(960, frames - pos); }, [&](size_t pos, size_t i) {
        size_t edge = std::min(pos+i, frames-1-pos-i);
        return mono[pos+i] * (edge < fade ? float(edge) / fade : 1.0f);
    });
}
bool Speaker::play_file(const char* path, float gain) {
    int p[2]; if (pipe(p) < 0) return false;
    pid_t pid = fork();
    if (pid == 0) {
        dup2(p[1], 1); ::close(p[0]); ::close(p[1]);
        int devnull = ::open("/dev/null", O_WRONLY); dup2(devnull, 2); ::close(devnull);
        std::string location = std::string("location=") + path;
        const char* args[] = {"gst-launch-1.0", "-q", "filesrc", location.c_str(), "!", "decodebin", "!", "audioconvert",
            "!", "audioresample", "!", "audio/x-raw,format=F32LE,channels=1,rate=48000", "!", "fdsink", "fd=1", nullptr};
        execvp(args[0], const_cast<char**>(args)); _exit(127);
    }
    ::close(p[1]); if (pid < 0) { ::close(p[0]); return false; }
    float mono[960];
    auto next = [&](size_t) {
        size_t bytes = 0;
        while (!stop_play && bytes < sizeof mono) {
            auto n = ::read(p[0], reinterpret_cast<char*>(mono) + bytes, sizeof mono - bytes);
            if (n <= 0) break;
            bytes += n;
        }
        return stop_play ? 0 : bytes / sizeof(float);
    };
    bool ok = playback(next, [&](size_t pos, size_t i) {
        return mono[i] * gain * (pos+i < 480 ? float(pos+i) / 480 : 1.0f);
    });
    ::close(p[0]); if (stop_play) kill(pid, SIGTERM);
    while (waitpid(pid, nullptr, 0) < 0 && errno == EINTR) {}
    return ok;
}
bool Speaker::tone(float freq, float sec, float gain) {
    std::vector<float> samples(size_t(sec * RATE));
    for (size_t i = 0; i < samples.size(); ++i) samples[i] = gain * std::sin(6.283185307179586 * freq * i / RATE);
    return play(samples.data(), samples.size());
}
bool Speaker::play_wav(const char* path) {
    std::ifstream in(path, std::ios::binary);
    in.seekg(12); char id[4]; uint32_t bytes; uint16_t channels = 0;
    while (in.read(id, 4) && in.read(reinterpret_cast<char*>(&bytes), 4)) {
        auto start = in.tellg();
        if (!std::memcmp(id, "fmt ", 4)) {
            in.ignore(2); in.read(reinterpret_cast<char*>(&channels), 2);
        } else if (!std::memcmp(id, "data", 4) && channels) {
            std::vector<int16_t> raw(bytes / 2);
            if (!in.read(reinterpret_cast<char*>(raw.data()), raw.size()*2)) return false;
            std::vector<float> mono(raw.size() / channels);
            for (size_t i = 0; i < mono.size(); ++i) mono[i] = raw[i*channels] / 32768.0f;
            return play(mono.data(), mono.size());
        }
        in.seekg(start + std::streamoff(bytes) + std::streamoff(bytes & 1));
    }
    return false;
}
#ifdef SPEAKER_CLI
int main(int argc, char** argv) {
    struct sigaction sa{}; sa.sa_handler = [](int) { stop_play = 1; };
    sigemptyset(&sa.sa_mask); sigaction(SIGINT, &sa, nullptr); sigaction(SIGTERM, &sa, nullptr);
    bool play = (argc == 3 || argc == 4) && !std::strcmp(argv[1], "play");
    bool tone = argc >= 2 && argc <= 5 && !std::strcmp(argv[1], "tone");
    bool wav = argc == 3 && !std::strcmp(argv[1], "wav");
    if (!play && !tone && !wav) { std::fputs("usage: speakerctl play <file> [gain] | tone [hz] [sec] [gain] | wav <file>\n", stderr); return 1; }
    Speaker s; if (!s.open()) return 1;
    if (play) return !s.play_file(argv[2], argc > 3 ? std::atof(argv[3]) : 0.5f);
    if (wav) return !s.play_wav(argv[2]);
    return !s.tone(argc>2 ? std::atof(argv[2]) : 1000, argc>3 ? std::atof(argv[3]) : 1, argc>4 ? std::atof(argv[4]) : 0.4);
}
#endif
