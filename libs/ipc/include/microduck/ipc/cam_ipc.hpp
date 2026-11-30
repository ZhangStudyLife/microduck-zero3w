#pragma once

#include <microduck/ipc/paths.hpp>
#include <cstdint>

inline constexpr uint32_t CAM_RING_SLOTS = 8, CAM_RING_SLOT_SIZE = 512 * 1024;

struct CamStreamInit {
    uint32_t magic = 0x4D43414D, version = 1;
    uint32_t slot_count = CAM_RING_SLOTS, slot_size = CAM_RING_SLOT_SIZE;
};

enum CamFrameFlags : uint32_t {
    CAM_FRAME_KEYFRAME = 1u << 0,
    CAM_FRAME_MJPEG = 1u << 1,
    CAM_FRAME_H265 = 1u << 2,
};

struct CamFrameDesc {
    uint64_t seq, pts_ns;
    uint32_t slot, offset, size, flags;
    uint16_t width, height;
    uint32_t generation;
};
static_assert(sizeof(CamStreamInit) == 16);
static_assert(sizeof(CamFrameDesc) == 40);
