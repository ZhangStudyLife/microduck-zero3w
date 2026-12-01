#pragma once

#include <microduck/ipc/paths.hpp>
#include <cstdint>
#include <cstddef>
#include <cstring>

inline constexpr uint32_t CAM_RING_SLOTS = 8, CAM_RING_SLOT_SIZE = 512 * 1024;
inline constexpr std::size_t CAM_PAYLOAD_BYTES = std::size_t(CAM_RING_SLOTS) * CAM_RING_SLOT_SIZE;
inline constexpr std::size_t CAM_RING_BYTES = CAM_PAYLOAD_BYTES + CAM_RING_SLOTS * sizeof(uint64_t);

struct CamStreamInit {
    uint32_t magic = 0x4D43414D, version = 2;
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

// The mmap is page aligned. A zero stamp means the producer is writing or abandoned this slot.
static_assert(__atomic_always_lock_free(sizeof(uint64_t), nullptr));
inline void cam_begin_slot(uint8_t* ring, uint32_t slot) {
    auto* stamps = reinterpret_cast<uint64_t*>(ring + CAM_PAYLOAD_BYTES);
    __atomic_store_n(stamps + slot, uint64_t{0}, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_RELEASE);
}
inline void cam_publish_slot(uint8_t* ring, uint32_t slot, uint64_t seq) {
    auto* stamps = reinterpret_cast<uint64_t*>(ring + CAM_PAYLOAD_BYTES);
    __atomic_store_n(stamps + slot, seq, __ATOMIC_RELEASE);
}
inline bool cam_slot_matches(const uint8_t* ring, const CamFrameDesc& d) {
    auto* stamps = reinterpret_cast<const uint64_t*>(ring + CAM_PAYLOAD_BYTES);
    return d.seq && __atomic_load_n(stamps + d.slot, __ATOMIC_ACQUIRE) == d.seq;
}
inline bool cam_copy_slot(const uint8_t* ring, const CamFrameDesc& d, uint8_t* out) {
    if (!cam_slot_matches(ring, d)) return false;
    std::memcpy(out, ring + d.offset, d.size);
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    return cam_slot_matches(ring, d);
}
