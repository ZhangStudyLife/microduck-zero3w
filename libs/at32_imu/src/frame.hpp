#pragma once
#include <microduck/at32_imu.hpp>
#include <cstring>

namespace imu_frame {
using Byte = std::uint8_t;
inline std::uint32_t u32(const Byte* data) {
    return std::uint32_t(data[0]) | (std::uint32_t(data[1]) << 8) |
           (std::uint32_t(data[2]) << 16) | (std::uint32_t(data[3]) << 24);
}
inline float f32(const Byte* data) {
    const auto bits = u32(data);
    float value;
    std::memcpy(&value, &bits, sizeof(bits));
    return value;
}
inline std::uint16_t crc16(const Byte* data, std::size_t size) {
    std::uint16_t crc = 0xffff;
    while (size--) {
        crc ^= std::uint16_t(*data++) << 8;
        for (int bit = 0; bit < 8; ++bit)
            crc = (crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0);
    }
    return crc;
}

inline bool decode(const Byte* frame, At32ImuState& state) {
    const Byte* payload = frame + 8;
    At32ImuState sample{};
    sample.seq = u32(frame + 4);

    if (frame[2] == 0x12 && frame[3] == 56 && u32(payload) == 1) {
        sample.boot_error = u32(payload + 4);
        sample.sensor_phase = u32(payload + 12);
        sample.sensor_error = u32(payload + 16);
        sample.flags = u32(payload + 44);
        state = sample;
        return true;
    }
    if (frame[2] != 0x01 || frame[3] < 6) return false;

    sample.time_us = u32(payload);
    sample.flags = payload[4];
    sample.mask = payload[5];
    if (sample.mask == 0 || sample.mask > 0x0f) return false;

    float* groups[] = {
        sample.euler_deg.data(), sample.quaternion.data(),
        sample.raw.data(), sample.filtered.data()
    };
    constexpr std::ptrdiff_t sizes[] = {3, 4, 6, 6};
    const Byte* cursor = payload + 6;
    const Byte* end = payload + frame[3];
    for (int group = 0; group < 4; ++group) {
        if (!(sample.mask & (1 << group))) continue;
        if (end - cursor < sizes[group] * 4) return false;
        for (int i = 0; i < sizes[group]; ++i, cursor += 4)
            groups[group][i] = f32(cursor);
    }
    if (cursor != end) return false;
    state = sample;
    return true;
}
inline bool decode_imu_frame(const Byte* data, std::size_t size, At32ImuState& state) {
    return size>=10 && data[0]==0xa5 && data[1]==0x5a && data[2]==1 &&
        size==std::size_t(data[3])+10 && crc16(data+2,size-4)==(data[size-2] | data[size-1]<<8) &&
        decode(data,state);
}
} // namespace imu_frame
