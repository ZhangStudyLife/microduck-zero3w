#include <microduck/at32_imu.hpp>
#include <microduck/mic.hpp>
#include <sys/stat.h>
#include <microduck/ipc/cam_ipc.hpp>
#include <microduck/s288.hpp>
#include "audio_queue.hpp"
#include "spi_exchange.hpp"
#include <limits>
#include <sys/socket.h>
#include <algorithm>
#include <array>
#include <cassert>
#include <cerrno>
#include <chrono>
#include <poll.h>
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

static void mic_shm_mode() {
    const auto card = "ctest-" + std::to_string(getpid());
    const auto path = "/dev/shm/microduck_mic_" + card;
    Microphone mic;
    const auto mask = umask(0077);
    assert(!mic.open(card.c_str())); // No ALSA device. The ring is created before PCM lookup.
    umask(mask);
    struct stat info{};
    assert(stat(path.c_str(), &info) == 0 && (info.st_mode & 0777) == 0666);
    assert(chmod(path.c_str(), 0660) == 0);
    assert(!mic.open(card.c_str()));
    assert(stat(path.c_str(), &info) == 0 && (info.st_mode & 0777) == 0660);
    assert(unlink(path.c_str()) == 0);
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
    assert(!imu.received_bytes());
    assert(imu.open(pty.path));
    const std::array<uint8_t, 28> good{0xa5,0x5a,1,18,17,0,0,0,0xd2,4,0,0,1,1,0,0,
        0xc0,0x3f,0,0,0,0xc0,0,0,0x40,0x40,9,0x1d};
    // CRC-16/CCITT wire values for each payload, including the malformed ones.
    auto reject_then_recover = [&](uint8_t length, uint8_t mask, uint16_t crc) {
        std::vector<uint8_t> frame(good.begin(), good.end() - 2);
        frame[3] = length;
        frame[13] = mask;
        frame.resize(8 + length);
        frame.push_back(static_cast<uint8_t>(crc));
        frame.push_back(static_cast<uint8_t>(crc >> 8));
        frame.insert(frame.end(), good.begin(), good.begin() + 7);
        assert(write(pty.master, frame.data(), frame.size()) == static_cast<ssize_t>(frame.size()));
        At32ImuState state{};
        assert(!imu.read(state, 20) && errno == ETIMEDOUT && !state.valid());
        assert(write(pty.master, good.data() + 7, good.size() - 7) == sizeof(good) - 7);
        assert(imu.read(state, 200) && state.valid() && state.seq == 17 && state.time_us == 1234);
        assert((state.euler_deg == std::array<float, 3>{1.5f, -2.0f, 3.0f}));
    };
    reject_then_recover(18, 1, 0x1c09); // Wrong CRC.
    reject_then_recover(5, 1, 0xdf5a);  // Missing mask.
    reject_then_recover(17, 1, 0xdde0); // Truncated Euler group.
    reject_then_recover(19, 1, 0xfd9f); // Extra byte after the group.
    reject_then_recover(6, 0x00, 0x1868);
    reject_then_recover(6, 0x10, 0x0a59);

    // Discard bytes both in the serial driver's input queue and in the frame parser.
    At32ImuState fresh{};
    assert(write(pty.master, good.data(), 7) == 7);
    assert(!imu.read(fresh, 20) && errno == ETIMEDOUT);
    assert(write(pty.master, good.data() + 7, good.size() - 7) == sizeof(good) - 7);
    assert(write(pty.master, good.data(), good.size()) == sizeof(good));
    pollfd queued{imu.native_handle(), POLLIN, 0};
    assert(poll(&queued, 1, 200) == 1 && (queued.revents & POLLIN));
    assert(imu.discard_input());
    assert(!imu.read(fresh, 20) && errno == ETIMEDOUT);
    assert(write(pty.master, good.data(), good.size()) == sizeof(good));
    assert(imu.read(fresh, 200) && fresh.seq == 17);

    // Capture the actual request and echo its sequence into a checksum-valid reply.
    auto wire_crc = [](const uint8_t* bytes, std::size_t count) {
        uint16_t crc = 0xffff;
        while (count--) {
            crc ^= uint16_t(*bytes++) << 8;
            for (int bit = 0; bit < 8; ++bit) crc = (crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0);
        }
        return crc;
    };
    std::thread peer([&] {
        for (const uint8_t op : {13, 1}) {
            std::array<uint8_t, 11> request{};
            for (std::size_t got = 0; got < request.size();) {
                const auto n = read(pty.master, request.data() + got, request.size() - got);
                assert(n > 0);
                got += n;
            }
            const uint8_t type = op == 13 ? 0x10 : 0x20;
            assert(request[0] == 0xa5 && request[1] == 0x5a && request[2] == type && request[3] == 1);
            assert(request[8] == op && wire_crc(request.data() + 2, 7) == (request[9] | (request[10] << 8)));
            std::vector<uint8_t> reply(request.begin(), request.begin() + 9);
            reply[2]++;
            reply[3] = op == 13 ? 14 : 26;
            reply.insert(reply.end(), {0, 0x49, 0x4d, 0x55, 0x32, 64,0,0,0, 42,0,0,0});
            if (op == 1) reply.insert(reply.end(), {32,0,0,0, 63,0,0,0, 41,0,0,0});
            const auto crc = wire_crc(reply.data() + 2, reply.size() - 2);
            reply.push_back(uint8_t(crc));
            reply.push_back(uint8_t(crc >> 8));
            assert(write(pty.master, reply.data(), reply.size()) == ssize_t(reply.size()));
        }
    });
    At32ImuFirmware running;
    assert(imu.firmware(running) == 0 && running.size == 64 && running.crc == 42);
    At32ImuBootState boot;
    assert(imu.boot_info(boot) == 0 && boot.staged.size == 64 && boot.staged.crc == 42 &&
           boot.next == 32 && boot.active.size == 63 && boot.active.crc == 41);
    peer.join();
}

