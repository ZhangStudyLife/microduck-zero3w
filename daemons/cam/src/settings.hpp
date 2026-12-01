#pragma once
#include <charconv>
#include <cstdint>
#include <string>

enum class CamCodec : uint8_t { H264, H265, Mjpeg };

struct MppEncConfig {
    uint32_t width, height, hor_stride, ver_stride, fps, bitrate_kbps, quality, gop;
    CamCodec codec;
    bool hflip, vflip;
};

inline bool setting(MppEncConfig& c, const std::string& item) {
    auto pos = item.find('=');
    if (pos == std::string::npos) return false;
    auto key = item.substr(0, pos), val = item.substr(pos + 1);
    if (key == "codec") {
        if (val == "h264") c.codec = CamCodec::H264;
        else if (val == "h265") c.codec = CamCodec::H265;
        else if (val == "mjpeg") c.codec = CamCodec::Mjpeg;
        else return false;
        return true;
    }
    if (key == "hflip" || key == "vflip") {
        if (val != "0" && val != "1") return false;
        (key == "hflip" ? c.hflip : c.vflip) = val == "1";
        return true;
    }
    uint32_t n{};
    auto end = val.data() + val.size();
    auto result = std::from_chars(val.data(), end, n);
    if (result.ec != std::errc{} || result.ptr != end) return false;
    if (key == "width" && n >= 64 && n <= 1920 && n % 8 == 0) c.width = n;
    else if (key == "height" && n >= 64 && n <= 1080 && n % 8 == 0) c.height = n;
    else if (key == "fps" && n >= 1 && n <= 30) c.fps = n;
    else if (key == "bitrate_kbps" && n >= 200 && n <= 12000) c.bitrate_kbps = n;
    else if (key == "quality" && n >= 10 && n <= 99) c.quality = n;
    else if (key == "gop" && n >= 1 && n <= 300) c.gop = n;
    else return false;
    return true;
}
