#include "ffmpeg_decoder.hpp"
#include "ffmpeg_encoder.hpp"
#include "vulkan_dmabuf.hpp"

extern "C" {
#include <libavutil/imgutils.h>
#include <libavutil/log.h>
#include <libavutil/pixdesc.h>
#include <libavutil/version.h>
#if __has_include(<vulkan/vulkan.h>)
#include <libavutil/hwcontext_vulkan.h>
#endif
}
#if (LIBAVUTIL_VERSION_MAJOR >= 58)
#define RAGUDESK_HAVE_FFMPEG_VULKAN 1
#else
#define RAGUDESK_HAVE_FFMPEG_VULKAN 0
#endif
#if (LIBAVUTIL_VERSION_MAJOR >= 56)
#define RAGUDESK_HAVE_FFMPEG_CUDA 1
#else
#define RAGUDESK_HAVE_FFMPEG_CUDA 0
#endif

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <string>

namespace novadesk {

namespace {

std::string lower_ascii(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

const char* codec_prefix(VideoCodec c) {
    switch (c) {
        case VideoCodec::AV1: return "av1";
        case VideoCodec::HEVC: return "hevc";
        case VideoCodec::H264:
        default: return "h264";
    }
}

AVCodecID to_av_codec_id(VideoCodec c) {
    switch (c) {
        case VideoCodec::AV1: return AV_CODEC_ID_AV1;
        case VideoCodec::HEVC: return AV_CODEC_ID_HEVC;
        case VideoCodec::H264:
        default: return AV_CODEC_ID_H264;
    }
}

bool has_cuda_runtime() {
    if (void* cuda = ::dlopen("libcuda.so.1", RTLD_LAZY | RTLD_LOCAL)) {
        ::dlclose(cuda);
        return true;
    }
    return false;
}

enum AVPixelFormat select_hw_format(AVCodecContext* ctx, const enum AVPixelFormat* pix_fmts) {
    AVPixelFormat wanted = *reinterpret_cast<const AVPixelFormat*>(ctx->opaque);
    for (const enum AVPixelFormat* p = pix_fmts; *p != AV_PIX_FMT_NONE; ++p) {
        if (*p == wanted) return *p;
    }
    // Prefer a software format over probing unrelated hwaccels (e.g. vdpau/cuda) on 4:4:4 streams
    for (const enum AVPixelFormat* p = pix_fmts; *p != AV_PIX_FMT_NONE; ++p) {
        const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(*p);
        if (desc && !(desc->flags & AV_PIX_FMT_FLAG_HWACCEL)) {
            return *p;
        }
    }
    for (const enum AVPixelFormat* p = pix_fmts; *p != AV_PIX_FMT_NONE; ++p) {
        return *p;
    }
    return AV_PIX_FMT_NONE;
}

} // namespace

FFmpegVideoDecoder::~FFmpegVideoDecoder() {
    cleanup();
}

void FFmpegVideoDecoder::cleanup() {
    if (sws_) {
        sws_freeContext(sws_);
        sws_ = nullptr;
    }
    if (pkt_) av_packet_free(&pkt_);
    if (sw_frame_) av_frame_free(&sw_frame_);
    if (frame_) av_frame_free(&frame_);
    if (ctx_) avcodec_free_context(&ctx_);
    if (hw_device_ctx_) av_buffer_unref(&hw_device_ctx_);
    hw_pix_fmt_ = AV_PIX_FMT_NONE;
    sws_w_ = 0;
    sws_h_ = 0;
    sws_fmt_ = -1;
}

bool FFmpegVideoDecoder::init(VideoCodec codec) {
    return init(codec, DecoderBackendPref::AUTO);
}

bool FFmpegVideoDecoder::init(VideoCodec codec, DecoderBackendPref pref) {
    std::lock_guard<std::mutex> lk(mu_);
    cleanup();

    codec_ = codec;
    pref_ = pref;

    const char* env_dec = std::getenv("RAGUDESK_DECODER");
    std::string forced = env_dec ? lower_ascii(env_dec) : "";
    if (forced.empty() && pref != DecoderBackendPref::AUTO) {
        switch (pref) {
            case DecoderBackendPref::VULKAN: forced = "vulkan"; break;
            case DecoderBackendPref::VAAPI: forced = "vaapi"; break;
            case DecoderBackendPref::NVDEC: forced = "nvdec"; break;
            case DecoderBackendPref::SOFTWARE: forced = "sw"; break;
            default: break;
        }
    }

    auto try_vulkan = [&]() -> bool {
#if RAGUDESK_HAVE_FFMPEG_VULKAN
        VulkanGpuProbe vk = probe_vulkan_gpu();
        if (!vk.vulkan_available || vk.hw_device_index < 0) return false;
        if (codec == VideoCodec::H264 && !vk.has_decode_h264) return false;
        if (codec == VideoCodec::HEVC && !vk.has_decode_hevc) return false;
        if (codec == VideoCodec::AV1 && !vk.has_decode_av1) return false;
        std::string idx_str = std::to_string(vk.hw_device_index);
        return init_hw(codec, AV_HWDEVICE_TYPE_VULKAN, idx_str.c_str(), AV_PIX_FMT_VULKAN, "vulkan-hw");
#else
        return false;
#endif
    };

    auto try_vaapi = [&]() -> bool {
        auto nodes = enumerate_vaapi_render_nodes();
        for (const auto& node : nodes) {
            if (init_hw(codec, AV_HWDEVICE_TYPE_VAAPI, node.c_str(), AV_PIX_FMT_VAAPI, "vaapi-hw")) {
                return true;
            }
            cleanup();
        }
        return false;
    };

    auto try_nvdec = [&]() -> bool {
#if RAGUDESK_HAVE_FFMPEG_CUDA
        if (!has_cuda_runtime()) return false;
        return init_hw(codec, AV_HWDEVICE_TYPE_CUDA, nullptr, AV_PIX_FMT_CUDA, "nvdec-hw");
#else
        return false;
#endif
    };

    if (forced == "vulkan") {
        if (try_vulkan()) return true;
        cleanup();
    } else if (forced == "vaapi") {
        if (try_vaapi()) return true;
        cleanup();
    } else if (forced == "nvdec" || forced == "cuda") {
        if (try_nvdec()) return true;
        cleanup();
    } else if (forced != "sw" && forced != "cpu" && forced != "software") {
        if (has_cuda_runtime()) {
            if (try_nvdec()) return true;
            cleanup();
        }
        if (try_vulkan()) return true;
        cleanup();
        if (try_vaapi()) return true;
        cleanup();
    }

    return init_sw(codec);
}

bool FFmpegVideoDecoder::init_hw(VideoCodec codec,
                                 AVHWDeviceType hw_type,
                                 const char* dev_arg,
                                 AVPixelFormat target_pix_fmt,
                                 const char* tag) {
    AVCodecID cid = to_av_codec_id(codec);
    const AVCodec* dec = nullptr;
    if (codec == VideoCodec::AV1) {
        // Software wrapper libdav1d lacks HW accel callbacks; prefer native av1 decoder for HW decode
        dec = avcodec_find_decoder_by_name("av1");
    }
    if (!dec) dec = avcodec_find_decoder(cid);
    if (!dec) return false;

    if (av_hwdevice_ctx_create(&hw_device_ctx_, hw_type, dev_arg, nullptr, 0) < 0) {
        return false;
    }

    ctx_ = avcodec_alloc_context3(dec);
    if (!ctx_) return false;

    hw_pix_fmt_ = target_pix_fmt;
    ctx_->opaque = &hw_pix_fmt_;
    ctx_->get_format = select_hw_format;
    ctx_->hw_device_ctx = av_buffer_ref(hw_device_ctx_);
    ctx_->flags |= AV_CODEC_FLAG_LOW_DELAY;
    ctx_->flags2 |= AV_CODEC_FLAG2_FAST;

    if (avcodec_open2(ctx_, dec, nullptr) < 0) {
        return false;
    }

    frame_ = av_frame_alloc();
    sw_frame_ = av_frame_alloc();
    pkt_ = av_packet_alloc();
    if (!frame_ || !sw_frame_ || !pkt_) {
        return false;
    }

    decoder_name_ = std::string(codec_prefix(codec)) + "-" + tag;
    return true;
}

bool FFmpegVideoDecoder::init_sw(VideoCodec codec) {
    AVCodecID cid = to_av_codec_id(codec);
    const AVCodec* dec = nullptr;
    if (codec == VideoCodec::AV1) {
        dec = avcodec_find_decoder_by_name("libdav1d");
    }
    if (!dec) dec = avcodec_find_decoder(cid);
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
    sw_frame_ = av_frame_alloc();
    pkt_ = av_packet_alloc();
    if (!frame_ || !sw_frame_ || !pkt_) {
        cleanup();
        return false;
    }

    decoder_name_ = std::string(codec_prefix(codec)) + "-cpu-lowdelay";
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

    av_frame_unref(frame_);
    rc = avcodec_receive_frame(ctx_, frame_);
    if (rc == AVERROR(EAGAIN) || rc == AVERROR_EOF || rc < 0) return false;

    AVFrame* src = frame_;
    bool is_vk = false;
    if (hw_pix_fmt_ != AV_PIX_FMT_NONE && frame_->format == hw_pix_fmt_) {
#if RAGUDESK_HAVE_FFMPEG_VULKAN
        is_vk = (frame_->format == AV_PIX_FMT_VULKAN);
#endif
        av_frame_unref(sw_frame_);
        if (av_hwframe_transfer_data(sw_frame_, frame_, 0) < 0) {
            return false;
        }
        src = sw_frame_;
    }

    uint32_t w = static_cast<uint32_t>(src->width);
    uint32_t h = static_cast<uint32_t>(src->height);
    if (w == 0 || h == 0) return false;

    out_frame.width = w;
    out_frame.height = h;
    out_frame.is_hw_vulkan = is_vk;
    out_frame.chroma = ChromaFormat::YUV420;
    out_frame.color_depth = ColorDepth::BIT8_SDR;

    auto copy_plane = [](std::vector<uint8_t>& dst, const uint8_t* p, size_t bytes) {
        dst.resize(bytes);
        if (bytes > 0 && p) std::memcpy(dst.data(), p, bytes);
    };

    if (src->format == AV_PIX_FMT_NV12) {
        out_frame.is_nv12 = true;
        out_frame.y_stride = static_cast<uint32_t>(src->linesize[0]);
        out_frame.u_stride = static_cast<uint32_t>(src->linesize[1]);
        out_frame.v_stride = 0;
        copy_plane(out_frame.y, src->data[0], static_cast<size_t>(out_frame.y_stride) * h);
        copy_plane(out_frame.u, src->data[1], static_cast<size_t>(out_frame.u_stride) * (h / 2));
        out_frame.v.clear();
        return true;
    }

    if (src->format == AV_PIX_FMT_P010LE) {
        out_frame.is_nv12 = true;
        out_frame.color_depth = ColorDepth::BIT10_HDR;
        out_frame.y_stride = static_cast<uint32_t>(src->linesize[0]);
        out_frame.u_stride = static_cast<uint32_t>(src->linesize[1]);
        out_frame.v_stride = 0;
        copy_plane(out_frame.y, src->data[0], static_cast<size_t>(out_frame.y_stride) * h);
        copy_plane(out_frame.u, src->data[1], static_cast<size_t>(out_frame.u_stride) * (h / 2));
        out_frame.v.clear();
        return true;
    }

    if (src->format == AV_PIX_FMT_YUV420P || src->format == AV_PIX_FMT_YUVJ420P) {
        out_frame.is_nv12 = false;
        out_frame.y_stride = static_cast<uint32_t>(src->linesize[0]);
        out_frame.u_stride = static_cast<uint32_t>(src->linesize[1]);
        out_frame.v_stride = static_cast<uint32_t>(src->linesize[2]);
        copy_plane(out_frame.y, src->data[0], static_cast<size_t>(out_frame.y_stride) * h);
        copy_plane(out_frame.u, src->data[1], static_cast<size_t>(out_frame.u_stride) * (h / 2));
        copy_plane(out_frame.v, src->data[2], static_cast<size_t>(out_frame.v_stride) * (h / 2));
        return true;
    }

    if (src->format == AV_PIX_FMT_YUV444P || src->format == AV_PIX_FMT_YUVJ444P) {
        out_frame.is_nv12 = false;
        out_frame.chroma = ChromaFormat::YUV444;
        out_frame.y_stride = static_cast<uint32_t>(src->linesize[0]);
        out_frame.u_stride = static_cast<uint32_t>(src->linesize[1]);
        out_frame.v_stride = static_cast<uint32_t>(src->linesize[2]);
        copy_plane(out_frame.y, src->data[0], static_cast<size_t>(out_frame.y_stride) * h);
        copy_plane(out_frame.u, src->data[1], static_cast<size_t>(out_frame.u_stride) * h);
        copy_plane(out_frame.v, src->data[2], static_cast<size_t>(out_frame.v_stride) * h);
        return true;
    }

    // Preserve 10-bit HDR P010 when decoding 10-bit planar streams; otherwise convert to YUV420P
    const bool dst_p010 = (src->format == AV_PIX_FMT_YUV420P10LE);
    const AVPixelFormat dst_av_fmt = dst_p010 ? AV_PIX_FMT_P010LE : AV_PIX_FMT_YUV420P;
    if (!sws_ || sws_w_ != static_cast<int>(w) || sws_h_ != static_cast<int>(h) ||
        sws_fmt_ != src->format) {
        if (sws_) sws_freeContext(sws_);
        sws_ = sws_getContext(static_cast<int>(w), static_cast<int>(h),
                              static_cast<AVPixelFormat>(src->format),
                              static_cast<int>(w), static_cast<int>(h), dst_av_fmt,
                              SWS_FAST_BILINEAR, nullptr, nullptr, nullptr);
        sws_w_ = static_cast<int>(w);
        sws_h_ = static_cast<int>(h);
        sws_fmt_ = src->format;
    }
    if (!sws_) return false;

    if (dst_p010) {
        out_frame.is_nv12 = true;
        out_frame.color_depth = ColorDepth::BIT10_HDR;
        out_frame.y_stride = w * 2;
        out_frame.u_stride = w * 2;
        out_frame.v_stride = 0;
        out_frame.y.resize(static_cast<size_t>(w) * 2 * h);
        out_frame.u.resize(static_cast<size_t>(w) * 2 * (h / 2));
        out_frame.v.clear();

        uint8_t* dst_planes[4] = {out_frame.y.data(), out_frame.u.data(), nullptr, nullptr};
        int dst_strides[4] = {static_cast<int>(out_frame.y_stride), static_cast<int>(out_frame.u_stride), 0, 0};
        sws_scale(sws_, src->data, src->linesize, 0, static_cast<int>(h), dst_planes, dst_strides);
        return true;
    }

    out_frame.is_nv12 = false;
    out_frame.y_stride = w;
    out_frame.u_stride = w / 2;
    out_frame.v_stride = w / 2;
    out_frame.y.resize(w * h);
    out_frame.u.resize((w / 2) * (h / 2));
    out_frame.v.resize((w / 2) * (h / 2));

    uint8_t* dst_planes[4] = {out_frame.y.data(), out_frame.u.data(), out_frame.v.data(), nullptr};
    int dst_strides[4] = {static_cast<int>(w), static_cast<int>(w / 2), static_cast<int>(w / 2), 0};
    sws_scale(sws_, src->data, src->linesize, 0, static_cast<int>(h), dst_planes, dst_strides);
    return true;
}

bool FFmpegVideoDecoder::export_vulkan_handles(void** out_inst, void** out_phys_dev, void** out_dev) const {
#if RAGUDESK_HAVE_FFMPEG_VULKAN && __has_include(<vulkan/vulkan.h>)
    if (!hw_device_ctx_) return false;
    auto* dev_ctx = reinterpret_cast<AVHWDeviceContext*>(hw_device_ctx_->data);
    if (!dev_ctx || dev_ctx->type != AV_HWDEVICE_TYPE_VULKAN || !dev_ctx->hwctx) return false;
    auto* vk_ctx = reinterpret_cast<AVVulkanDeviceContext*>(dev_ctx->hwctx);
    if (out_inst) *out_inst = vk_ctx->inst;
    if (out_phys_dev) *out_phys_dev = vk_ctx->phys_dev;
    if (out_dev) *out_dev = vk_ctx->act_dev;
    return vk_ctx->inst && vk_ctx->act_dev;
#else
    (void)out_inst;
    (void)out_phys_dev;
    (void)out_dev;
    return false;
#endif
}

} // namespace novadesk
