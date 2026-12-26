#pragma once
#include "rpc.hpp"

namespace microduck::bridge::wire {
// Only the daemon opens this file descriptor. No locks, heap allocation or JSON
// in the serial drive/sample path.
class Device {
  public:
    explicit Device(std::string path);
    ~Device();
    Device(const Device&) = delete;
    Device& operator=(const Device&) = delete;
    void connect();
    int fd() const { return fd_; }
    void close_port();
    Identity discover(uint32_t preferred = 0);
    Identity version();
    Identity hello(std::chrono::milliseconds timeout = 80ms);
    Identity baud(uint32_t next);
    Report status();
    Frame information(uint8_t op);
    Calibration calibration();
    Imu latest();
    Status control(uint8_t op, uint8_t arg = 0);
    bool buffered() const { return begin_ < end_; }
    void drain();
    void begin(unsigned seconds);
    void stop();
    const Group& first() const { return latest_group_; }
    Group drive(const Target*, std::size_t count, bool with_imu);
    Group motors();
    bool driving() const { return lease_ != 0; }
    Identity upgrade(const Package&, bool recovery, bool allow, const Progress&);
    Counters counters() const;
    std::function<void(const Frame&, const Imu&)> on_sample;
    std::function<void(const Group&)> on_group;
    uint32_t rate() const { return baud_; }

  private:
    std::string path_;
    int fd_ = -1;
    uint32_t baud_ = default_baud, serial_ = 0, token_ = 0, lease_ = 0, cmd_ = 0, origin_ = 0,
             stream_seq_ = 0;
    bool have_seq_ = false;
    Group latest_group_{};
    Counters counts_{};
    Decoder decoder_;
    std::array<uint8_t, 4096> input_{};
    std::size_t begin_ = 0, end_ = 0;
    void set_rate(uint32_t baud);
    void flush();
    bool pop(Frame&);
    void receive(const Frame&);
    uint32_t next();
    Frame transfer(uint8_t kind, const uint8_t* p, std::size_t len, uint32_t id,
                   std::chrono::microseconds timeout = 80000us, uint8_t reply = 0);
    std::array<uint32_t, 6> boot(const uint8_t* bytes, std::size_t length);
    Identity confirm(const Package&, uint32_t target, uint32_t generation, bool allow);
};
} // namespace microduck::bridge::wire
