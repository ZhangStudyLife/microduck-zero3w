#include "cam.hpp"

#include <cerrno>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

namespace {
constexpr auto capture = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;

bool fail(int error) {
    errno = error;
    return false;
}

v4l2_buffer descriptor(v4l2_plane& plane, unsigned index = 0) {
    v4l2_buffer buf{};
    buf.type = capture;
    buf.memory = V4L2_MEMORY_MMAP;
    buf.index = index;
    buf.length = 1;
    buf.m.planes = &plane;
    return buf;
}
} // namespace

bool Cam::open(const char* device) {
    if (fd_ >= 0) return fail(EBUSY);
    fd_ = ::open(device, O_RDWR | O_NONBLOCK | O_CLOEXEC);
    return fd_ >= 0;
}

void Cam::unmap_buffers() {
    for (auto& b : buffers_) {
        if (b.data) munmap(b.data, b.size);
        if (b.dmabuf_fd >= 0) ::close(b.dmabuf_fd);
        b = {};
    }
    count_ = 0;
}

void Cam::close() {
    if (fd_ < 0) return;
    const int saved = errno;
    stop();
    unmap_buffers();
    ::close(fd_);
    fd_ = -1;
    streaming_ = false;
    errno = saved;
}

bool Cam::configure(const CamConfig& config) {
    if (fd_ < 0) return fail(EBADF);
    if (streaming_) return fail(EBUSY);
    const auto w = config.width, h = config.height;
    if (w < 64 || w > 1920 || h < 64 || h > 1080 || w % 8 || h % 8) return fail(EINVAL);
    if (count_) {
        unmap_buffers();
        v4l2_requestbuffers req{};
        req.type = capture;
        req.memory = V4L2_MEMORY_MMAP;
        if (ioctl(fd_, VIDIOC_REQBUFS, &req) < 0) { close(); return false; }
    }

    v4l2_selection sel{};
    sel.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    sel.target = V4L2_SEL_TGT_CROP;
    sel.r.width = 1920;
    sel.r.height = 1080;
    if (w * 1080 <= h * 1920) sel.r.width = (1080 * w / h) & ~1u;
    else sel.r.height = (1920 * h / w) & ~1u;
    sel.r.left = ((1920 - sel.r.width) / 2) & ~1u;
    sel.r.top = ((1080 - sel.r.height) / 2) & ~1u;
    if (ioctl(fd_, VIDIOC_S_SELECTION, &sel) < 0) return false;

    v4l2_format fmt{};
    fmt.type = capture;
    auto& pix = fmt.fmt.pix_mp;
    pix.width = w;
    pix.height = h;
    pix.pixelformat = V4L2_PIX_FMT_NV12;
    pix.field = V4L2_FIELD_NONE;
    pix.num_planes = 1;
    if (ioctl(fd_, VIDIOC_S_FMT, &fmt) < 0) return false;
    if (pix.pixelformat != V4L2_PIX_FMT_NV12 || pix.num_planes != 1) return fail(EPROTO);
    config_ = {pix.width, pix.height, pix.plane_fmt[0].bytesperline,
               pix.height, pix.plane_fmt[0].sizeimage};
    if (allocate_buffers()) return true;
    close();
    return false;
}

bool Cam::allocate_buffers() {
    v4l2_requestbuffers req{};
    req.type = capture;
    req.memory = V4L2_MEMORY_MMAP;
    req.count = buffers_.size();
    if (ioctl(fd_, VIDIOC_REQBUFS, &req) < 0) return false;
    if (req.count != buffers_.size()) return fail(ENOBUFS);
    count_ = req.count;
    for (unsigned i = 0; i < count_; ++i) {
        v4l2_plane plane{};
        auto buf = descriptor(plane, i);
        if (ioctl(fd_, VIDIOC_QUERYBUF, &buf) < 0) return false;
        void* ptr = mmap(nullptr, plane.length, PROT_READ | PROT_WRITE, MAP_SHARED,
                         fd_, plane.m.mem_offset);
        if (ptr == MAP_FAILED) return false;
        auto& b = buffers_[i];
        b.data = ptr;
        b.size = plane.length;
        v4l2_exportbuffer exp{};
        exp.type = capture;
        exp.index = i;
        exp.flags = O_CLOEXEC;
        if (ioctl(fd_, VIDIOC_EXPBUF, &exp) < 0) return false;
        b.dmabuf_fd = exp.fd;
    }
    return true;
}

bool Cam::queue(unsigned index) {
    v4l2_plane plane{};
    auto buf = descriptor(plane, index);
    return ioctl(fd_, VIDIOC_QBUF, &buf) == 0;
}

bool Cam::start() {
    if (streaming_) return fail(EBUSY);
    if (!count_) return fail(EINVAL);
    for (unsigned i = 0; i < count_; ++i) {
        if (!queue(i)) { close(); return false; }
    }
    auto type = capture;
    if (ioctl(fd_, VIDIOC_STREAMON, &type) < 0) { close(); return false; }
    streaming_ = true;
    return true;
}

bool Cam::stop() {
    if (!streaming_) return true;
    auto type = capture;
    if (ioctl(fd_, VIDIOC_STREAMOFF, &type) < 0) return false;
    streaming_ = false;
    return true;
}

bool Cam::grab(CamFrame& frame, int timeout_ms) {
    if (!streaming_) return fail(EINVAL);
    if (timeout_ms != 0) {
        pollfd p{fd_, POLLIN, 0};
        const int ready = poll(&p, 1, timeout_ms);
        if (ready < 0) return false;
        if (!ready) return fail(ETIMEDOUT);
    }
    v4l2_plane plane{};
    auto buf = descriptor(plane);
    if (ioctl(fd_, VIDIOC_DQBUF, &buf) < 0) return false;
    if (buf.index >= count_) return fail(EPROTO);
    const uint64_t pts = uint64_t(buf.timestamp.tv_sec) * 1000000000 + buf.timestamp.tv_usec * 1000ULL;
    frame = {buf.index, plane.bytesused, pts, bool(buf.flags & V4L2_BUF_FLAG_ERROR), buffers_[buf.index]};
    return true;
}

bool Cam::release(const CamFrame& frame) {
    if (!streaming_ || frame.index >= count_) return fail(EINVAL);
    return queue(frame.index);
}
