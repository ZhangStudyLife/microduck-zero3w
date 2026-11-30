#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

struct CamConfig {
    uint32_t width = 1280, height = 720;
    uint32_t hor_stride{}, ver_stride{}, sizeimage{}; // configure 后由驱动回填
};

struct CamBuffer {
    int dmabuf_fd = -1;
    void* data = nullptr;
    size_t size{};
};

struct CamFrame {
    uint32_t index{}, bytes_used{};
    uint64_t pts_ns{};
    bool damaged{};
    CamBuffer buffer; // 由 Cam 持有，release 之前可读取图像
};

class Cam {
public:
    Cam() = default;
    ~Cam() { close(); }
    Cam(const Cam&) = delete;
    Cam& operator=(const Cam&) = delete;

    bool open(const char* device = "/dev/video-camera0");
    bool configure(const CamConfig& config);
    bool start();
    bool stop();
    void close();
    bool grab(CamFrame& frame, int timeout_ms = 200);
    bool release(const CamFrame& frame);
    int native_handle() const { return fd_; }
    const CamConfig& active_config() const { return config_; }
    unsigned buffer_count() const { return count_; }
    const CamBuffer& buffer(unsigned index) const { return buffers_[index]; }

private:
    bool allocate_buffers();
    bool queue(unsigned index);
    void unmap_buffers();
    int fd_ = -1;
    bool streaming_ = false;
    unsigned count_ = 0;
    CamConfig config_{};
    std::array<CamBuffer, 4> buffers_{};
};