static constexpr uint8_t command[20]{0xfe,0xee,0x92,0,0,1,0,0,0,0,0,0,0,0,0,0,0xda,0x77,0x86,0xb1};
static constexpr std::array<uint8_t, 26> feedback{0xfc,0xee,0x92,0xfb,32,24,0,0xff,0,0,0,0,0,0,
    5,0,0,0,0,8,0,0,0x89,0x1f,0x7f,0x94};

static void s288_spi() {
    int tx[2], rx[2];
    assert(pipe(tx) == 0 && socketpair(AF_UNIX, SOCK_SEQPACKET, 0, rx) == 0);
    std::thread peer([&] {
        uint8_t bits[64];
        assert(read(tx[0], bits, sizeof bits) == sizeof bits);
        assert(std::all_of(bits, bits + 13, [](uint8_t b) { return b == 0xff; }) && bits[63] == 0xff);
        auto spi_bit = [&](int n) { return (bits[13 + n/8] >> (7 - n%8)) & 1; };
        uint8_t uart[200];
        for (int i = 0; i < 20; ++i) {
            const unsigned frame = 0x200u | (unsigned(command[i]) << 1);
            for (int b = 0; b < 10; ++b) uart[i * 10 + b] = uint8_t((frame >> b) & 1u);
        }
        int pre_emphasized = 0, isolated_zeros = 0;
        for (int k = 0; k < 200; ++k) {
            const int prev = k ? uart[k - 1] : 1;
            const int cur = uart[k];
            const int next = (k + 1 < 200) ? uart[k + 1] : 1;
            const int expected_second = (!prev && !cur && next) ? 1 : cur;
            if (!prev && !cur && next) ++pre_emphasized;
            if (prev && !cur && next) ++isolated_zeros;
            assert(spi_bit(2 * k) == cur && spi_bit(2 * k + 1) == expected_second);
        }
        assert(pre_emphasized > 0 && isolated_zeros > 0);
        // A stale valid reply precedes our echo. Only the split reply following it counts.
        std::array<uint8_t, 128> window{};
        std::copy(feedback.begin(), feedback.end(), window.begin());
        std::copy(std::begin(command), std::end(command), window.begin()+30);
        std::copy_n(feedback.begin(), 10, window.end()-10);
        assert(write(rx[0], window.data(), window.size()) == sizeof window);
        assert(write(rx[0], feedback.data()+10, 16) == 16);
    });
    uint8_t reply[26];
    assert(s288::exchange_spi(tx[1], rx[1], command, reply, 2, std::chrono::steady_clock::now()+1s));
    peer.join();
    assert(std::equal(feedback.begin(), feedback.end(), reply));
    uint8_t leftover;
    assert(recv(rx[1], &leftover, 1, MSG_DONTWAIT) == -1 && errno == EAGAIN);
    for (int fd : {tx[0], tx[1], rx[0], rx[1]}) close(fd);
}

static void s288_serial() {
    Pty pty;
    S288Bus bus;
    assert(bus.open(pty.path, nullptr));
    auto response = feedback;
    std::thread peer([&] {
        for (int attempt = 0; attempt < 2; ++attempt) {
            std::array<uint8_t, 20> request{};
            for (size_t n = 0; n < request.size();) {
                auto count = read(pty.master, request.data() + n, request.size() - n);
                assert(count > 0);
                n += count;
            }
            assert(std::equal(request.begin(), request.end(), command));
            if (attempt) response.back() ^= 1;
            assert(write(pty.master, response.data(), response.size()) == sizeof(response));
        }
    });
    S288State state{};
    assert(bus.exchange(2, {1, 0.001}, true, state, 1s));
    assert(state.id == 2 && state.timeout == 1 && state.case_temp == -5 &&
           state.voltage == 12 && state.output_degrees == 90 && state.error == 5);
    state.id = 12;
    for (auto member : {&S288Command::torque, &S288Command::speed, &S288Command::position,
                        &S288Command::kp, &S288Command::kd}) {
        for (double bad : {std::numeric_limits<double>::quiet_NaN(), std::numeric_limits<double>::infinity(),
                           -std::numeric_limits<double>::infinity(), 1.0e12, -1.0e12}) {
            S288Command invalid{};
            invalid.*member = bad;
            assert(!bus.exchange(2, invalid, true, state, 1s) && errno == EINVAL && state.id == 12);
        }
    }
    assert(!bus.exchange(15, {}, true, state, 1s) && errno == EINVAL);
    assert(!bus.exchange(2, {2}, true, state, 1s) && errno == EINVAL);
    assert(!bus.exchange(2, {}, true, state, 0us) && errno == EINVAL);
    assert(!bus.exchange(2, {1, 0.001}, true, state, 1s) && errno == EPROTO && state.id == 12);
    peer.join();
}

int main(int argc, char** argv) {
    assert(argc == 2);
    std::string_view scenario = argv[1];
    if (scenario == "camera-ring") camera_ring();
    else if (scenario == "mic-shm-mode") mic_shm_mode();
    else if (scenario == "asr-queues") asr_queues();
    else if (scenario == "imu-serial") imu_serial();
    else if (scenario == "s288-spi") s288_spi();
    else if (scenario == "s288-serial") s288_serial();
    else return 2;
}
