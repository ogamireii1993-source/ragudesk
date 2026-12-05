#include "ffmpeg_decoder.hpp"

extern "C" {
#include <libavutil/imgutils.h>
}

#include <cstring>

namespace novadesk {

FFmpegVideoDecoder::~FFmpegVideoDecoder() {
    cleanup();
}

void FFmpegVideoDecoder::cleanup() {
    if (sws_) {
        sws_freeContext(sws_);
        sws_ = nullptr;
    }
    if (pkt_) av_packet_free(&pkt_);
    if (frame_) av_frame_free(&frame_);
    if (ctx_) avcodec_free_context(&ctx_);
    sws_w_ = 0;
    sws_h_ = 0;
    sws_fmt_ = -1;
}

bool FFmpegVideoDecoder::init(VideoCodec codec) {
    std::lock_guard<std::mutex> lk(mu_);
    cleanup();

    codec_ = codec;
    AVCodecID cid = (codec == VideoCodec::HEVC) ? AV_CODEC_ID_HEVC : AV_CODEC_ID_H264;
    const AVCodec* dec = avcodec_find_decoder(cid);
    if (!dec) return false;

    ctx_ = avcodec_alloc_context3(dec);
    if (!ctx_) return false;

    ctx_->flags |= AV_CODEC_FLAG_LOW_DELAY;
    ctx_->flags2 |= AV_CODEC_FLAG2_FAST;
    ctx_->thread_type = FF_THREAD_SLICE;
    ctx_->thread_count = 4;

    if (avcodec_open2(ctx_, dec, nullptr) < 0) {
        cleanup();
        return false;
    }

    frame_ = av_frame_alloc();
    pkt_ = av_packet_alloc();
    if (!frame_ || !pkt_) {
        cleanup();
        return false;
    }

    decoder_name_ = (codec == VideoCodec::HEVC) ? "hevc-cpu-lowdelay" : "h264-cpu-lowdelay";
    return true;
}

bool FFmpegVideoDecoder::decode(const uint8_t* data, size_t len, DecodedFrame& out_frame) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!ctx_ || !data || len == 0) return false;

    av_packet_unref(pkt_);
    if (av_new_packet(pkt_, static_cast<int>(len)) < 0) return false;
    std::memcpy(pkt_->data, data, len);

    int rc = avcodec_send_packet(ctx_, pkt_);
    av_packet_unref(pkt_);
    if (rc < 0) return false;

    rc = avcodec_receive_frame(ctx_, frame_);
    if (rc == AVERROR(EAGAIN) || rc == AVERROR_EOF || rc < 0) return false;

    uint32_t w = static_cast<uint32_t>(frame_->width);
    uint32_t h = static_cast<uint32_t>(frame_->height);
    if (w == 0 || h == 0) return false;

    out_frame.width = w;
    out_frame.height = h;

    if (frame_->format == AV_PIX_FMT_NV12) {
        out_frame.is_nv12 = true;
        out_frame.y_stride = static_cast<uint32_t>(frame_->linesize[0]);
        out_frame.u_stride = static_cast<uint32_t>(frame_->linesize[1]);
        out_frame.v_stride = 0;
        out_frame.y.assign(frame_->data[0], frame_->data[0] + out_frame.y_stride * h);
        out_frame.u.assign(frame_->data[1], frame_->data[1] + out_frame.u_stride * (h / 2));
        out_frame.v.clear();
        return true;
    }

    if (frame_->format == AV_PIX_FMT_YUV420P || frame_->format == AV_PIX_FMT_YUVJ420P) {
        out_frame.is_nv12 = false;
        out_frame.y_stride = static_cast<uint32_t>(frame_->linesize[0]);
        out_frame.u_stride = static_cast<uint32_t>(frame_->linesize[1]);
        out_frame.v_stride = static_cast<uint32_t>(frame_->linesize[2]);
        out_frame.y.assign(frame_->data[0], frame_->data[0] + out_frame.y_stride * h);
        out_frame.u.assign(frame_->data[1], frame_->data[1] + out_frame.u_stride * (h / 2));
        out_frame.v.assign(frame_->data[2], frame_->data[2] + out_frame.v_stride * (h / 2));
        return true;
    }

    // Fallback conversion to YUV420P
    if (!sws_ || sws_w_ != static_cast<int>(w) || sws_h_ != static_cast<int>(h) ||
        sws_fmt_ != frame_->format) {
        if (sws_) sws_freeContext(sws_);
        sws_ = sws_getContext(static_cast<int>(w), static_cast<int>(h),
                              static_cast<AVPixelFormat>(frame_->format),
                              static_cast<int>(w), static_cast<int>(h), AV_PIX_FMT_YUV420P,
                              SWS_FAST_BILINEAR, nullptr, nullptr, nullptr);
        sws_w_ = static_cast<int>(w);
        sws_h_ = static_cast<int>(h);
        sws_fmt_ = frame_->format;
    }
    if (!sws_) return false;

    out_frame.is_nv12 = false;
    out_frame.y_stride = w;
    out_frame.u_stride = w / 2;
    out_frame.v_stride = w / 2;
    out_frame.y.resize(w * h);
    out_frame.u.resize((w / 2) * (h / 2));
    out_frame.v.resize((w / 2) * (h / 2));

    uint8_t* dst[4] = {out_frame.y.data(), out_frame.u.data(), out_frame.v.data(), nullptr};
    int dst_lines[4] = {static_cast<int>(w), static_cast<int>(w / 2), static_cast<int>(w / 2), 0};
    sws_scale(sws_, frame_->data, frame_->linesize, 0, static_cast<int>(h), dst, dst_lines);
    return true;
}

} // namespace novadesk
