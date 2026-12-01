#include <microduck/at32_imu.hpp>
#include <microduck/ipc/cam_ipc.hpp>
#include <microduck/s288.hpp>
#include "audio_queue.hpp"
#include <algorithm>
#include <array>
#include <cassert>
#include <cerrno>
#include <chrono>
#include <pty.h>
#include <string_view>
#include <sys/mman.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <vector>

using namespace std::chrono_literals;

static void camera_ring() {
    auto* ring = static_cast<uint8_t*>(mmap(nullptr, CAM_RING_BYTES, PROT_READ | PROT_WRITE,
                                            MAP_SHARED | MAP_ANONYMOUS, -1, 0));
    assert(ring != MAP_FAILED);
    std::vector<uint8_t> copy(CAM_RING_SLOT_SIZE);
    int notices[2];
    assert(pipe(notices) == 0);
    pid_t producer = fork();
    assert(producer >= 0);
    if (!producer) {
        close(notices[0]);
        for (uint64_t seq = 1; seq <= 256; ++seq) {
            uint32_t slot = (seq - 1) % CAM_RING_SLOTS;
            CamFrameDesc d{seq, 0, slot, slot * CAM_RING_SLOT_SIZE, CAM_RING_SLOT_SIZE, 0, 0, 0, 1};
            cam_begin_slot(ring, slot);
            std::memset(ring + d.offset, seq % 251, d.size);
            cam_publish_slot(ring, slot, seq);
            assert(write(notices[1], &d, sizeof(d)) == sizeof(d));
        }
        _exit(0);
    }
    close(notices[1]);
    unsigned accepted = 0;
    CamFrameDesc d{}, last{};
    while (read(notices[0], &d, sizeof(d)) == sizeof(d)) {
        if (cam_copy_slot(ring, d, copy.data())) {
            assert(std::all_of(copy.begin(), copy.end(), [&](uint8_t v) { return v == d.seq % 251; }));
            ++accepted;
        }
        last = d;
    }
    int status;
    assert(waitpid(producer, &status, 0) == producer && WIFEXITED(status) && !WEXITSTATUS(status));
    assert(accepted && last.seq == 256 && cam_copy_slot(ring, last, copy.data()));
    auto stale = last;
    stale.seq -= CAM_RING_SLOTS;
    assert(!cam_copy_slot(ring, stale, copy.data()));
    cam_begin_slot(ring, last.slot);
    assert(!cam_copy_slot(ring, last, copy.data()));
    close(notices[0]);
    munmap(ring, CAM_RING_BYTES);
}

static void asr_queues() {
    using namespace microduck::speech;
    AudioSendQueue send;
    assert(send.fits(max_audio_frames) && !send.fits(max_audio_frames + 1));
    send.push("audio", max_audio_frames);
    auto writing = send.take();
    assert(send.empty() && !send.fits(1) && send.fits(0));
    send.push("finish", 0);
    send.sent(writing.frames);
    assert(send.fits(max_audio_frames) && send.take().bytes == "finish");
    send.push("interrupted", 123);
    send.take();
    send = {};
    assert(send.empty() && send.fits(max_audio_frames));

    std::deque<float> local{1, 2};
    std::vector<int16_t> pcm(max_audio_frames + 3, 128);
    pcm[3] = -32768;
    assert(append_local_audio(local, pcm.data(), pcm.size()) == 5);
    assert(local.size() == max_audio_frames && local.front() == -1.0f);
    assert(append_local_audio(local, pcm.data(), 1) == 1 && local.front() == 128 / 32768.0f);
}

struct Pty {
    int master, slave;
    char path[128]{};
    Pty() { assert(openpty(&master, &slave, path, nullptr, nullptr) == 0); }
    ~Pty() { close(master); close(slave); }
};

static void imu_serial() {
    Pty pty;
    At32Imu imu;
    assert(imu.open(pty.path));
    const std::array<uint8_t, 28> good{0xa5,0x5a,1,18,17,0,0,0,0xd2,4,0,0,1,1,0,0,
        0xc0,0x3f,0,0,0,0xc0,0,0,0x40,0x40,9,0x1d};
    auto bad = good;
    bad.back() ^= 1;
    assert(write(pty.master, bad.data(), bad.size()) == sizeof(bad));
    assert(write(pty.master, good.data(), 7) == 7);
    At32ImuState state{};
    assert(!imu.read(state, 20) && errno == ETIMEDOUT && !state.valid());
    assert(write(pty.master, good.data() + 7, good.size() - 7) == sizeof(good) - 7);
    assert(imu.read(state, 200) && state.valid() && state.seq == 17 && state.time_us == 1234);
    assert((state.euler_deg == std::array<float, 3>{1.5f, -2.0f, 3.0f}));
}

static void s288_serial() {
    Pty pty;
    S288Bus bus;
    assert(bus.open(pty.path, nullptr));
    const std::array<uint8_t, 20> command{0xfe,0xee,0x92,0,0,1,0,0,0,0,0,0,0,0,0,0,0xda,0x77,0x86,0xb1};
    std::array<uint8_t, 26> response{0xfc,0xee,0x92,0xfb,32,24,0,0xff,0,0,0,0,0,0,
        5,0,0,0,0,8,0,0,0x89,0x1f,0x7f,0x94};
    std::thread peer([&] {
        for (int attempt = 0; attempt < 2; ++attempt) {
            std::array<uint8_t, 20> request{};
            for (size_t n = 0; n < request.size();) {
                auto count = read(pty.master, request.data() + n, request.size() - n);
                assert(count > 0);
                n += count;
            }
            assert(request == command);
            if (attempt) response.back() ^= 1;
            assert(write(pty.master, response.data(), response.size()) == sizeof(response));
        }
    });
    S288State state{};
    assert(bus.exchange(2, {1, 0.001}, true, state, 1s));
    assert(state.id == 2 && state.timeout == 1 && state.case_temp == -5 &&
           state.voltage == 12 && state.output_degrees == 90 && state.error == 5);
    state.id = 12;
    assert(!bus.exchange(2, {1, 0.001}, true, state, 1s) && errno == EPROTO && state.id == 12);
    peer.join();
}

int main(int argc, char** argv) {
    assert(argc == 2);
    std::string_view scenario = argv[1];
    if (scenario == "camera-ring") camera_ring();
    else if (scenario == "asr-queues") asr_queues();
    else if (scenario == "imu-serial") imu_serial();
    else if (scenario == "s288-serial") s288_serial();
    else return 2;
}
