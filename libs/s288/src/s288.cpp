#include "spi_exchange.hpp"
#include <algorithm>
#include <microduck/s288.hpp>
#include <cmath>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <unistd.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <asm/termbits.h>
#include <linux/spi/spidev.h>
namespace {
constexpr double pi = 3.141592653589793;
using Clock = std::chrono::steady_clock;
uint32_t get(const uint8_t* p, int n) {
    uint32_t v = 0;
    for (int i = 0; i < n; ++i) v |= uint32_t(p[i]) << (8*i);
    return v;
}
void put(uint8_t* p, uint32_t v, int n) {
    for (int i = 0; i < n; ++i) p[i] = uint8_t(v >> (8*i));
}
int64_t signed_get(const uint8_t* p, int n) {
    uint32_t v = get(p,n);
    return (v & (uint32_t(1) << (8*n-1))) ? int64_t(v)-(int64_t(1) << (8*n)) : v;
}
uint32_t crc(const uint8_t* p, int n) {
    uint32_t v = 0xffffffff;
    for (int i = 0; i < n; i += 4) {
        v ^= get(p+i,4);
        for (int bit = 0; bit < 32; ++bit) v = (v << 1) ^ ((v & 0x80000000) ? 0x04c11db7 : 0);
    }
    return v;
}
bool fits(double v, double scale, double low, double high) {
    return std::isfinite(v) && v >= low/scale && v <= high/scale;
}
void encode_spi(const uint8_t tx[20], uint8_t spi[64]) {
    std::memset(spi, 0xff, 64);
    std::memset(spi + 13, 0, 50);
    uint8_t bits[200];
    for (int i = 0; i < 20; ++i) {
        const unsigned frame = 0x200u | (unsigned(tx[i]) << 1);
        for (int b = 0; b < 10; ++b) bits[i * 10 + b] = uint8_t((frame >> b) & 1u);
    }
    auto set = [&](int index, uint8_t value) {
        if (value) spi[13 + index / 8] |= uint8_t(1u << (7 - (index % 8)));
    };
    for (int k = 0; k < 200; ++k) {
        const uint8_t prev = k ? bits[k - 1] : 1u;
        const uint8_t cur = bits[k];
        const uint8_t next = (k + 1 < 200) ? bits[k + 1] : 1u;
        // 12 MHz 2x oversampling (64-byte PL330 DMA): advance the 0->1 release by half a bit
        // (83.3 ns) after consecutive lows to compensate passive open-drain pull-up rise lag
        // while keeping isolated low bits (1-0-1) at full 166.7 ns width.
        const uint8_t second = (!prev && !cur && next) ? 1u : cur;
        set(2 * k, cur);
        set(2 * k + 1, second);
    }
}
ssize_t chunk(int fd, uint8_t* data, size_t size, bool writing, Clock::time_point end) {
    for (;;) {
        auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(end-Clock::now()).count();
        if (ns <= 0) { errno = ETIMEDOUT; return -1; }
        timespec wait{time_t(ns/1000000000), long(ns%1000000000)};
        pollfd p{fd, short(writing ? POLLOUT : POLLIN), 0};
        int ready = ppoll(&p,1,&wait,nullptr);
        if (ready < 0) return -1;
        if (!ready) { errno = ETIMEDOUT; return -1; }
        if (p.revents & (POLLERR|POLLHUP|POLLNVAL)) { errno = EIO; return -1; }
        ssize_t n = writing ? ::write(fd,data,size) : ::read(fd,data,size);
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) continue;
        if (!n) { errno = EIO; return -1; }
        return n;
    }
}
bool transfer(int fd, uint8_t* data, size_t size, bool writing, Clock::time_point end) {
    while (size) {
        ssize_t n = chunk(fd,data,size,writing,end);
        if (n < 0) return false;
        data += n; size -= n;
    }
    return true;
}
bool valid_reply(const uint8_t* p, unsigned id) {
    return p[0] == 0xfc && p[1] == 0xee && (p[2] & 15) == id && get(p + 22, 4) == crc(p + 2, 20);
}
}

