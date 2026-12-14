#include <microduck/tof.hpp>

#include <algorithm>
#include <cstring>
#include <fcntl.h>
#include <linux/spi/spidev.h>
#include <sys/ioctl.h>
#include <thread>
#include <unistd.h>

namespace microduck::tof {
namespace {
constexpr size_t register_count = 0x8000;
// Keep each full-duplex SPI_IOC_MESSAGE(1) transfer (2B header + payload) within
// Linux spidev's default 4096-byte bounce buffer. RK3566 spi-rockchip drops
// multi-segment transfers against VL53L8CX, so every transaction must be single-segment.
constexpr size_t header_size = 2;
constexpr size_t max_chunk = 4092;

bool register_range(uint16_t reg, size_t size) {
    return reg < register_count && size <= register_count - reg;
}

bool transfer(int fd, uint32_t speed_hz, std::array<uint8_t, 4096>& tx_buf,
              std::array<uint8_t, 4096>& rx_buf, uint16_t reg, uint8_t* rx,
              const uint8_t* tx, size_t size) {
    if (fd < 0 || !register_range(reg, size)) return false;
    for (size_t offset = 0; offset < size;) {
        const auto count = std::min(size - offset, max_chunk);
        const auto address = static_cast<uint16_t>((reg + offset) | (tx ? 0x8000 : 0));
        tx_buf[0] = static_cast<uint8_t>(address >> 8);
        tx_buf[1] = static_cast<uint8_t>(address);
        if (tx) std::memcpy(tx_buf.data() + header_size, tx + offset, count);
        else std::memset(tx_buf.data() + header_size, 0, count);
        spi_ioc_transfer xfer{};
        xfer.tx_buf = reinterpret_cast<uintptr_t>(tx_buf.data());
        xfer.rx_buf = reinterpret_cast<uintptr_t>(rx_buf.data());
        xfer.len = static_cast<uint32_t>(header_size + count);
        xfer.speed_hz = speed_hz;
        xfer.bits_per_word = 8;
        if (ioctl(fd, SPI_IOC_MESSAGE(1), &xfer) != static_cast<int>(xfer.len)) return false;
        if (rx) std::memcpy(rx + offset, rx_buf.data() + header_size, count);
        offset += count;
    }
    return true;
}
} // namespace

LinuxSpidevTransport::~LinuxSpidevTransport() { close(); }

bool LinuxSpidevTransport::open(const std::string& device, int hz) {
    close();
    if (hz < spi_min_hz || hz > spi_max_hz) return false;
    fd_ = ::open(device.c_str(), O_RDWR | O_CLOEXEC);
    if (fd_ < 0) return false;
    // Both Mode 0 (CPOL=0, CPHA=0) and Mode 3 (CPOL=1, CPHA=1) sample MOSI on
    // SCLK rising edges and launch MISO on falling edges. On RK3566 SPI3 +
    // VL53L8CX, Mode 3 suffers a 1-bit shift after cold power-on (turning reads
    // into writes), whereas Mode 0 matches the idle-low clock reset state cleanly.
    const uint8_t mode = SPI_MODE_0, bits = 8, lsb_first = 0;
    const auto speed = static_cast<uint32_t>(hz);
    if (ioctl(fd_, SPI_IOC_WR_MODE, &mode) < 0 ||
        ioctl(fd_, SPI_IOC_WR_BITS_PER_WORD, &bits) < 0 ||
        ioctl(fd_, SPI_IOC_WR_LSB_FIRST, &lsb_first) < 0 ||
        ioctl(fd_, SPI_IOC_WR_MAX_SPEED_HZ, &speed) < 0) {
        close();
        return false;
    }
    speed_hz_ = speed;
    return true;
}

void LinuxSpidevTransport::close() {
    if (fd_ >= 0) ::close(fd_);
    fd_ = -1;
    speed_hz_ = 0;
}

bool LinuxSpidevTransport::read_regs(uint16_t reg, uint8_t* data, size_t size) {
    return transfer(fd_, speed_hz_, tx_buf_, rx_buf_, reg, data, nullptr, size);
}

bool LinuxSpidevTransport::write_regs(uint16_t reg, const uint8_t* data, size_t size) {
    return transfer(fd_, speed_hz_, tx_buf_, rx_buf_, reg, nullptr, data, size);
}

void LinuxSpidevTransport::sleep_ms(unsigned ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

bool MockSpiTransport::read_regs(uint16_t reg, uint8_t* data, size_t size) {
    if (!open_ || !register_range(reg, size)) return false;
    std::copy_n(registers.data() + reg, size, data);
    return true;
}

bool MockSpiTransport::write_regs(uint16_t reg, const uint8_t* data, size_t size) {
    if (!open_ || !register_range(reg, size)) return false;
    std::copy_n(data, size, registers.data() + reg);
    return true;
}
} // namespace microduck::tof
