// Build with cam/src/mpp_enc.cpp and -lrockchip_mpp on a Zero 3W. Writes 12 frames per codec.
#include "mpp_enc.hpp"
#include <cassert>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <iostream>
#include <linux/dma-buf.h>
#include <linux/dma-heap.h>
#include <rockchip/mpp_packet.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <vector>

int main() {
    constexpr unsigned width = 640, height = 360, stride = 368;
    constexpr size_t bytes = width * stride * 3 / 2;
    int heap = open("/dev/dma_heap/system", O_RDWR | O_CLOEXEC);
    assert(heap >= 0);
    dma_heap_allocation_data alloc{};
    alloc.len = bytes;
    alloc.fd_flags = O_RDWR | O_CLOEXEC;
    assert(ioctl(heap, DMA_HEAP_IOCTL_ALLOC, &alloc) == 0);
    close(heap);
    auto* nv12 = static_cast<uint8_t*>(mmap(nullptr, bytes, PROT_READ | PROT_WRITE, MAP_SHARED, alloc.fd, 0));
    assert(nv12 != MAP_FAILED);
    dma_buf_sync sync{DMA_BUF_SYNC_START | DMA_BUF_SYNC_WRITE};
    assert(ioctl(alloc.fd, DMA_BUF_IOCTL_SYNC, &sync) == 0);
    for (size_t i = 0; i < width * stride; ++i) nv12[i] = 16 + (i % width) * 219 / width;
    std::memset(nv12 + width * stride, 128, bytes - width * stride);
    sync.flags = DMA_BUF_SYNC_END | DMA_BUF_SYNC_WRITE;
    assert(ioctl(alloc.fd, DMA_BUF_IOCTL_SYNC, &sync) == 0);
    std::vector<uint8_t> packet(512 * 1024);
    for (const auto& test : {std::pair{CamCodec::H264, "sample.h264"},
                             std::pair{CamCodec::H265, "sample.h265"},
                             std::pair{CamCodec::Mjpeg, "sample.mjpeg"}}) {
        MppEnc enc;
        assert(enc.open({width,height,width,stride,30,2000,75,30,test.first,false,false}));
        assert(enc.import_dmabuf(0, alloc.fd, bytes));
        std::ofstream output(test.second, std::ios::binary);
        for (unsigned i = 0; i < 12; ++i) {
            size_t size = 0;
            bool key = false;
            assert(enc.encode(0, i * 33333333ULL, packet.data(), packet.size(), size, key));
            assert(size && (i || key));
            output.write(reinterpret_cast<const char*>(packet.data()), size);
        }
        output.close();
        assert(output);
    }
    munmap(nv12, bytes);
    close(alloc.fd);

    MppCtx ctx{};
    MppApi* mpi{};
    RK_S64 timeout = MppEnc::timeout_ms;
    assert(mpp_create(&ctx, &mpi) == MPP_OK);
    assert(mpi->control(ctx, MPP_SET_OUTPUT_TIMEOUT, &timeout) == MPP_OK);
    assert(mpp_init(ctx, MPP_CTX_ENC, MPP_VIDEO_CodingAVC) == MPP_OK);
    MppPacket empty{};
    auto start = std::chrono::steady_clock::now();
    auto result = mpi->encode_get_packet(ctx, &empty);
    auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start);
    std::cout << "empty output wait " << elapsed.count() << " ms, MPP result " << result << std::endl;
    assert(!empty && (result == MPP_OK || result == MPP_ERR_TIMEOUT));
    assert(elapsed.count() >= timeout / 2 && elapsed.count() <= 2 * timeout);
    mpp_destroy(ctx);
}
