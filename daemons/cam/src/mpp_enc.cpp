#include "mpp_enc.hpp"

#include <cerrno>
#include <cstring>
#include <rockchip/mpp_frame.h>
#include <rockchip/mpp_meta.h>
#include <rockchip/mpp_packet.h>
#include <rockchip/rk_venc_cfg.h>
#include <rockchip/rk_venc_rc.h>

namespace {
bool fail(int error) {
    errno = error;
    return false;
}

bool configure(MppCtx ctx, MppApi* mpi, const MppEncConfig& c, MppCodingType coding) {
    MppEncCfg cfg{};
    if (mpp_enc_cfg_init(&cfg) != MPP_OK) return false;
    MPP_RET result = mpi->control(ctx, MPP_ENC_GET_CFG, cfg);
    auto set = [&](const char* name, RK_S32 value) {
        if (result == MPP_OK) result = mpp_enc_cfg_set_s32(cfg, name, value);
    };
    set("prep:width", c.width);
    set("prep:height", c.height);
    set("prep:hor_stride", c.hor_stride);
    set("prep:ver_stride", c.ver_stride);
    set("prep:format", MPP_FMT_YUV420SP);
    set("codec:type", coding);
    const bool video = coding != MPP_VIDEO_CodingMJPEG;
    if (video) {
        set("prep:mirroring", c.hflip);
        set("prep:flip", c.vflip);
        const int bps = c.bitrate_kbps * 1000;
        set("rc:mode", MPP_ENC_RC_MODE_CBR);
        set("rc:bps_target", bps);
        set("rc:bps_max", bps * 17 / 16);
        set("rc:bps_min", bps * 15 / 16);
        set("rc:fps_in_flex", 0);
        set("rc:fps_in_num", c.fps);
        set("rc:fps_in_denorm", 1);
        set("rc:fps_out_flex", 0);
        set("rc:fps_out_num", c.fps);
        set("rc:fps_out_denorm", 1);
        set("rc:gop", c.gop);
    }
    if (coding == MPP_VIDEO_CodingAVC) {
        set("h264:profile", 77);
        set("h264:cabac_en", 1);
        set("h264:trans8x8", 0);
        set("h264:level", 40);
    } else if (coding == MPP_VIDEO_CodingHEVC) {
        set("h265:profile", 1);
        set("h265:tier", 0);
        set("h265:level", 120);
    } else {
        set("rc:mode", MPP_ENC_RC_MODE_FIXQP);
        set("jpeg:q_factor", c.quality);
        set("jpeg:qf_max", 99);
        set("jpeg:qf_min", 1);
    }
    if (result == MPP_OK) result = mpi->control(ctx, MPP_ENC_SET_CFG, cfg);
    mpp_enc_cfg_deinit(cfg);
    if (result != MPP_OK || !video) return result == MPP_OK;
    auto header = MPP_ENC_HEADER_MODE_EACH_IDR;
    auto sei = MPP_ENC_SEI_MODE_DISABLE;
    return mpi->control(ctx, MPP_ENC_SET_HEADER_MODE, &header) == MPP_OK &&
           mpi->control(ctx, MPP_ENC_SET_SEI_CFG, &sei) == MPP_OK;
}
} // namespace

bool MppEnc::open(const MppEncConfig& config) {
    if (ctx_) return fail(EBUSY);
    auto coding = config.codec == CamCodec::H264 ? MPP_VIDEO_CodingAVC :
                  config.codec == CamCodec::H265 ? MPP_VIDEO_CodingHEVC : MPP_VIDEO_CodingMJPEG;
    RK_S64 timeout = timeout_ms;
    if (mpp_create(&ctx_, &mpi_) != MPP_OK ||
        mpi_->control(ctx_, MPP_SET_INPUT_TIMEOUT, &timeout) != MPP_OK ||
        mpi_->control(ctx_, MPP_SET_OUTPUT_TIMEOUT, &timeout) != MPP_OK ||
        mpp_init(ctx_, MPP_CTX_ENC, coding) != MPP_OK ||
        !configure(ctx_, mpi_, config, coding) ||
        mpp_buffer_group_get_external(&group_, MPP_BUFFER_TYPE_EXT_DMA) != MPP_OK) {
        close();
        return fail(EIO);
    }
    config_ = config;
    return true;
}

void MppEnc::close() {
    const int saved = errno;
    if (ctx_) mpp_destroy(ctx_);
    for (auto& buf : buffers_) {
        if (buf) mpp_buffer_put(buf);
        buf = nullptr;
    }
    if (group_) mpp_buffer_group_put(group_);
    ctx_ = nullptr;
    mpi_ = nullptr;
    group_ = nullptr;
    errno = saved;
}

bool MppEnc::import_dmabuf(int index, int fd, size_t size) {
    if (!group_ || unsigned(index) >= buffers_.size() || fd < 0) return fail(EINVAL);
    if (buffers_[index]) return fail(EBUSY);
    MppBufferInfo info{MPP_BUFFER_TYPE_EXT_DMA, size, nullptr, nullptr, fd, index};
    if (mpp_buffer_import_with_tag(group_, &info, &buffers_[index], "cam", __func__) != MPP_OK)
        return fail(EIO);
    return true;
}

bool MppEnc::encode(int buf_index, uint64_t pts_ns, void* out_buf, size_t out_cap,
                    size_t& out_size, bool& is_keyframe) {
    if (unsigned(buf_index) >= buffers_.size() || !buffers_[buf_index] || !out_buf) return fail(EINVAL);
    MppFrame frame{};
    if (mpp_frame_init(&frame) != MPP_OK) return fail(ENOMEM);
    mpp_frame_set_width(frame, config_.width);
    mpp_frame_set_height(frame, config_.height);
    mpp_frame_set_hor_stride(frame, config_.hor_stride);
    mpp_frame_set_ver_stride(frame, config_.ver_stride);
    mpp_frame_set_fmt(frame, MPP_FMT_YUV420SP);
    mpp_frame_set_pts(frame, pts_ns);
    mpp_frame_set_buffer(frame, buffers_[buf_index]);
    const auto result = mpi_->encode_put_frame(ctx_, frame);
    mpp_frame_deinit(&frame);
    if (result != MPP_OK) return fail(result == MPP_ERR_TIMEOUT ? ETIMEDOUT : EIO);

    MppPacket pkt{};
    const auto received = mpi_->encode_get_packet(ctx_, &pkt);
    int error = 0;
    if (received == MPP_ERR_TIMEOUT || (received == MPP_OK && !pkt)) error = ETIMEDOUT;
    else if (received != MPP_OK) error = EIO;
    else {
        const auto size = mpp_packet_get_length(pkt);
        RK_S32 intra = 1; // 每个 JPEG 都能独立解码
        if (size > out_cap) error = EMSGSIZE;
        else if (!size) error = EIO;
        else {
            if (config_.codec != CamCodec::Mjpeg)
                mpp_meta_get_s32_d(mpp_packet_get_meta(pkt), KEY_OUTPUT_INTRA, &intra, 0);
            std::memcpy(out_buf, mpp_packet_get_pos(pkt), size);
            out_size = size;
            is_keyframe = intra != 0;
        }
    }
    if (pkt) mpp_packet_deinit(&pkt);
    return !error || fail(error);
}

bool MppEnc::request_keyframe() {
    if (!ctx_) return fail(EBADF);
    if (config_.codec == CamCodec::Mjpeg) return true;
    return mpi_->control(ctx_, MPP_ENC_SET_IDR_FRAME, nullptr) == MPP_OK || fail(EIO);
}
