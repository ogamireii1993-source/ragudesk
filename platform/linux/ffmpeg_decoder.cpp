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
#include <climits>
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
    ctx_->err_recognition |= AV_EF_BITSTREAM | AV_EF_BUFFER;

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
    ctx_->err_recognition |= AV_EF_BITSTREAM | AV_EF_BUFFER;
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
    return decode_packet(data, len, out_frame) == DecodeResult::Frame;
}

FFmpegVideoDecoder::DecodeResult FFmpegVideoDecoder::decode_packet(
    const uint8_t* data, size_t len, DecodedFrame& out_frame) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!ctx_ || !pkt_ || !data || !len || len > INT_MAX) return DecodeResult::Error;

    av_packet_unref(pkt_);
    if (av_new_packet(pkt_, static_cast<int>(len)) < 0) return DecodeResult::Error;
    std::memcpy(pkt_->data, data, len);

    // Always drain to EAGAIN. A codec may buffer several inputs or produce
    // several pictures. Keep the newest decoded picture, never skip input.
    bool got_frame = false;
    auto drain = [&]() -> bool {
        for (;;) {
            const int rc = avcodec_receive_frame(ctx_, frame_);
            if (rc == AVERROR(EAGAIN)) return true;
            if (rc < 0 || (frame_->flags & AV_FRAME_FLAG_CORRUPT) || frame_->decode_error_flags) {
                return false;
            }
            if (frame_->flags & AV_FRAME_FLAG_DISCARD) continue;
            if (!copy_frame(out_frame)) return false;
            got_frame = true;
        }
    };
    int rc = avcodec_send_packet(ctx_, pkt_);
    if (rc == AVERROR(EAGAIN) && drain()) rc = avcodec_send_packet(ctx_, pkt_);
    av_packet_unref(pkt_);
    if (rc < 0 || !drain()) {
        // Never use concealed macroblocks or invalid references as a base for
        // the next picture. The receiver waits for an independent frame.
        avcodec_flush_buffers(ctx_);
        return DecodeResult::Error;
    }
    return got_frame ? DecodeResult::Frame : DecodeResult::NeedInput;
}

bool FFmpegVideoDecoder::copy_frame(DecodedFrame& out_frame) {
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

    if (src->width <= 0 || src->height <= 0 ||
        av_image_check_size(src->width, src->height, 0, nullptr) < 0) return false;
    const int w = src->width;
    const int h = src->height;
    const auto fmt = static_cast<AVPixelFormat>(src->format);
    const bool full_chroma = fmt == AV_PIX_FMT_YUV444P || fmt == AV_PIX_FMT_YUVJ444P;
    // HEVC Main10 also carries SDR desktops (notably ScreenCaptureKit).
    // Read the original frame, since a HW download may omit color metadata.
    const bool sdr709 = frame_->color_trc == AVCOL_TRC_BT709 ||
                        (frame_->colorspace == AVCOL_SPC_BT709 &&
                         frame_->color_trc == AVCOL_TRC_UNSPECIFIED);
    const bool p010 = !sdr709 && (fmt == AV_PIX_FMT_P010LE || fmt == AV_PIX_FMT_YUV420P10LE);
    // RaguDesk negotiates even dimensions for subsampled planes.
    if (!full_chroma && ((w | h) & 1)) return false;

    out_frame.width = w;
    out_frame.height = h;
    out_frame.is_hw_vulkan = is_vk;
    out_frame.chroma = full_chroma ? ChromaFormat::YUV444 : ChromaFormat::YUV420;
    out_frame.color_depth = p010 ? ColorDepth::BIT10_HDR : ColorDepth::BIT8_SDR;
    out_frame.is_nv12 = p010 || fmt == AV_PIX_FMT_NV12;
    const int pitch = p010 ? 2 * w : w;
    const int chroma_pitch = full_chroma || out_frame.is_nv12 ? pitch : w / 2;
    const int chroma_rows = full_chroma ? h : h / 2;
    out_frame.y_stride = pitch;
    out_frame.u_stride = chroma_pitch;
    out_frame.v_stride = out_frame.is_nv12 ? 0 : chroma_pitch;
    out_frame.y.resize(static_cast<size_t>(pitch) * h);
    out_frame.u.resize(static_cast<size_t>(chroma_pitch) * chroma_rows);
    out_frame.v.resize(static_cast<size_t>(out_frame.v_stride) * chroma_rows);

    uint8_t* planes[4] = {out_frame.y.data(), out_frame.u.data(),
                          out_frame.is_nv12 ? nullptr : out_frame.v.data(), nullptr};
    const int strides[4] = {pitch, chroma_pitch, static_cast<int>(out_frame.v_stride), 0};
    if (full_chroma || fmt == AV_PIX_FMT_NV12 || (p010 && fmt == AV_PIX_FMT_P010LE) ||
        fmt == AV_PIX_FMT_YUV420P || fmt == AV_PIX_FMT_YUVJ420P) {
        // Copy visible rows only. FFmpeg permits padding, cropped pointers and
        // negative strides, so linesize * height is not a safe flat copy size.
        for (int i = 0; i < (out_frame.is_nv12 ? 2 : 3); ++i) {
            const int src_stride = src->linesize[i];
            if (!src->data[i] || std::abs(static_cast<int64_t>(src_stride)) < strides[i]) return false;
            const int rows = i ? chroma_rows : h;
            if (src_stride == strides[i]) {
                std::memcpy(planes[i], src->data[i], static_cast<size_t>(src_stride) * rows);
            } else {
                av_image_copy_plane(planes[i], strides[i], src->data[i], src_stride, strides[i], rows);
            }
        }
        return true;
    }

    // Preserve 10-bit HDR in P010. Convert BT.709 Main10 to SDR I420 so the
    // viewer uses the correct matrix instead of treating it as BT.2020/PQ.
    sws_ = sws_getCachedContext(sws_, w, h, fmt, w, h,
                                p010 ? AV_PIX_FMT_P010LE : AV_PIX_FMT_YUV420P,
                                SWS_BILINEAR, nullptr, nullptr, nullptr);
    return sws_ && sws_scale(sws_, src->data, src->linesize, 0, h, planes, strides) == h;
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
