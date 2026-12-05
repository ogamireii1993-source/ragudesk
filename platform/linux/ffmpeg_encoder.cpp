#include "ffmpeg_encoder.hpp"

extern "C" {
#include <libavutil/imgutils.h>
}

#include <cstring>

namespace novadesk {

FFmpegVideoEncoder::~FFmpegVideoEncoder() {
    cleanup();
}

void FFmpegVideoEncoder::cleanup() {
    if (pkt_) {
        av_packet_free(&pkt_);
    }
    if (hw_frame_) {
        av_frame_free(&hw_frame_);
    }
    if (sw_frame_) {
        av_frame_free(&sw_frame_);
    }
    if (sws_) {
        sws_freeContext(sws_);
        sws_ = nullptr;
    }
    if (ctx_) {
        avcodec_free_context(&ctx_);
    }
    if (hw_frames_ctx_) {
        av_buffer_unref(&hw_frames_ctx_);
    }
    if (hw_device_ctx_) {
        av_buffer_unref(&hw_device_ctx_);
    }
    cached_param_sets_.clear();
}

bool FFmpegVideoEncoder::init(uint32_t width, uint32_t height, uint32_t fps,
                              uint32_t bitrate_kbps, VideoCodec codec, bool prefer_hw) {
    std::lock_guard<std::mutex> lk(mu_);
    cleanup();

    // Ensure even dimensions for YUV420 / NV12
    width_ = width & ~1u;
    height_ = height & ~1u;
    if (width_ == 0 || height_ == 0) return false;
    codec_ = codec;
    pts_ = 0;
    force_idr_ = true;

    if (prefer_hw && init_vaapi(width_, height_, fps, bitrate_kbps, codec)) {
        return true;
    }
    cleanup();
    if (init_libx264(width_, height_, fps, bitrate_kbps)) {
        codec_ = VideoCodec::H264;
        return true;
    }
    cleanup();
    return false;
}

bool FFmpegVideoEncoder::init_vaapi(uint32_t width, uint32_t height, uint32_t fps,
                                    uint32_t bitrate_kbps, VideoCodec codec) {
    const char* cname = (codec == VideoCodec::HEVC) ? "hevc_vaapi" : "h264_vaapi";
    const AVCodec* enc = avcodec_find_encoder_by_name(cname);
    if (!enc) return false;

    if (av_hwdevice_ctx_create(&hw_device_ctx_, AV_HWDEVICE_TYPE_VAAPI,
                               "/dev/dri/renderD128", nullptr, 0) < 0) {
        return false;
    }

    ctx_ = avcodec_alloc_context3(enc);
    if (!ctx_) return false;

    ctx_->width = static_cast<int>(width);
    ctx_->height = static_cast<int>(height);
    ctx_->time_base = AVRational{1, static_cast<int>(fps)};
    ctx_->framerate = AVRational{static_cast<int>(fps), 1};
    ctx_->sample_aspect_ratio = AVRational{1, 1};
    ctx_->pix_fmt = AV_PIX_FMT_VAAPI;
    ctx_->gop_size = static_cast<int>(fps * 4); // Keyframe every 4s + on PLI
    ctx_->max_b_frames = 0;
    ctx_->bit_rate = static_cast<int64_t>(bitrate_kbps) * 1000;
    ctx_->rc_max_rate = static_cast<int64_t>(bitrate_kbps) * 1250;
    ctx_->rc_buffer_size = static_cast<int>(bitrate_kbps * 1000 / 2);
    ctx_->colorspace = AVCOL_SPC_BT709;
    ctx_->color_range = AVCOL_RANGE_MPEG;
    ctx_->color_primaries = AVCOL_PRI_BT709;
    ctx_->color_trc = AVCOL_TRC_BT709;

    if (codec == VideoCodec::H264) {
        ctx_->profile = AV_PROFILE_H264_MAIN;
    } else {
        ctx_->profile = AV_PROFILE_HEVC_MAIN;
    }

    av_opt_set(ctx_->priv_data, "rc_mode", "VBR", 0);
    av_opt_set_int(ctx_->priv_data, "async_depth", 1, 0);

    hw_frames_ctx_ = av_hwframe_ctx_alloc(hw_device_ctx_);
    if (!hw_frames_ctx_) return false;
    auto* fctx = reinterpret_cast<AVHWFramesContext*>(hw_frames_ctx_->data);
    fctx->format = AV_PIX_FMT_VAAPI;
    fctx->sw_format = AV_PIX_FMT_NV12;
    fctx->width = static_cast<int>(width);
    fctx->height = static_cast<int>(height);
    fctx->initial_pool_size = 8;
    if (av_hwframe_ctx_init(hw_frames_ctx_) < 0) return false;

    ctx_->hw_frames_ctx = av_buffer_ref(hw_frames_ctx_);
    if (avcodec_open2(ctx_, enc, nullptr) < 0) return false;

    sw_frame_ = av_frame_alloc();
    hw_frame_ = av_frame_alloc();
    pkt_ = av_packet_alloc();
    if (!sw_frame_ || !hw_frame_ || !pkt_) return false;

    sw_frame_->format = AV_PIX_FMT_NV12;
    sw_frame_->width = static_cast<int>(width);
    sw_frame_->height = static_cast<int>(height);
    if (av_frame_get_buffer(sw_frame_, 32) < 0) return false;

    sws_ = sws_getContext(static_cast<int>(width), static_cast<int>(height), AV_PIX_FMT_BGRA,
                          static_cast<int>(width), static_cast<int>(height), AV_PIX_FMT_NV12,
                          SWS_FAST_BILINEAR, nullptr, nullptr, nullptr);
    if (!sws_) return false;
    const int* coeffs = sws_getCoefficients(SWS_CS_ITU709);
    sws_setColorspaceDetails(sws_, coeffs, 1, coeffs, 0, 0, 1 << 16, 1 << 16);

    use_vaapi_ = true;
    encoder_name_ = cname;
    cache_extradata();
    return true;
}

bool FFmpegVideoEncoder::init_libx264(uint32_t width, uint32_t height, uint32_t fps,
                                     uint32_t bitrate_kbps) {
    const AVCodec* enc = avcodec_find_encoder_by_name("libx264");
    if (!enc) return false;

    ctx_ = avcodec_alloc_context3(enc);
    if (!ctx_) return false;

    ctx_->width = static_cast<int>(width);
    ctx_->height = static_cast<int>(height);
    ctx_->time_base = AVRational{1, static_cast<int>(fps)};
    ctx_->framerate = AVRational{static_cast<int>(fps), 1};
    ctx_->pix_fmt = AV_PIX_FMT_YUV420P;
    ctx_->gop_size = static_cast<int>(fps * 4);
    ctx_->max_b_frames = 0;
    ctx_->bit_rate = static_cast<int64_t>(bitrate_kbps) * 1000;
    ctx_->rc_max_rate = static_cast<int64_t>(bitrate_kbps) * 1100;
    ctx_->rc_buffer_size = static_cast<int>(bitrate_kbps * 1000 / 10);
    ctx_->thread_count = 4;
    ctx_->thread_type = FF_THREAD_SLICE;
    ctx_->colorspace = AVCOL_SPC_BT709;
    ctx_->color_range = AVCOL_RANGE_MPEG;

    av_opt_set(ctx_->priv_data, "preset", "ultrafast", 0);
    av_opt_set(ctx_->priv_data, "tune", "zerolatency", 0);
    av_opt_set(ctx_->priv_data, "repeat-headers", "1", 0);

    if (avcodec_open2(ctx_, enc, nullptr) < 0) return false;

    sw_frame_ = av_frame_alloc();
    pkt_ = av_packet_alloc();
    if (!sw_frame_ || !pkt_) return false;

    sw_frame_->format = AV_PIX_FMT_YUV420P;
    sw_frame_->width = static_cast<int>(width);
    sw_frame_->height = static_cast<int>(height);
    if (av_frame_get_buffer(sw_frame_, 32) < 0) return false;

    sws_ = sws_getContext(static_cast<int>(width), static_cast<int>(height), AV_PIX_FMT_BGRA,
                          static_cast<int>(width), static_cast<int>(height), AV_PIX_FMT_YUV420P,
                          SWS_FAST_BILINEAR, nullptr, nullptr, nullptr);
    if (!sws_) return false;
    const int* coeffs = sws_getCoefficients(SWS_CS_ITU709);
    sws_setColorspaceDetails(sws_, coeffs, 1, coeffs, 0, 0, 1 << 16, 1 << 16);

    use_vaapi_ = false;
    encoder_name_ = "libx264";
    cache_extradata();
    return true;
}

void FFmpegVideoEncoder::cache_extradata() {
    if (ctx_ && ctx_->extradata && ctx_->extradata_size > 0) {
        // VAAPI & x264 without GLOBAL_HEADER produce Annex-B extradata when present
        if (ctx_->extradata_size >= 4 &&
            ctx_->extradata[0] == 0 && ctx_->extradata[1] == 0 &&
            (ctx_->extradata[2] == 1 || (ctx_->extradata[2] == 0 && ctx_->extradata[3] == 1))) {
            cached_param_sets_.assign(ctx_->extradata, ctx_->extradata + ctx_->extradata_size);
        }
    }
}

bool FFmpegVideoEncoder::has_param_nal(const uint8_t* data, size_t len) const {
    for (size_t i = 0; i + 4 < len; ++i) {
        if (data[i] == 0 && data[i + 1] == 0) {
            size_t sc_len = 0;
            if (data[i + 2] == 1) sc_len = 3;
            else if (data[i + 2] == 0 && i + 5 < len && data[i + 3] == 1) sc_len = 4;
            if (sc_len > 0) {
                uint8_t hdr = data[i + sc_len];
                if (codec_ == VideoCodec::H264) {
                    uint8_t ntype = hdr & 0x1F;
                    if (ntype == 7 || ntype == 8) return true;
                } else {
                    uint8_t ntype = (hdr >> 1) & 0x3F;
                    if (ntype == 32 || ntype == 33 || ntype == 34) return true;
                }
            }
        }
    }
    return false;
}

void FFmpegVideoEncoder::force_keyframe() {
    force_idr_ = true;
}

bool FFmpegVideoEncoder::encode(const CapturedFrame& frame, EncodedPacket& out_pkt) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!ctx_ || !sws_ || !frame.bgra_data) return false;
    if (av_frame_make_writable(sw_frame_) < 0) return false;

    const uint8_t* src_slices[4] = {frame.bgra_data, nullptr, nullptr, nullptr};
    int src_strides[4] = {static_cast<int>(frame.stride), 0, 0, 0};
    sws_scale(sws_, src_slices, src_strides, 0, static_cast<int>(height_),
              sw_frame_->data, sw_frame_->linesize);

    AVFrame* submit_frame = sw_frame_;
    if (use_vaapi_) {
        av_frame_unref(hw_frame_);
        if (av_hwframe_get_buffer(hw_frames_ctx_, hw_frame_, 0) < 0) return false;
        if (av_hwframe_transfer_data(hw_frame_, sw_frame_, 0) < 0) return false;
        submit_frame = hw_frame_;
    }

    submit_frame->pts = pts_++;
    if (force_idr_.exchange(false)) {
        submit_frame->pict_type = AV_PICTURE_TYPE_I;
        submit_frame->flags |= AV_FRAME_FLAG_KEY;
    } else {
        submit_frame->pict_type = AV_PICTURE_TYPE_NONE;
        submit_frame->flags &= ~AV_FRAME_FLAG_KEY;
    }

    if (avcodec_send_frame(ctx_, submit_frame) < 0) return false;

    av_packet_unref(pkt_);
    int rc = avcodec_receive_packet(ctx_, pkt_);
    if (rc == AVERROR(EAGAIN) || rc == AVERROR_EOF) return false;
    if (rc < 0) return false;

    bool is_key = (pkt_->flags & AV_PKT_FLAG_KEY) != 0;
    out_pkt.is_keyframe = is_key;
    out_pkt.codec = codec_;
    out_pkt.capture_ts_us = frame.capture_ts_us;

    if (is_key && !cached_param_sets_.empty() && !has_param_nal(pkt_->data, static_cast<size_t>(pkt_->size))) {
        out_pkt.data.reserve(cached_param_sets_.size() + static_cast<size_t>(pkt_->size));
        out_pkt.data.insert(out_pkt.data.end(), cached_param_sets_.begin(), cached_param_sets_.end());
        out_pkt.data.insert(out_pkt.data.end(), pkt_->data, pkt_->data + pkt_->size);
    } else {
        out_pkt.data.assign(pkt_->data, pkt_->data + pkt_->size);
    }

    av_packet_unref(pkt_);
    return !out_pkt.data.empty();
}

} // namespace novadesk
