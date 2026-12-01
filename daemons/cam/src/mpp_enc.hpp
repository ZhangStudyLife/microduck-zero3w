#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <rockchip/rk_mpi.h>
#include <rockchip/mpp_buffer.h>

enum class CamCodec : uint8_t { H264, H265, Mjpeg };

struct MppEncConfig {
    uint32_t width, height, hor_stride, ver_stride, fps, bitrate_kbps, quality, gop;
    CamCodec codec;
    bool hflip, vflip;
};

class MppEnc {
public:
    static constexpr int timeout_ms = 500;
    MppEnc() = default;
    ~MppEnc() { close(); }
    MppEnc(const MppEnc&) = delete;
    MppEnc& operator=(const MppEnc&) = delete;

    bool open(const MppEncConfig& config);
    void close();
    bool import_dmabuf(int index, int fd, size_t size);
    bool encode(int buf_index, uint64_t pts_ns, void* out_buf, size_t out_cap,
                size_t& out_size, bool& is_keyframe);
    bool request_keyframe();

private:
    MppCtx ctx_{};
    MppApi* mpi_{};
    MppBufferGroup group_{};
    std::array<MppBuffer, 4> buffers_{};
    MppEncConfig config_{};
};