bool s288::exchange_spi(int tx_fd, int rx_fd, const uint8_t (&command)[20], uint8_t (&reply)[26],
                        unsigned id, Clock::time_point deadline) {
    uint8_t bits[64];
    encode_spi(command, bits);
    const ssize_t sent = ::write(tx_fd, bits, sizeof bits);
    if (sent != sizeof bits) { if (sent >= 0) errno = EIO; return false; }
    uint8_t buffer[128];
    size_t used = 0, pos = 0;
    for (;;) {
        const auto n = chunk(rx_fd, buffer + used, sizeof buffer - used, false, deadline);
        if (n < 0) return false;
        used += n;
        for (size_t i = 0; i + sizeof command <= used; ++i) {
            if (std::memcmp(buffer + i, command, sizeof command) == 0) {
                pos = std::max(pos, i + sizeof command);
                break;
            }
        }
        while (pos + sizeof reply <= used) {
            if (valid_reply(buffer + pos, id)) {
                std::memcpy(reply, buffer + pos, sizeof reply);
                return true;
            }
            ++pos;
        }
        if (used == sizeof buffer) {
            used -= pos;
            std::memmove(buffer, buffer + pos, used);
            pos = 0;
        }
    }
}
void S288Bus::close() {
    int saved = errno;
    if (tx_fd_ >= 0) ::close(tx_fd_);
    if (rx_fd_ >= 0) ::close(rx_fd_);
    tx_fd_ = rx_fd_ = -1; errno = saved;
}
bool S288Bus::open(const char* rx_device, const char* tx_spi) {
    close();
    const bool use_spi = tx_spi && *tx_spi;
    rx_fd_ = ::open(rx_device,O_RDWR|O_NOCTTY|O_NONBLOCK|O_CLOEXEC);
    if (rx_fd_ < 0) return false;
    termios2 config{};
    if (ioctl(rx_fd_,TCGETS2,&config) < 0) { close(); return false; }
    config.c_iflag = config.c_oflag = config.c_lflag = 0;
    config.c_cflag = BOTHER|CS8|CLOCAL|CREAD;
    // On the HAT open-drain bus, 6.25 Mbps (exact 100 MHz / 16 integer UART4 clock) centers
    // RX sampling inside narrowed low pulses without fractional clock jitter.
    config.c_ispeed = config.c_ospeed = use_spi ? 6250000 : 6000000;
    config.c_cc[VMIN] = config.c_cc[VTIME] = 0;
    if (ioctl(rx_fd_,TCSETS2,&config) < 0) { close(); return false; }
    if (use_spi) {
        tx_fd_ = ::open(tx_spi,O_RDWR|O_CLOEXEC);
        uint8_t mode = 0, bits = 8; uint32_t speed = 12000000;
        if (tx_fd_ < 0 || ioctl(tx_fd_,SPI_IOC_WR_MODE,&mode) < 0 || ioctl(tx_fd_,SPI_IOC_WR_BITS_PER_WORD,&bits) < 0
            || ioctl(tx_fd_,SPI_IOC_WR_MAX_SPEED_HZ,&speed) < 0) { close(); return false; }
    }
    return true;
}
bool S288Bus::valid_command(unsigned id, const S288Command& c) {
    return id <= 14 && c.mode <= 1 && fits(c.torque,256000,-32768,32767)
        && fits(c.speed,2.56/(2*pi),-32768,32767) && fits(c.position,32768/(2*pi),-2147483648.0,2147483647.0)
        && fits(c.kp,1280000,0,32767) && fits(c.kd,128000000,0,32767);
}
bool S288Bus::exchange(unsigned id, const S288Command& c, bool timeout_protection,
                       S288State& s, std::chrono::microseconds wait) {
    if (wait.count() <= 0 || !valid_command(id, c)) { errno = EINVAL; return false; }
    auto end = Clock::now()+wait;
    if (ioctl(rx_fd_,TCFLSH,TCIFLUSH) < 0) return false;
    uint8_t tx[20]{0xfe,0xee}, rx[26];
    tx[2] = uint8_t(id | (c.mode << 4) | (unsigned(timeout_protection) << 7));
    put(tx+4,std::lround(c.torque*256000),2); put(tx+6,std::lround(c.speed*(2.56/(2*pi))),2);
    put(tx+8,std::lround(c.position*(32768/(2*pi))),4);
    put(tx+12,std::lround(c.kp*1280000),2); put(tx+14,std::lround(c.kd*128000000),2);
    put(tx+16,crc(tx,16),4);
    if (tx_fd_ < 0) {
        if (!transfer(rx_fd_,tx,20,true,end) || !transfer(rx_fd_,rx,26,false,end)) return false;
        if (!valid_reply(rx, id)) { errno = EPROTO; return false; }
    } else if (!s288::exchange_spi(tx_fd_, rx_fd_, tx, rx, id, end)) return false;
    s.id = rx[2]&15; s.mode = (rx[2]>>4)&7; s.timeout = rx[2]>>7;
    s.case_temp = int(signed_get(rx+3,1)); s.winding_temp = rx[4]; s.voltage = rx[5]*0.5;
    s.rotor_torque = double(signed_get(rx+6,2))/256000; s.rotor_speed = double(signed_get(rx+8,2))*(2*pi/2.56);
    s.rotor_position = double(signed_get(rx+10,4))*(2*pi/32768);
    s.error = get(rx+14,4); s.output_degrees = (get(rx+18,2)&8191)*(360.0/8192); s.warning = get(rx+18,2)>>13;
    return true;
}
#ifdef S288_CLI
#include <climits>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <thread>
constexpr double RATIO = 70070.0 / 243.0, PI = 3.141592653589793;
static volatile std::sig_atomic_t stop = 0;
int main(int argc, char** argv) {
    using namespace std::chrono_literals;
    const char* cmd = argc > 1 ? argv[1] : "";
    bool scan = !std::strcmp(cmd,"scan"), relax = !std::strcmp(cmd,"stop"), move = !std::strcmp(cmd,"move");
    bool ok = (scan && argc==2) || (relax && (argc==2 || argc==3)) || (move && argc>=4 && argc<=7);
    long id = 0; char* tail; double args[]{0,1.5,0.2,0.08};
    if (ok && argc>2) { id = std::strtol(argv[2],&tail,10); ok = tail!=argv[2] && !*tail && id>=0 && id<=14; }
    for (int j = 3; ok && j < argc; ++j) {
        args[j-3] = std::strtod(argv[j],&tail); ok = tail!=argv[j] && !*tail && std::isfinite(args[j-3]);
    }
    auto [deg,sec,kp_out,kd_out] = args;
    double kp = kp_out/(RATIO*RATIO), kd = kd_out/(RATIO*RATIO);
    if (!ok || sec<=0 || sec*100>INT_MAX || !fits(kp,1280000,0,32767) || !fits(kd,128000000,0,32767)) {
        std::fputs("usage: s288ctl scan | stop [id] | move <id> <delta_deg> [sec=1.5] [kp_out=0.2] [kd_out=0.08]\n",stderr); return 2;
    }
    S288Bus bus; S288State s{}, relaxed{}; std::signal(SIGINT,[](int){ stop = 1; });
    if (!bus.open()) { std::perror("open"); return 1; }
    if (!move) {
        for (unsigned i = unsigned(id), last = argc==3 ? unsigned(id) : 14u; i <= last && !stop; ++i) {
            if (bus.exchange(i,S288Command{1},false,s,10ms))
                std::printf("id=%u V=%.1fV temp=%d/%uC out=%.2fdeg rotor=%.3frad err=0x%x\n",i,s.voltage,s.case_temp,s.winding_temp,s.output_degrees,s.rotor_position,s.error);
            else if (relax && argc==3) { std::fprintf(stderr,"id=%u: %s\n",i,std::strerror(errno)); ok = false; }
        }
        return ok ? 0 : 1;
    }
    if (!bus.exchange(id,S288Command{1},false,s,15ms)) { std::perror("initial state"); return 1; }
    double q0 = s.rotor_position, dq = deg*(PI/180.0)*RATIO;
    std::printf("start out_deg=%.2f rotor_rad=%.3f\n",s.output_degrees,q0);
    int steps = sec*100 < 1 ? 1 : int(sec*100);
    for (long long k = 1; k <= steps+20LL && !stop; ++k) {
        auto next = Clock::now()+10ms;
        double q = q0 + dq*(k<steps ? double(k)/steps : 1.0);
        if (!bus.exchange(id,{1,0,0,q,kp,kd},true,s,8ms)) { std::perror("move"); ok = false; break; }
        std::this_thread::sleep_until(next);
    }
    if (!bus.exchange(id,S288Command{1},false,relaxed,15ms)) { std::perror("relax"); ok = false; }
    std::printf("end out_deg=%.2f rotor_rad=%.3f travel_deg=%.2f\n",s.output_degrees,s.rotor_position,(s.rotor_position-q0)/RATIO*(180.0/PI));
    return ok ? 0 : 1;
}
#endif
