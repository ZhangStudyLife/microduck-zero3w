#include <microduck/mic.hpp>
#include <sound/asound.h>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <algorithm>
#include <atomic>
#include <cerrno>
#include <climits>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>
struct MicShm {
    std::atomic<uint64_t> seq;
    std::atomic<uint32_t> active;
    uint32_t pad;
    float ring[65536];
};
static MicShm* open_shm(const char* card) {
    auto path = std::string("/dev/shm/microduck_mic_") + card;
    int fd = ::open(path.c_str(), O_CREAT | O_EXCL | O_RDWR | O_CLOEXEC, 0666);
    if (fd >= 0) {
        if (fchmod(fd, 0666) < 0) { ::close(fd); return nullptr; }
    } else if (errno == EEXIST) {
        fd = ::open(path.c_str(), O_RDWR | O_CLOEXEC);
    }
    if (fd < 0) return nullptr;
    void* map = MAP_FAILED;
    if (ftruncate(fd, sizeof(MicShm)) == 0)
        map = mmap(nullptr, sizeof(MicShm), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    ::close(fd);
    return map == MAP_FAILED ? nullptr : static_cast<MicShm*>(map);
}
static int open_pcm(const char* card, bool& busy) {
    busy = false;
    char link[32];
    auto n = readlink((std::string("/proc/asound/") + card).c_str(), link, sizeof link);
    if (n < 5) return -1;
    auto path = "/dev/snd/pcmC" + std::string(link + 4, n - 4) + "D0c";
    int fd = ::open(path.c_str(), O_RDWR | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) { busy = errno == EBUSY; return -1; }
    if (fcntl(fd, F_SETFL, O_RDWR) < 0) { ::close(fd); return -1; }
    snd_pcm_hw_params hw{};
    for (auto& mask : hw.masks) for (auto& word : mask.bits) word = ~0U;
    for (auto& interval : hw.intervals) interval.max = UINT_MAX;
    auto mask = [&](int param, unsigned value) {
        auto& m = hw.masks[param - SNDRV_PCM_HW_PARAM_FIRST_MASK];
        m = {};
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
    snd_pcm_sw_params sw{};
    sw.tstamp_mode = SNDRV_PCM_TSTAMP_NONE;
    sw.period_step = sw.xfer_align = 1;
    sw.avail_min = 960; sw.start_threshold = 1;
    sw.stop_threshold = 3840; sw.boundary = 3840UL * 1024;
    if (ioctl(fd, SNDRV_PCM_IOCTL_HW_PARAMS, &hw) == 0 &&
        ioctl(fd, SNDRV_PCM_IOCTL_SW_PARAMS, &sw) == 0 && ioctl(fd, SNDRV_PCM_IOCTL_PREPARE) == 0) return fd;
    ::close(fd);
    return -1;
}
static bool transfer(int fd, int32_t* data, size_t frames) {
    while (frames) {
        snd_xferi x{0, data, frames};
        if (ioctl(fd, SNDRV_PCM_IOCTL_READI_FRAMES, &x) == -1) {
            if (errno == EPIPE && ioctl(fd, SNDRV_PCM_IOCTL_PREPARE) == 0) continue;
            return false;
        }
        if (x.result <= 0) return false;
        data += 2 * x.result; frames -= x.result;
    }
    return true;
}
bool Microphone::open(const char* card) {
    close();
    card_ = card;
    auto* s = open_shm(card);
    shm_ = s;
    if (!s) return false;
    bool busy;
    pcm_ = open_pcm(card, busy);
    if (pcm_ < 0) {
        if (!busy) { close(); return false; }
        seq_ = s->seq.load(std::memory_order_acquire);
        return true;
    }
    int32_t discard[1920];
    for (int n = 0; n < 28800; n += 960)
        if (!transfer(pcm_, discard, 960)) { close(); return false; }
    hp_x_ = float(discard[1918] >> 8) / 8388608.0f; hp_y_ = 0; fade_ = true;
    s->active.store(1, std::memory_order_release);
    return true;
}
void Microphone::close() {
    if (pcm_ >= 0) {
        if (shm_) static_cast<MicShm*>(shm_)->active.store(0, std::memory_order_release);
        ::close(pcm_); pcm_ = -1;
    }
    if (shm_) { munmap(shm_, sizeof(MicShm)); shm_ = nullptr; }
}
bool Microphone::read(float* mono, size_t frames) {
    int32_t stereo[1920];
    auto* s = static_cast<MicShm*>(shm_);
    if (!s) return false;
    size_t pos = 0;
    int stalled = 0;
    while (pcm_ < 0 && pos < frames) {
        uint64_t cur = s->seq.load(std::memory_order_acquire);
        if (cur - seq_ > 60000) seq_ = cur - std::min<uint64_t>(cur, 960);
        if (cur > seq_) {
            size_t count = std::min<size_t>(frames - pos, cur - seq_);
            for (size_t i = 0; i < count; ++i) mono[pos+i] = s->ring[(seq_ + i) & 65535];
            seq_ += count; pos += count; stalled = 0;
            continue;
        }
        if (!s->active.load(std::memory_order_acquire) || stalled >= 40) {
            bool busy;
            pcm_ = open_pcm(card_.c_str(), busy);
            if (pcm_ >= 0) {
                if (!transfer(pcm_, stereo, 960)) { close(); return false; }
                hp_x_ = float(stereo[1918] >> 8) / 8388608.0f; hp_y_ = 0; fade_ = true;
                s->active.store(1, std::memory_order_release);
                break;
            }
            if (!busy) return false;
            stalled = 0;
        }
        const timespec ts{0, 5000000};
        if (nanosleep(&ts, nullptr) == -1 && errno == EINTR) return false;
        ++stalled;
    }
    const size_t leader_start = pos;
    while (pos < frames) {
        size_t count = std::min<size_t>(960, frames - pos);
        if (!transfer(pcm_, stereo, count)) return false;
        for (size_t i = 0; i < count; ++i) {
            float x = float(stereo[2*i] >> 8) / 8388608.0f;
            hp_y_ = x - hp_x_ + 0.998f * hp_y_; hp_x_ = x;
            size_t offset = pos - leader_start + i;
            mono[pos+i] = hp_y_ * (fade_ && offset < 480 ? float(offset) / 480 : 1.0f);
        }
        uint64_t w = s->seq.load(std::memory_order_relaxed);
        for (size_t i = 0; i < count; ++i) s->ring[(w + i) & 65535] = mono[pos+i];
        s->seq.store(w + count, std::memory_order_release);
        pos += count;
    }
    fade_ = false;
    return true;
}
static bool save(const char* path, const std::vector<float>& samples) {
    std::ofstream out(path, std::ios::binary);
    auto u32 = [&](uint32_t v) { out.write(reinterpret_cast<char*>(&v), 4); };
    auto u16 = [&](uint16_t v) { out.write(reinterpret_cast<char*>(&v), 2); };
    uint32_t bytes = samples.size() * 2;
    out.write("RIFF", 4); u32(36 + bytes); out.write("WAVEfmt ", 8); u32(16);
    u16(1); u16(1); u32(48000); u32(96000); u16(2); u16(16);
    out.write("data", 4); u32(bytes);
    std::vector<int16_t> pcm(samples.size());
    for (size_t i = 0; i < samples.size(); ++i) pcm[i] = int16_t(std::clamp(samples[i], -1.0f, 1.0f) * 32767);
    out.write(reinterpret_cast<const char*>(pcm.data()), bytes);
    out.close();
    return bool(out);
}
bool Microphone::record_wav(const char* path, float sec) {
    std::vector<float> samples(size_t(sec * RATE));
    return read(samples.data(), samples.size()) && save(path, samples);
}
#ifdef MIC_CLI
int main(int argc, char** argv) {
    bool meter = argc == 2 && std::string(argv[1]) == "meter";
    bool rec = argc >= 2 && argc <= 4 && std::string(argv[1]) == "rec";
    if (!meter && !rec) { std::fputs("usage: micctl rec [sec] [file] | meter\n", stderr); return 1; }
    Microphone mic; if (!mic.open()) return 1;
    std::vector<float> samples(meter ? 4800 : size_t((argc > 2 ? std::atof(argv[2]) : 3) * mic.RATE));
    do {
        if (!mic.read(samples.data(), samples.size())) return 1;
        double sum = 0, peak = 0;
        for (double x : samples) { sum += x*x; peak = std::max(peak, std::abs(x)); }
        std::printf("RMS=%.1f dBFS Peak=%.1f dBFS\n", 10*std::log10(sum/samples.size() + 1e-12), 20*std::log10(peak + 1e-12));
        std::fflush(stdout);
    } while (meter);
    return argc > 3 && !save(argv[3], samples);
}
#endif
