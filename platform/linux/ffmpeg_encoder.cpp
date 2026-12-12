#include "ffmpeg_encoder.hpp"
#include "vulkan_dmabuf.hpp"

extern "C" {
#include <libavutil/imgutils.h>
#include <libavutil/log.h>
#include <libavutil/version.h>
#if defined(RAGUDESK_HAVE_AVFILTER) && RAGUDESK_HAVE_AVFILTER
#include <libavfilter/buffersink.h>
#include <libavfilter/buffersrc.h>
#endif
#if __has_include(<libavutil/hwcontext_drm.h>) && (LIBAVUTIL_VERSION_MAJOR >= 56)
#include <libavutil/hwcontext_drm.h>
#define RAGUDESK_HAVE_FFMPEG_DRM 1
#else
#define RAGUDESK_HAVE_FFMPEG_DRM 0
#endif
}
#if (LIBAVUTIL_VERSION_MAJOR >= 58)
#define RAGUDESK_HAVE_FFMPEG_VULKAN 1
#else
#define RAGUDESK_HAVE_FFMPEG_VULKAN 0
#endif

#ifndef AV_PROFILE_H264_MAIN
#define AV_PROFILE_H264_MAIN FF_PROFILE_H264_MAIN
#endif
#ifndef AV_PROFILE_H264_HIGH_444_PREDICTIVE
#ifdef FF_PROFILE_H264_HIGH_444_PREDICTIVE
#define AV_PROFILE_H264_HIGH_444_PREDICTIVE FF_PROFILE_H264_HIGH_444_PREDICTIVE
#else
#define AV_PROFILE_H264_HIGH_444_PREDICTIVE 244
#endif
#endif
#ifndef AV_PROFILE_HEVC_MAIN
#define AV_PROFILE_HEVC_MAIN FF_PROFILE_HEVC_MAIN
#endif
#ifndef AV_PROFILE_HEVC_MAIN_10
#ifdef FF_PROFILE_HEVC_MAIN_10
#define AV_PROFILE_HEVC_MAIN_10 FF_PROFILE_HEVC_MAIN_10
#else
#define AV_PROFILE_HEVC_MAIN_10 2
#endif
#endif
#ifndef AV_PROFILE_HEVC_REXT
#ifdef FF_PROFILE_HEVC_REXT
#define AV_PROFILE_HEVC_REXT FF_PROFILE_HEVC_REXT
#else
#define AV_PROFILE_HEVC_REXT 4
#endif
#endif

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <fcntl.h>
#include <filesystem>
#include <iostream>
#include <string>
#include <unistd.h>
#include <vector>

namespace novadesk {

namespace {

std::string to_lower_ascii(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

class AvLogLevelGuard {
public:
    explicit AvLogLevelGuard(int new_level) : prev_level_(av_log_get_level()) {
        av_log_set_level(new_level);
    }
    ~AvLogLevelGuard() { av_log_set_level(prev_level_); }

private:
    int prev_level_;
};

// Describe the pixel layout actually selected by the backend, including SDR
// fallbacks. The RGB converter, bitstream VUI and transport must agree.
VideoEncodeConfig output_config(VideoEncodeConfig cfg, AVPixelFormat format) {
    cfg.color_depth = format == AV_PIX_FMT_P010LE ? ColorDepth::BIT10_HDR : ColorDepth::BIT8_SDR;
    cfg.chroma = format == AV_PIX_FMT_YUV444P ? ChromaFormat::YUV444 : ChromaFormat::YUV420;
    return cfg;
}

void configure_common_rc(AVCodecContext* ctx, const VideoEncodeConfig& cfg) {
    ctx->width = static_cast<int>(cfg.width);
    ctx->height = static_cast<int>(cfg.height);
    ctx->time_base = AVRational{1, static_cast<int>(cfg.fps)};
    ctx->framerate = AVRational{static_cast<int>(cfg.fps), 1};
    ctx->sample_aspect_ratio = AVRational{1, 1};
    ctx->gop_size = static_cast<int>(cfg.fps * 2);
    ctx->max_b_frames = 0;
    ctx->bit_rate = static_cast<int64_t>(cfg.bitrate_kbps) * 1000;
    if (cfg.color_depth == ColorDepth::BIT10_HDR) {
        ctx->colorspace = AVCOL_SPC_BT2020_NCL;
        ctx->color_range = AVCOL_RANGE_MPEG;
        ctx->color_primaries = AVCOL_PRI_BT2020;
        ctx->color_trc = AVCOL_TRC_SMPTE2084;
    } else {
        ctx->colorspace = AVCOL_SPC_BT709;
        ctx->color_range = AVCOL_RANGE_MPEG;
        ctx->color_primaries = AVCOL_PRI_BT709;
        ctx->color_trc = AVCOL_TRC_BT709;
    }
}

void apply_vulkan_codec_opts(AVCodecContext* ctx,
                             const VideoEncodeConfig& cfg,
                             AVPixelFormat sw_fmt,
                             const char* tune_opt,
                             bool allow_intra_refresh,
                             bool& out_vk_ir) {
    if (cfg.rc_mode == RateControlMode::CQP) {
        av_opt_set(ctx->priv_data, "rc_mode", "cqp", 0);
        av_opt_set_int(ctx->priv_data, "qp", 22, 0);
    } else if (cfg.rc_mode == RateControlMode::VBR) {
        ctx->rc_max_rate = static_cast<int64_t>(cfg.bitrate_kbps) * 1250;
        ctx->rc_buffer_size = static_cast<int>(cfg.bitrate_kbps * 1000 / 2);
        av_opt_set(ctx->priv_data, "rc_mode", "vbr", 0);
    } else {
        ctx->rc_max_rate = static_cast<int64_t>(cfg.bitrate_kbps) * 1000;
        ctx->rc_buffer_size = std::max(64000, static_cast<int>(cfg.bitrate_kbps * 1000 / 4));
        av_opt_set(ctx->priv_data, "rc_mode", "cbr", 0);
    }

    av_opt_set(ctx->priv_data, "tune", tune_opt, 0);
    av_opt_set(ctx->priv_data, "usage", "stream", 0);
    av_opt_set(ctx->priv_data, "content",
               (cfg.chroma == ChromaFormat::YUV444 || cfg.preset == StreamPreset::DESKTOP_444)
                   ? "desktop"
                   : "rendered",
               0);
    av_opt_set_int(ctx->priv_data, "async_depth", 1, 0);
    av_opt_set_int(ctx->priv_data, "b_depth", 1, 0);
    if (cfg.codec == VideoCodec::H264) {
        av_opt_set(ctx->priv_data, "units", "aud+identifier+timing+recovery", 0);
    }
    out_vk_ir = false;
    if (cfg.intra_refresh && allow_intra_refresh) {
        out_vk_ir = (av_opt_set_int(ctx->priv_data, "intra_refresh", 1, 0) >= 0);
    }

    if (cfg.codec == VideoCodec::H264) {
        ctx->profile = (sw_fmt == AV_PIX_FMT_YUV444P) ? AV_PROFILE_H264_HIGH_444_PREDICTIVE : AV_PROFILE_H264_MAIN;
    } else if (cfg.codec == VideoCodec::HEVC) {
        if (sw_fmt == AV_PIX_FMT_P010LE) ctx->profile = AV_PROFILE_HEVC_MAIN_10;
        else if (sw_fmt == AV_PIX_FMT_YUV444P) ctx->profile = AV_PROFILE_HEVC_REXT;
        else ctx->profile = AV_PROFILE_HEVC_MAIN;
    }
}

void apply_vaapi_codec_opts(AVCodecContext* ctx, const VideoEncodeConfig& cfg, AVPixelFormat sw_fmt) {
    ctx->rc_max_rate = static_cast<int64_t>(cfg.bitrate_kbps) * 1250;
    ctx->rc_buffer_size = static_cast<int>(cfg.bitrate_kbps * 1000 / 2);
    if (cfg.codec == VideoCodec::H264) {
        ctx->profile = AV_PROFILE_H264_MAIN;
    } else if (cfg.codec == VideoCodec::HEVC) {
        ctx->profile = (sw_fmt == AV_PIX_FMT_P010LE) ? AV_PROFILE_HEVC_MAIN_10 : AV_PROFILE_HEVC_MAIN;
    }
    av_opt_set(ctx->priv_data, "rc_mode",
               (cfg.rc_mode == RateControlMode::CQP) ? "CQP"
               : (cfg.rc_mode == RateControlMode::CBR ? "CBR" : "VBR"),
               0);
    av_opt_set_int(ctx->priv_data, "async_depth", 1, 0);
}

bool has_nvidia_cuda_runtime() {
    if (void* cuda = ::dlopen("libcuda.so.1", RTLD_LAZY | RTLD_LOCAL)) {
        ::dlclose(cuda);
        return true;
    }
    return false;
}

#if RAGUDESK_HAVE_FFMPEG_DRM
AVPixelFormat drm_fourcc_to_av_pixfmt(uint32_t f) {
    constexpr uint32_t kXrgb = 0x34325258u; // 'XR24'
    constexpr uint32_t kArgb = 0x34325241u; // 'AR24'
    constexpr uint32_t kXbgr = 0x34324258u; // 'XB24'
    constexpr uint32_t kAbgr = 0x34324241u; // 'AB24'
    if (f == kXrgb) return AV_PIX_FMT_BGR0;
    if (f == kArgb) return AV_PIX_FMT_BGRA;
    if (f == kXbgr) return AV_PIX_FMT_RGB0;
    if (f == kAbgr) return AV_PIX_FMT_RGBA;
    return AV_PIX_FMT_NONE;
}

struct DrmFrameLease {
    AVDRMFrameDescriptor desc{};
    int fd = -1;
};

AVFrame* wrap_dmabuf_as_drm_frame(const CapturedFrame& frame, AVBufferRef* drm_frames_ctx, int64_t pts) {
    if (!drm_frames_ctx || frame.dmabuf_fd < 0) return nullptr;
    int dup_fd = ::fcntl(frame.dmabuf_fd, F_DUPFD_CLOEXEC, 3);
    if (dup_fd < 0) return nullptr;

    auto* lease = new DrmFrameLease{};
    lease->fd = dup_fd;
    lease->desc.nb_objects = 1;
    lease->desc.objects[0].fd = dup_fd;
    lease->desc.objects[0].size = frame.dmabuf_size
                                      ? static_cast<size_t>(frame.dmabuf_size)
                                      : static_cast<size_t>(frame.dmabuf_stride) * frame.height;
    lease->desc.objects[0].format_modifier = frame.drm_modifier;
    lease->desc.nb_layers = 1;
    lease->desc.layers[0].format = frame.drm_format;
    lease->desc.layers[0].nb_planes = 1;
    lease->desc.layers[0].planes[0].object_index = 0;
    lease->desc.layers[0].planes[0].offset = static_cast<ptrdiff_t>(frame.dmabuf_offset);
    lease->desc.layers[0].planes[0].pitch = static_cast<ptrdiff_t>(frame.dmabuf_stride);

    AVBufferRef* desc_buf = av_buffer_create(
        reinterpret_cast<uint8_t*>(&lease->desc),
        sizeof(lease->desc),
        [](void* opaque, uint8_t*) {
            auto* l = static_cast<DrmFrameLease*>(opaque);
            if (l) {
                if (l->fd >= 0) ::close(l->fd);
                delete l;
            }
        },
        lease, 0);
    if (!desc_buf) {
        ::close(dup_fd);
        delete lease;
        return nullptr;
    }

    AVFrame* drm_f = av_frame_alloc();
    if (!drm_f) {
        av_buffer_unref(&desc_buf);
        return nullptr;
    }
    drm_f->format = AV_PIX_FMT_DRM_PRIME;
    drm_f->width = static_cast<int>(frame.width);
    drm_f->height = static_cast<int>(frame.height);
    drm_f->pts = pts;
    drm_f->buf[0] = desc_buf;
    drm_f->data[0] = desc_buf->data;
    drm_f->hw_frames_ctx = av_buffer_ref(drm_frames_ctx);
    return drm_f;
}
#endif

uint64_t steady_now_us_local() {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

#if RAGUDESK_HAVE_FFMPEG_VULKAN && RAGUDESK_HAVE_FFMPEG_DRM && defined(RAGUDESK_HAVE_AVFILTER) && RAGUDESK_HAVE_AVFILTER
bool probe_libplacebo_vulkan_rb_swapped(AVBufferRef* vk_device_ctx, AVPixelFormat src_sw_fmt) {
    if (!vk_device_ctx ||
        (src_sw_fmt != AV_PIX_FMT_BGR0 && src_sw_fmt != AV_PIX_FMT_BGRA)) {
        return false;
    }

    static std::mutex probe_mu;
    static int bgr0_swapped = -1;
    static int bgra_swapped = -1;
    std::lock_guard<std::mutex> lk(probe_mu);

    int& cached = (src_sw_fmt == AV_PIX_FMT_BGR0) ? bgr0_swapped : bgra_swapped;
    if (cached >= 0) {
        return cached != 0;
    }

    constexpr int kProbeDim = 64;
    bool swapped = false;

    AVBufferRef* vk_fc = nullptr;
    AVFrame* sw = nullptr;
    AVFrame* vk = nullptr;
    AVFrame* out_hw = nullptr;
    AVFrame* out_sw = nullptr;
    AVFilterGraph* graph = nullptr;

    do {
        const AVFilter* buf_src = avfilter_get_by_name("buffer");
        const AVFilter* plc_filt = avfilter_get_by_name("libplacebo");
        const AVFilter* buf_sink = avfilter_get_by_name("buffersink");
        if (!buf_src || !plc_filt || !buf_sink) break;

        vk_fc = av_hwframe_ctx_alloc(vk_device_ctx);
        if (!vk_fc) break;
        auto* vfc = reinterpret_cast<AVHWFramesContext*>(vk_fc->data);
        vfc->format = AV_PIX_FMT_VULKAN;
        vfc->sw_format = src_sw_fmt;
        vfc->width = kProbeDim;
        vfc->height = kProbeDim;
        vfc->initial_pool_size = 2;
        if (av_hwframe_ctx_init(vk_fc) < 0) break;

        sw = av_frame_alloc();
        vk = av_frame_alloc();
        out_hw = av_frame_alloc();
        out_sw = av_frame_alloc();
        if (!sw || !vk || !out_hw || !out_sw) break;

        sw->format = src_sw_fmt;
        sw->width = kProbeDim;
        sw->height = kProbeDim;
        if (av_frame_get_buffer(sw, 32) < 0) break;

        // Logical pure Red in BGR0/BGRA little-endian: [B=0, G=0, R=255, X/A=255]
        for (int y = 0; y < kProbeDim; ++y) {
            uint8_t* row = sw->data[0] + y * sw->linesize[0];
            for (int x = 0; x < kProbeDim; ++x) {
                uint8_t* p = row + x * 4;
                p[0] = 0;
                p[1] = 0;
                p[2] = 255;
                p[3] = 255;
            }
        }

        if (av_hwframe_get_buffer(vk_fc, vk, 0) < 0) break;
        if (av_hwframe_transfer_data(vk, sw, 0) < 0) break;
        vk->pts = 0;

        graph = avfilter_graph_alloc();
        if (!graph) break;

        AVFilterContext* src_ctx = avfilter_graph_alloc_filter(graph, buf_src, "in");
        if (!src_ctx) break;
        AVBufferSrcParameters* spar = av_buffersrc_parameters_alloc();
        if (!spar) break;
        spar->format = AV_PIX_FMT_VULKAN;
        spar->width = kProbeDim;
        spar->height = kProbeDim;
        spar->time_base = AVRational{1, 60};
        spar->sample_aspect_ratio = AVRational{1, 1};
        spar->hw_frames_ctx = vk_fc;
        int r = av_buffersrc_parameters_set(src_ctx, spar);
        av_free(spar);
        if (r < 0 || avfilter_init_str(src_ctx, nullptr) < 0) break;

        AVFilterContext* plc_ctx = avfilter_graph_alloc_filter(graph, plc_filt, "placebo");
        if (!plc_ctx) break;
        plc_ctx->hw_device_ctx = av_buffer_ref(vk_device_ctx);
        if (!plc_ctx->hw_device_ctx) break;
        static constexpr char kProbePlcArgs[] =
            "format=nv12:colorspace=bt709:range=tv:upscaler=none:downscaler=none:"
            "dithering=none:peak_detect=0:sigmoid=0:skip_aa=1:disable_linear=1:"
            "apply_filmgrain=0:apply_dolbyvision=0:frame_mixer=none";
        if (avfilter_init_str(plc_ctx, kProbePlcArgs) < 0) break;

        AVFilterContext* sink_ctx = avfilter_graph_alloc_filter(graph, buf_sink, "out");
        if (!sink_ctx || avfilter_init_str(sink_ctx, nullptr) < 0) break;

        if (avfilter_link(src_ctx, 0, plc_ctx, 0) < 0 ||
            avfilter_link(plc_ctx, 0, sink_ctx, 0) < 0 ||
            avfilter_graph_config(graph, nullptr) < 0) {
            break;
        }

        if (av_buffersrc_add_frame_flags(src_ctx, vk, AV_BUFFERSRC_FLAG_KEEP_REF) < 0) break;
        int grc = av_buffersink_get_frame(sink_ctx, out_hw);
        if (grc == AVERROR(EAGAIN)) {
            vk->pts = 1;
            if (av_buffersrc_add_frame_flags(src_ctx, vk, 0) < 0) break;
            grc = av_buffersink_get_frame(sink_ctx, out_hw);
        }
        if (grc < 0) break;

        if (av_hwframe_transfer_data(out_sw, out_hw, 0) < 0) break;
        if (out_sw->format != AV_PIX_FMT_NV12 || !out_sw->data[1]) break;

        const int cx = kProbeDim / 2;
        const int cy = kProbeDim / 2;
        const uint8_t u = out_sw->data[1][(cy / 2) * out_sw->linesize[1] + (cx / 2) * 2 + 0];
        const uint8_t v = out_sw->data[1][(cy / 2) * out_sw->linesize[1] + (cx / 2) * 2 + 1];
        // Pure Red in BT.709 NV12 has U~102, V~240; swapped Blue has U~240, V~118.
        swapped = (u > 170 && v < 140);
        cached = swapped ? 1 : 0;
    } while (false);

    if (graph) avfilter_graph_free(&graph);
    if (out_sw) av_frame_free(&out_sw);
    if (out_hw) av_frame_free(&out_hw);
    if (vk) av_frame_free(&vk);
    if (sw) av_frame_free(&sw);
    if (vk_fc) av_buffer_unref(&vk_fc);
    return swapped;
}
#endif

} // namespace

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
#if defined(RAGUDESK_HAVE_AVFILTER) && RAGUDESK_HAVE_AVFILTER
    if (vk_filt_graph_) {
        avfilter_graph_free(&vk_filt_graph_);
        vk_filt_src_ = nullptr;
        vk_filt_sink_ = nullptr;
    }
    if (va_filt_graph_) {
        avfilter_graph_free(&va_filt_graph_);
        va_filt_src_ = nullptr;
        va_filt_sink_ = nullptr;
    }
    if (vk_import_frames_ctx_) {
        av_buffer_unref(&vk_import_frames_ctx_);
    }
    if (va_import_frames_ctx_) {
        av_buffer_unref(&va_import_frames_ctx_);
    }
    if (drm_frames_ctx_) {
        av_buffer_unref(&drm_frames_ctx_);
    }
    vk_import_sw_fmt_ = AV_PIX_FMT_NONE;
    va_import_sw_fmt_ = AV_PIX_FMT_NONE;
    vk_filt_qpts_ = 0;
    vk_filt_primed_ = false;
#endif
    if (hw_frames_ctx_) {
        av_buffer_unref(&hw_frames_ctx_);
    }
    if (hw_device_ctx_) {
        av_buffer_unref(&hw_device_ctx_);
    }
    if (drm_device_ctx_) {
        av_buffer_unref(&drm_device_ctx_);
    }
    vk_dmabuf_disabled_ = false;
    va_dmabuf_disabled_ = false;
    last_hw_reopen_us_ = 0;
    active_tune_ = "ull";
    active_vk_ir_ = false;
    active_cfg_ = VideoEncodeConfig{};
    use_hw_transfer_ = false;
    use_vulkan_ = false;
    use_vaapi_ = false;
    zero_copy_active_ = false;
    sw_pix_fmt_ = AV_PIX_FMT_YUV420P;
    cached_param_sets_.clear();
}

bool FFmpegVideoEncoder::init_sw_buffers_and_sws(uint32_t width, uint32_t height, AVPixelFormat pix_fmt) {
    sw_frame_ = av_frame_alloc();
    pkt_ = av_packet_alloc();
    if (!sw_frame_ || !pkt_) return false;

    sw_frame_->format = pix_fmt;
    sw_frame_->width = static_cast<int>(width);
    sw_frame_->height = static_cast<int>(height);
    if (av_frame_get_buffer(sw_frame_, 32) < 0) return false;

    sws_ = sws_getContext(static_cast<int>(width), static_cast<int>(height), AV_PIX_FMT_BGRA,
                          static_cast<int>(width), static_cast<int>(height), pix_fmt,
                          SWS_FAST_BILINEAR, nullptr, nullptr, nullptr);
    if (!sws_) return false;
    const int* coeffs = sws_getCoefficients(
        color_depth_ == ColorDepth::BIT10_HDR ? SWS_CS_BT2020 : SWS_CS_ITU709);
    if (sws_setColorspaceDetails(sws_, coeffs, 1, coeffs, 0, 0, 1 << 16, 1 << 16) < 0) return false;
    sw_pix_fmt_ = pix_fmt;
    return true;
}

bool FFmpegVideoEncoder::init(uint32_t width, uint32_t height, uint32_t fps,
                              uint32_t bitrate_kbps, VideoCodec codec, bool prefer_hw) {
    VideoEncodeConfig cfg{};
    cfg.width = width;
    cfg.height = height;
    cfg.fps = fps;
    cfg.bitrate_kbps = bitrate_kbps;
    cfg.codec = codec;
    cfg.prefer_hw = prefer_hw;
    return init(cfg);
}

bool FFmpegVideoEncoder::init(const VideoEncodeConfig& cfg_in) {
    std::lock_guard<std::mutex> lk(mu_);
    cleanup();

    VideoEncodeConfig cfg = cfg_in;
    cfg.width = cfg.width & ~1u;
    cfg.height = cfg.height & ~1u;
    if (cfg.width < 64 || cfg.height < 64 || cfg.fps == 0) return false;

    width_ = cfg.width;
    height_ = cfg.height;
    fps_ = cfg.fps;
    codec_ = cfg.codec;
    chroma_ = cfg.chroma;
    color_depth_ = cfg.color_depth;
    intra_refresh_ = false;
    pts_ = 0;
    force_idr_ = true;

    const char* env_enc = std::getenv("RAGUDESK_ENCODER");
    std::string forced = env_enc ? to_lower_ascii(env_enc) : "";
    if (forced.empty() && cfg.backend_pref != EncoderBackendPref::AUTO) {
        switch (cfg.backend_pref) {
            case EncoderBackendPref::VULKAN: forced = "vulkan"; break;
            case EncoderBackendPref::NVENC: forced = "nvenc"; break;
            case EncoderBackendPref::VAAPI: forced = "vaapi"; break;
            case EncoderBackendPref::SOFTWARE: forced = "x264"; break;
            default: break;
        }
    }
    const char* env_strict = std::getenv("RAGUDESK_ENCODER_STRICT");
    bool strict = env_strict && (std::string(env_strict) == "1" || to_lower_ascii(env_strict) == "true");

    auto try_sw_fallback = [&]() -> bool {
        cleanup();
        VideoEncodeConfig sw_cfg = cfg;
        sw_cfg.codec = VideoCodec::H264;
        if (init_libx264(sw_cfg)) {
            codec_ = VideoCodec::H264;
            return true;
        }
        cleanup();
        if (init_sw_openh264(sw_cfg)) {
            codec_ = VideoCodec::H264;
            return true;
        }
        cleanup();
        return false;
    };

    auto try_codec_sequence = [&](auto&& fn) -> bool {
        if (fn(cfg)) return true;
        cleanup();
        if (cfg.codec == VideoCodec::AV1) {
            VideoEncodeConfig c_hevc = cfg;
            c_hevc.codec = VideoCodec::HEVC;
            if (fn(c_hevc)) return true;
            cleanup();
        }
        if (cfg.codec != VideoCodec::H264) {
            VideoEncodeConfig c_h264 = cfg;
            c_h264.codec = VideoCodec::H264;
            if (fn(c_h264)) return true;
            cleanup();
        }
        return false;
    };

    if (!forced.empty() && forced != "auto") {
        if (forced == "vulkan") {
            if (try_codec_sequence([&](const VideoEncodeConfig& c) { return init_vulkan(c); })) return true;
            return strict ? false : try_sw_fallback();
        }
        if (forced == "nvenc") {
            if (try_codec_sequence([&](const VideoEncodeConfig& c) { return init_nvenc(c); })) return true;
            return strict ? false : try_sw_fallback();
        }
        if (forced == "vaapi") {
            if (try_codec_sequence([&](const VideoEncodeConfig& c) { return init_vaapi(c); })) return true;
            return strict ? false : try_sw_fallback();
        }
        if (forced == "x264" || forced == "libx264") {
            if (init_libx264(cfg)) return true;
            cleanup();
            return strict ? false : try_sw_fallback();
        }
        if (forced == "openh264" || forced == "libopenh264") {
            if (init_sw_openh264(cfg)) return true;
            cleanup();
            return strict ? false : try_sw_fallback();
        }
    }

    if (cfg.prefer_hw) {
        const bool nvidia_present = has_nvidia_cuda_runtime();
        auto try_for_codec = [&](VideoCodec vc, bool exact_444) -> bool {
            VideoEncodeConfig c = cfg;
            c.codec = vc;
            if (nvidia_present) {
                if (init_nvenc(c, exact_444)) return true;
                cleanup();
                if (init_vulkan(c, exact_444)) return true;
                cleanup();
                if (!exact_444 && init_vaapi(c)) return true;
                cleanup();
            } else {
                // Non-NVIDIA Linux GPUs (AMD RADV, Intel ANV): for 4:2:0 prefer zero-copy
                // VAAPI + scale_vaapi first (bypasses 3D GFX ring contention during games);
                // keep Vulkan Video first for 4:4:4 or when scale_vaapi is absent.
#if RAGUDESK_HAVE_FFMPEG_DRM && defined(RAGUDESK_HAVE_AVFILTER) && RAGUDESK_HAVE_AVFILTER
                const bool has_vaapi_zc = (avfilter_get_by_name("scale_vaapi") != nullptr);
#else
                const bool has_vaapi_zc = false;
#endif
                if (!exact_444 && has_vaapi_zc) {
                    if (init_vaapi(c)) return true;
                    cleanup();
                    if (init_vulkan(c, exact_444)) return true;
                    cleanup();
                } else {
                    if (init_vulkan(c, exact_444)) return true;
                    cleanup();
                    if (!exact_444 && init_vaapi(c)) return true;
                    cleanup();
                }
            }
            return false;
        };

        if (cfg.chroma == ChromaFormat::YUV444 && forced.empty()) {
            // In AUTO mode, prioritize real 4:4:4 (HW first, then libx264 High 4:4:4 Predictive)
            // before falling back to 4:2:0 HW.
            if (try_for_codec(cfg.codec, true)) return true;
            if (cfg.codec != VideoCodec::H264 && try_for_codec(VideoCodec::H264, true)) return true;
            cleanup();
            VideoEncodeConfig sw444 = cfg;
            sw444.codec = VideoCodec::H264;
            if (init_libx264(sw444)) return true;
            cleanup();
        }

        if (try_for_codec(cfg.codec, false)) return true;
        if (cfg.codec == VideoCodec::AV1 && try_for_codec(VideoCodec::HEVC, false)) return true;
        if (cfg.codec != VideoCodec::H264 && try_for_codec(VideoCodec::H264, false)) return true;
    }

    return try_sw_fallback();
}

bool FFmpegVideoEncoder::init_vulkan(const VideoEncodeConfig& cfg, bool require_exact_444) {
#if RAGUDESK_HAVE_FFMPEG_VULKAN
    const char* cname = "h264_vulkan";
    if (cfg.codec == VideoCodec::HEVC) cname = "hevc_vulkan";
    else if (cfg.codec == VideoCodec::AV1) cname = "av1_vulkan";

    const AVCodec* enc = avcodec_find_encoder_by_name(cname);
    if (!enc) return false;

    VulkanGpuProbe vk = probe_vulkan_gpu();
    if (!vk.vulkan_available || vk.hw_device_index < 0) return false;
    if (cfg.codec == VideoCodec::H264 && !vk.has_encode_h264) return false;
    if (cfg.codec == VideoCodec::HEVC && !vk.has_encode_hevc) return false;
    if (cfg.codec == VideoCodec::AV1 && !vk.has_encode_av1) return false;

    const char* env_vk = std::getenv("RAGUDESK_VULKAN_DEVICE");
    std::string dev_arg = (env_vk && *env_vk) ? std::string(env_vk) : std::to_string(vk.hw_device_index);

    // Route libplacebo onto dedicated ACE async-compute queues when available so 3D games
    // saturating the GFX ring do not stall zero-copy CSC/encode.
    AVDictionary* vk_opts = nullptr;
    av_dict_set(&vk_opts, "disable_queues", "graphics", 0);
    int vk_rc = av_hwdevice_ctx_create(&hw_device_ctx_, AV_HWDEVICE_TYPE_VULKAN,
                                       dev_arg.c_str(), vk_opts, 0);
    av_dict_free(&vk_opts);
    if (vk_rc < 0) {
        if (av_hwdevice_ctx_create(&hw_device_ctx_, AV_HWDEVICE_TYPE_VULKAN,
                                   dev_arg.c_str(), nullptr, 0) < 0) {
            return false;
        }
    }

    // Attempt sw formats matching user chroma/bit-depth request, falling back cleanly to NV12 unless exact 4:4:4 is required.
    std::vector<AVPixelFormat> sw_cands;
    if (require_exact_444) {
        if (cfg.codec != VideoCodec::AV1) {
            sw_cands.push_back(AV_PIX_FMT_YUV444P);
        }
    } else {
        if (cfg.color_depth == ColorDepth::BIT10_HDR) {
            sw_cands.push_back(AV_PIX_FMT_P010LE);
        }
        if (cfg.chroma == ChromaFormat::YUV444 && cfg.codec != VideoCodec::AV1) {
            sw_cands.push_back(AV_PIX_FMT_YUV444P);
        }
        sw_cands.push_back(AV_PIX_FMT_NV12);
    }

    for (AVPixelFormat sw_fmt : sw_cands) {
        const char* tunes[] = {"ull", "ll", "default"};
        for (const char* tune_opt : tunes) {
            if (ctx_) avcodec_free_context(&ctx_);
            if (hw_frames_ctx_) av_buffer_unref(&hw_frames_ctx_);

            hw_frames_ctx_ = av_hwframe_ctx_alloc(hw_device_ctx_);
            if (!hw_frames_ctx_) continue;
            auto* fctx = reinterpret_cast<AVHWFramesContext*>(hw_frames_ctx_->data);
            fctx->format = AV_PIX_FMT_VULKAN;
            fctx->sw_format = sw_fmt;
            fctx->width = static_cast<int>(cfg.width);
            fctx->height = static_cast<int>(cfg.height);
            fctx->initial_pool_size = 8;
            if (av_hwframe_ctx_init(hw_frames_ctx_) < 0) {
                av_buffer_unref(&hw_frames_ctx_);
                continue;
            }

            ctx_ = avcodec_alloc_context3(enc);
            if (!ctx_) continue;
            const auto eff_cfg = output_config(cfg, sw_fmt);
            configure_common_rc(ctx_, eff_cfg);
            ctx_->pix_fmt = AV_PIX_FMT_VULKAN;
            ctx_->hw_frames_ctx = av_buffer_ref(hw_frames_ctx_);

            bool vk_ir = false;
            apply_vulkan_codec_opts(ctx_, eff_cfg, sw_fmt, tune_opt, vk.has_encode_intra_refresh, vk_ir);

            if (avcodec_open2(ctx_, enc, nullptr) < 0) {
                continue;
            }

            color_depth_ = eff_cfg.color_depth;
            chroma_ = eff_cfg.chroma;
            hw_frame_ = av_frame_alloc();
            if (!hw_frame_ || !init_sw_buffers_and_sws(cfg.width, cfg.height, sw_fmt)) {
                cleanup();
                return false;
            }

            use_hw_transfer_ = true;
            use_vulkan_ = true;
            use_vaapi_ = false;
            zero_copy_active_ = false; // becomes true dynamically when DMA-BUF frames succeed
            codec_ = cfg.codec;
            intra_refresh_ = vk_ir;
            encoder_name_ = cname;
            active_cfg_ = eff_cfg;
            active_tune_ = tune_opt;
            active_vk_ir_ = vk.has_encode_intra_refresh;
            cache_extradata();
            return true;
        }
    }

    cleanup();
    return false;
#else
    (void)cfg;
    (void)require_exact_444;
    return false;
#endif
}

bool FFmpegVideoEncoder::init_nvenc(const VideoEncodeConfig& cfg, bool require_exact_444) {
    const char* cname = "h264_nvenc";
    if (cfg.codec == VideoCodec::HEVC) cname = "hevc_nvenc";
    else if (cfg.codec == VideoCodec::AV1) cname = "av1_nvenc";

    const AVCodec* enc = avcodec_find_encoder_by_name(cname);
    if (!enc) return false;
    if (!has_nvidia_cuda_runtime()) return false;

    AVPixelFormat target_fmt = AV_PIX_FMT_NV12;
    if (cfg.color_depth == ColorDepth::BIT10_HDR && cfg.codec != VideoCodec::H264) {
        target_fmt = AV_PIX_FMT_P010LE;
    } else if (cfg.chroma == ChromaFormat::YUV444 && cfg.codec != VideoCodec::AV1) {
        target_fmt = AV_PIX_FMT_YUV444P;
    }

    auto try_open = [&](bool legacy_preset, AVPixelFormat fmt) -> bool {
        if (ctx_) avcodec_free_context(&ctx_);
        ctx_ = avcodec_alloc_context3(enc);
        if (!ctx_) return false;

        configure_common_rc(ctx_, output_config(cfg, fmt));
        ctx_->pix_fmt = fmt;
        ctx_->rc_max_rate = static_cast<int64_t>(cfg.bitrate_kbps) * (cfg.rc_mode == RateControlMode::CBR ? 1050 : 1250);
        ctx_->rc_buffer_size = std::max(64000, static_cast<int>(cfg.bitrate_kbps * 1000 / 4));

        if (cfg.codec == VideoCodec::H264) {
            ctx_->profile = (fmt == AV_PIX_FMT_YUV444P) ? AV_PROFILE_H264_HIGH_444_PREDICTIVE : AV_PROFILE_H264_MAIN;
        } else if (cfg.codec == VideoCodec::HEVC) {
            if (fmt == AV_PIX_FMT_P010LE) ctx_->profile = AV_PROFILE_HEVC_MAIN_10;
            else if (fmt == AV_PIX_FMT_YUV444P) ctx_->profile = AV_PROFILE_HEVC_REXT;
            else ctx_->profile = AV_PROFILE_HEVC_MAIN;
        }

        if (!legacy_preset) {
            av_opt_set(ctx_->priv_data, "preset", "p1", 0);
            av_opt_set(ctx_->priv_data, "tune", "ull", 0);
        } else {
            av_opt_set(ctx_->priv_data, "preset", "fast", 0);
        }
        av_opt_set(ctx_->priv_data, "rc",
                   (cfg.rc_mode == RateControlMode::CQP) ? "constqp"
                   : (cfg.rc_mode == RateControlMode::VBR ? "vbr" : "cbr"), 0);
        av_opt_set_int(ctx_->priv_data, "zerolatency", 1, 0);
        av_opt_set_int(ctx_->priv_data, "delay", 0, 0);
        av_opt_set_int(ctx_->priv_data, "bf", 0, 0);
        av_opt_set_int(ctx_->priv_data, "forced-idr", 1, 0);
        av_opt_set_int(ctx_->priv_data, "aud", 1, 0);
        av_opt_set_int(ctx_->priv_data, "no-scenecut", 1, 0);
        if (cfg.intra_refresh && cfg.codec != VideoCodec::AV1) {
            av_opt_set_int(ctx_->priv_data, "intra-refresh", 1, 0);
        }

        return avcodec_open2(ctx_, enc, nullptr) >= 0;
    };

    AVPixelFormat active_fmt = target_fmt;
    if (!try_open(false, active_fmt) && !try_open(true, active_fmt)) {
        if (!require_exact_444 && active_fmt != AV_PIX_FMT_NV12) {
            active_fmt = AV_PIX_FMT_NV12;
            if (!try_open(false, active_fmt) && !try_open(true, active_fmt)) {
                return false;
            }
        } else {
            return false;
        }
    }

    chroma_ = (active_fmt == AV_PIX_FMT_YUV444P) ? ChromaFormat::YUV444 : ChromaFormat::YUV420;
    color_depth_ = (active_fmt == AV_PIX_FMT_P010LE) ? ColorDepth::BIT10_HDR : ColorDepth::BIT8_SDR;
    if (!init_sw_buffers_and_sws(cfg.width, cfg.height, active_fmt)) {
        return false;
    }

    use_hw_transfer_ = false;
    use_vulkan_ = false;
    codec_ = cfg.codec;
    intra_refresh_ = (cfg.intra_refresh && cfg.codec != VideoCodec::AV1);
    encoder_name_ = cname;
    cache_extradata();
    return true;
}

bool FFmpegVideoEncoder::init_vaapi(const VideoEncodeConfig& cfg) {
    const char* cname = "h264_vaapi";
    if (cfg.codec == VideoCodec::HEVC) cname = "hevc_vaapi";
    else if (cfg.codec == VideoCodec::AV1) cname = "av1_vaapi";

    const AVCodec* enc = avcodec_find_encoder_by_name(cname);
    if (!enc) return false;

    AVPixelFormat target_sw = AV_PIX_FMT_NV12;
    if (cfg.color_depth == ColorDepth::BIT10_HDR && cfg.codec != VideoCodec::H264) {
        target_sw = AV_PIX_FMT_P010LE;
    }

    auto nodes = enumerate_vaapi_render_nodes();
    for (const auto& node : nodes) {
        for (AVPixelFormat sw_fmt : (target_sw != AV_PIX_FMT_NV12
                                         ? std::vector<AVPixelFormat>{target_sw, AV_PIX_FMT_NV12}
                                         : std::vector<AVPixelFormat>{AV_PIX_FMT_NV12})) {
            cleanup();

            if (av_hwdevice_ctx_create(&hw_device_ctx_, AV_HWDEVICE_TYPE_VAAPI,
                                       node.c_str(), nullptr, 0) < 0) {
                continue;
            }

            ctx_ = avcodec_alloc_context3(enc);
            if (!ctx_) continue;

            const auto eff_cfg = output_config(cfg, sw_fmt);
            configure_common_rc(ctx_, eff_cfg);
            ctx_->pix_fmt = AV_PIX_FMT_VAAPI;
            apply_vaapi_codec_opts(ctx_, eff_cfg, sw_fmt);

            hw_frames_ctx_ = av_hwframe_ctx_alloc(hw_device_ctx_);
            if (!hw_frames_ctx_) continue;
            auto* fctx = reinterpret_cast<AVHWFramesContext*>(hw_frames_ctx_->data);
            fctx->format = AV_PIX_FMT_VAAPI;
            fctx->sw_format = sw_fmt;
            fctx->width = static_cast<int>(cfg.width);
            fctx->height = static_cast<int>(cfg.height);
            fctx->initial_pool_size = 8;
            if (av_hwframe_ctx_init(hw_frames_ctx_) < 0) continue;

            ctx_->hw_frames_ctx = av_buffer_ref(hw_frames_ctx_);
            if (avcodec_open2(ctx_, enc, nullptr) < 0) continue;

            chroma_ = ChromaFormat::YUV420;
            color_depth_ = eff_cfg.color_depth;
            hw_frame_ = av_frame_alloc();
            if (!hw_frame_ || !init_sw_buffers_and_sws(cfg.width, cfg.height, sw_fmt)) {
                continue;
            }

            use_hw_transfer_ = true;
            use_vulkan_ = false;
            use_vaapi_ = true;
            zero_copy_active_ = false; // becomes true dynamically when DMA-BUF frames succeed
            codec_ = cfg.codec;
            encoder_name_ = cname;
            active_cfg_ = eff_cfg;
            cache_extradata();
            return true;
        }
    }

    cleanup();
    return false;
}

bool FFmpegVideoEncoder::init_libx264(const VideoEncodeConfig& cfg) {
    const AVCodec* enc = avcodec_find_encoder_by_name("libx264");
    if (!enc) return false;

    ctx_ = avcodec_alloc_context3(enc);
    if (!ctx_) return false;

    AVPixelFormat pix_fmt = cfg.chroma == ChromaFormat::YUV444 ? AV_PIX_FMT_YUV444P : AV_PIX_FMT_YUV420P;
    color_depth_ = ColorDepth::BIT8_SDR;
    configure_common_rc(ctx_, output_config(cfg, pix_fmt));
    ctx_->pix_fmt = pix_fmt;
    ctx_->rc_max_rate = static_cast<int64_t>(cfg.bitrate_kbps) * 1100;
    ctx_->rc_buffer_size = static_cast<int>(cfg.bitrate_kbps * 1000 / 10);
    ctx_->thread_count = 4;
    ctx_->thread_type = FF_THREAD_SLICE;

    // Retain in-loop deblocking and spatial AQ at normal frame rates.
    // Keep a tighter CPU budget for high-refresh gaming.
    av_opt_set(ctx_->priv_data, "preset", cfg.fps > 60 ? "ultrafast" : "superfast", 0);
    av_opt_set(ctx_->priv_data, "tune", "zerolatency", 0);
    av_opt_set_int(ctx_->priv_data, "forced-idr", 1, 0);
    av_opt_set(ctx_->priv_data, "x264-params", "repeat-headers=1:deblock=0,0:aq-mode=1:aq-strength=0.8", 0);
    if (cfg.intra_refresh) {
        av_opt_set(ctx_->priv_data, "intra-refresh", "1", 0);
    }

    if (avcodec_open2(ctx_, enc, nullptr) < 0) {
        if (pix_fmt != AV_PIX_FMT_YUV420P) {
            pix_fmt = AV_PIX_FMT_YUV420P;
            ctx_->pix_fmt = pix_fmt;
            if (avcodec_open2(ctx_, enc, nullptr) < 0) return false;
        } else {
            return false;
        }
    }
    if (!init_sw_buffers_and_sws(cfg.width, cfg.height, pix_fmt)) return false;

    use_hw_transfer_ = false;
    use_vulkan_ = false;
    codec_ = VideoCodec::H264;
    chroma_ = (pix_fmt == AV_PIX_FMT_YUV444P) ? ChromaFormat::YUV444 : ChromaFormat::YUV420;
    intra_refresh_ = cfg.intra_refresh;
    encoder_name_ = "libx264";
    cache_extradata();
    return true;
}

bool FFmpegVideoEncoder::init_sw_openh264(const VideoEncodeConfig& cfg) {
    const AVCodec* enc = avcodec_find_encoder_by_name("libopenh264");
    if (!enc) return false;

    ctx_ = avcodec_alloc_context3(enc);
    if (!ctx_) return false;

    color_depth_ = ColorDepth::BIT8_SDR;
    configure_common_rc(ctx_, output_config(cfg, AV_PIX_FMT_YUV420P));
    ctx_->pix_fmt = AV_PIX_FMT_YUV420P;
    ctx_->rc_max_rate = static_cast<int64_t>(cfg.bitrate_kbps) * 1100;
    ctx_->rc_buffer_size = static_cast<int>(cfg.bitrate_kbps * 1000 / 10);

    av_opt_set_int(ctx_->priv_data, "allow_skip_frames", 0, 0);
    av_opt_set(ctx_->priv_data, "slice_mode", "n_slices", 0);

    if (avcodec_open2(ctx_, enc, nullptr) < 0) return false;
    if (!init_sw_buffers_and_sws(cfg.width, cfg.height, AV_PIX_FMT_YUV420P)) return false;

    use_hw_transfer_ = false;
    use_vulkan_ = false;
    codec_ = VideoCodec::H264;
    chroma_ = ChromaFormat::YUV420;
    encoder_name_ = "libopenh264";
    cache_extradata();
    return true;
}

bool FFmpegVideoEncoder::reopen_hw_codec_for_bitrate_locked(uint32_t kbps) {
    if (!ctx_ || !hw_frames_ctx_) return false;
    const bool is_vaapi = (!use_vulkan_ && encoder_name_.find("_vaapi") != std::string::npos);
    if (!use_vulkan_ && !is_vaapi) return false;

    const AVCodec* enc = avcodec_find_encoder_by_name(encoder_name_.c_str());
    if (!enc) return false;

    AVCodecContext* new_ctx = avcodec_alloc_context3(enc);
    if (!new_ctx) return false;

    VideoEncodeConfig next_cfg = active_cfg_;
    if (next_cfg.width == 0 || next_cfg.height == 0) {
        next_cfg.width = width_;
        next_cfg.height = height_;
        next_cfg.fps = fps_;
        next_cfg.codec = codec_;
        next_cfg.chroma = chroma_;
        next_cfg.color_depth = color_depth_;
    }
    next_cfg.bitrate_kbps = kbps;

    configure_common_rc(new_ctx, next_cfg);
    new_ctx->pix_fmt = use_vulkan_ ? AV_PIX_FMT_VULKAN : AV_PIX_FMT_VAAPI;
    new_ctx->hw_frames_ctx = av_buffer_ref(hw_frames_ctx_);
    if (!new_ctx->hw_frames_ctx) {
        avcodec_free_context(&new_ctx);
        return false;
    }

    if (use_vulkan_) {
        bool vk_ir = false;
        const char* tune = active_tune_.empty() ? "ull" : active_tune_.c_str();
        apply_vulkan_codec_opts(new_ctx, next_cfg, sw_pix_fmt_, tune, active_vk_ir_, vk_ir);
        intra_refresh_ = vk_ir;
    } else {
        apply_vaapi_codec_opts(new_ctx, next_cfg, sw_pix_fmt_);
    }

    if (avcodec_open2(new_ctx, enc, nullptr) < 0) {
        avcodec_free_context(&new_ctx);
        return false;
    }

    // Preserve hw_device_ctx_, hw_frames_ctx_, drm_device_ctx_, and libplacebo graph untouched.
    avcodec_free_context(&ctx_);
    ctx_ = new_ctx;
    active_cfg_.bitrate_kbps = kbps;
    cache_extradata();
    force_idr_ = true;
    return true;
}

bool FFmpegVideoEncoder::set_bitrate(uint32_t bitrate_kbps) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!ctx_) return false;
    uint32_t kbps = std::clamp<uint32_t>(bitrate_kbps, 1000, 200000);
    if (use_vulkan_ || use_vaapi_ || encoder_name_.find("_vaapi") != std::string::npos) {
        const uint32_t cur = active_cfg_.bitrate_kbps;
        if (cur == kbps) return true;
        const uint32_t diff = (kbps > cur) ? (kbps - cur) : (cur - kbps);
        // Avoid synchronous HW encoder re-open + IDR stutter for minor ABR micro-steps (< 12%).
        if (cur > 0 && static_cast<uint64_t>(diff) * 100ULL < static_cast<uint64_t>(cur) * 12ULL) {
            return true;
        }
        const uint64_t now_us = steady_now_us_local();
        const bool urgent_drop = (kbps < cur) &&
                                 (static_cast<uint64_t>(diff) * 100ULL >= static_cast<uint64_t>(cur) * 25ULL);
        if (last_hw_reopen_us_ != 0 && (now_us - last_hw_reopen_us_) < 2000000ULL && !urgent_drop) {
            return true;
        }
        if (reopen_hw_codec_for_bitrate_locked(kbps)) {
            last_hw_reopen_us_ = now_us;
            return true;
        }
        return false;
    }
    ctx_->bit_rate = static_cast<int64_t>(kbps) * 1000;
    ctx_->rc_max_rate = static_cast<int64_t>(kbps) * 1150;
    ctx_->rc_buffer_size = std::max(64000, static_cast<int>(kbps * 1000 / 4));
    return true;
}

bool FFmpegVideoEncoder::try_upload_dmabuf_to_vulkan(const CapturedFrame& frame, AVFrame*& out_hw_frame) {
#if RAGUDESK_HAVE_FFMPEG_VULKAN && RAGUDESK_HAVE_FFMPEG_DRM && defined(RAGUDESK_HAVE_AVFILTER) && RAGUDESK_HAVE_AVFILTER
    if (!use_vulkan_ || vk_dmabuf_disabled_ || frame.dmabuf_fd < 0 || frame.drm_format == 0 ||
        frame.width != width_ || frame.height != height_ || frame.dmabuf_stride == 0) {
        return false;
    }

    AVPixelFormat src_sw_fmt = drm_fourcc_to_av_pixfmt(frame.drm_format);
    if (src_sw_fmt == AV_PIX_FMT_NONE) return false;
    if (!avfilter_get_by_name("libplacebo")) {
        vk_dmabuf_disabled_ = true;
        return false;
    }

    auto fail_and_disable = [&](const char* stage, int err) -> bool {
        char errbuf[128]{};
        av_strerror(err, errbuf, sizeof(errbuf));
        std::cerr << "[FFmpegEncoder] Vulkan DMA-BUF zero-copy disabled (" << stage
                  << ": " << errbuf << "), falling back to CPU/HW transfer\n";
        if (vk_filt_graph_) {
            avfilter_graph_free(&vk_filt_graph_);
            vk_filt_src_ = nullptr;
            vk_filt_sink_ = nullptr;
        }
        if (vk_import_frames_ctx_) av_buffer_unref(&vk_import_frames_ctx_);
        if (drm_frames_ctx_) av_buffer_unref(&drm_frames_ctx_);
        vk_import_sw_fmt_ = AV_PIX_FMT_NONE;
        vk_filt_qpts_ = 0;
        vk_filt_primed_ = false;
        vk_dmabuf_disabled_ = true;
        return false;
    };

    if (!drm_device_ctx_) {
        std::string node = find_primary_drm_render_node();
        int drc = av_hwdevice_ctx_create(&drm_device_ctx_, AV_HWDEVICE_TYPE_DRM, node.c_str(), nullptr, 0);
        if (drc < 0) {
            drm_device_ctx_ = nullptr;
            return fail_and_disable("av_hwdevice_ctx_create(DRM)", drc);
        }
    }

    if (!vk_filt_graph_ || vk_import_sw_fmt_ != src_sw_fmt) {
        if (vk_filt_graph_) {
            avfilter_graph_free(&vk_filt_graph_);
            vk_filt_src_ = nullptr;
            vk_filt_sink_ = nullptr;
        }
        if (vk_import_frames_ctx_) av_buffer_unref(&vk_import_frames_ctx_);
        if (drm_frames_ctx_) av_buffer_unref(&drm_frames_ctx_);

        drm_frames_ctx_ = av_hwframe_ctx_alloc(drm_device_ctx_);
        if (!drm_frames_ctx_) return fail_and_disable("av_hwframe_ctx_alloc(DRM)", AVERROR(ENOMEM));
        auto* dfc = reinterpret_cast<AVHWFramesContext*>(drm_frames_ctx_->data);
        dfc->format = AV_PIX_FMT_DRM_PRIME;
        dfc->sw_format = src_sw_fmt;
        dfc->width = static_cast<int>(width_);
        dfc->height = static_cast<int>(height_);
        int r = av_hwframe_ctx_init(drm_frames_ctx_);
        if (r < 0) return fail_and_disable("av_hwframe_ctx_init(DRM)", r);

        r = av_hwframe_ctx_create_derived(&vk_import_frames_ctx_, AV_PIX_FMT_VULKAN,
                                          hw_device_ctx_, drm_frames_ctx_, 0);
        if (r < 0 || !vk_import_frames_ctx_) {
            return fail_and_disable("av_hwframe_ctx_create_derived(VULKAN)", r);
        }

        vk_filt_graph_ = avfilter_graph_alloc();
        if (!vk_filt_graph_) return fail_and_disable("avfilter_graph_alloc", AVERROR(ENOMEM));

        const AVFilter* buf_src = avfilter_get_by_name("buffer");
        const AVFilter* plc_filt = avfilter_get_by_name("libplacebo");
        const AVFilter* buf_sink = avfilter_get_by_name("buffersink");
        if (!buf_src || !plc_filt || !buf_sink) {
            return fail_and_disable("avfilter_get_by_name", AVERROR_FILTER_NOT_FOUND);
        }

        vk_filt_src_ = avfilter_graph_alloc_filter(vk_filt_graph_, buf_src, "in");
        if (!vk_filt_src_) return fail_and_disable("alloc_filter(buffer)", AVERROR(ENOMEM));

        AVBufferSrcParameters* spar = av_buffersrc_parameters_alloc();
        if (!spar) return fail_and_disable("av_buffersrc_parameters_alloc", AVERROR(ENOMEM));
        spar->format = AV_PIX_FMT_VULKAN;
        spar->width = static_cast<int>(width_);
        spar->height = static_cast<int>(height_);
        spar->time_base = AVRational{1, static_cast<int>(std::max<uint32_t>(1, fps_))};
        spar->sample_aspect_ratio = AVRational{1, 1};
        spar->hw_frames_ctx = vk_import_frames_ctx_;
        r = av_buffersrc_parameters_set(vk_filt_src_, spar);
        av_free(spar);
        if (r < 0) return fail_and_disable("av_buffersrc_parameters_set", r);
        r = avfilter_init_str(vk_filt_src_, nullptr);
        if (r < 0) return fail_and_disable("init(buffer)", r);

        AVFilterContext* plc_ctx = avfilter_graph_alloc_filter(vk_filt_graph_, plc_filt, "placebo");
        if (!plc_ctx) return fail_and_disable("alloc_filter(libplacebo)", AVERROR(ENOMEM));
        plc_ctx->hw_device_ctx = av_buffer_ref(hw_device_ctx_);

        if (probe_libplacebo_vulkan_rb_swapped(hw_device_ctx_, src_sw_fmt)) {
            static constexpr char kRbSwapHook[] =
                "//!HOOK MAIN\n"
                "//!BIND HOOKED\n"
                "vec4 hook() { return HOOKED_tex(HOOKED_pos).bgra; }\n";
            int hrc = av_opt_set_bin(plc_ctx->priv, "custom_shader_bin",
                                     reinterpret_cast<const uint8_t*>(kRbSwapHook),
                                     static_cast<int>(sizeof(kRbSwapHook) - 1), 0);
            if (hrc < 0) {
                return fail_and_disable("av_opt_set_bin(custom_shader_bin)", hrc);
            }
            std::cerr << "[FFmpegEncoder] Vulkan libplacebo BGR->RGB channel swap detected; enabled zero-copy .bgra hook\n";
        }

        const char* target_fmt_name = "nv12";
        const char* plc_args = "format=nv12:colorspace=bt709:range=tv:upscaler=none:downscaler=none:dithering=none:peak_detect=0:sigmoid=0:skip_aa=1:disable_linear=1:apply_filmgrain=0:apply_dolbyvision=0:frame_mixer=none";
        if (sw_pix_fmt_ == AV_PIX_FMT_P010LE) {
            target_fmt_name = "p010le";
            plc_args = "format=p010le:colorspace=bt2020nc:color_primaries=bt2020:color_trc=smpte2084:range=tv:upscaler=none:downscaler=none:dithering=none:peak_detect=0:sigmoid=0:skip_aa=1:disable_linear=1:apply_filmgrain=0:apply_dolbyvision=0:frame_mixer=none";
        } else if (sw_pix_fmt_ == AV_PIX_FMT_YUV444P) {
            target_fmt_name = "yuv444p";
            plc_args = "format=yuv444p:colorspace=bt709:range=tv:upscaler=none:downscaler=none:dithering=none:peak_detect=0:sigmoid=0:skip_aa=1:disable_linear=1:apply_filmgrain=0:apply_dolbyvision=0:frame_mixer=none";
        }
        (void)target_fmt_name;
        r = avfilter_init_str(plc_ctx, plc_args);
        if (r < 0) return fail_and_disable("init(libplacebo)", r);

        vk_filt_sink_ = avfilter_graph_alloc_filter(vk_filt_graph_, buf_sink, "out");
        if (!vk_filt_sink_) return fail_and_disable("alloc_filter(buffersink)", AVERROR(ENOMEM));
        r = avfilter_init_str(vk_filt_sink_, nullptr);
        if (r < 0) return fail_and_disable("init(buffersink)", r);

        if ((r = avfilter_link(vk_filt_src_, 0, plc_ctx, 0)) < 0 ||
            (r = avfilter_link(plc_ctx, 0, vk_filt_sink_, 0)) < 0 ||
            (r = avfilter_graph_config(vk_filt_graph_, nullptr)) < 0) {
            return fail_and_disable("avfilter_graph_config", r);
        }
        vk_import_sw_fmt_ = src_sw_fmt;
        vk_filt_qpts_ = 0;
        vk_filt_primed_ = false;
    }

    AVFrame* drm_f = wrap_dmabuf_as_drm_frame(frame, drm_frames_ctx_, pts_);
    if (!drm_f) return false;
    AVFrame* vk_src_f = av_frame_alloc();
    if (!vk_src_f) {
        av_frame_free(&drm_f);
        return false;
    }

    vk_src_f->format = AV_PIX_FMT_VULKAN;
    vk_src_f->width = static_cast<int>(width_);
    vk_src_f->height = static_cast<int>(height_);
    vk_src_f->pts = pts_;
    vk_src_f->hw_frames_ctx = av_buffer_ref(vk_import_frames_ctx_);

    int rc = av_hwframe_map(vk_src_f, drm_f, AV_HWFRAME_MAP_READ);
    av_frame_free(&drm_f);
    if (rc < 0) {
        av_frame_free(&vk_src_f);
        return fail_and_disable("av_hwframe_map(DRM->VULKAN)", rc);
    }

    vk_src_f->pts = vk_filt_qpts_++;
    if (!vk_filt_primed_) {
        rc = av_buffersrc_add_frame_flags(vk_filt_src_, vk_src_f, AV_BUFFERSRC_FLAG_KEEP_REF);
        if (rc < 0) {
            av_frame_free(&vk_src_f);
            return fail_and_disable("av_buffersrc_add_frame(prime)", rc);
        }
        av_frame_unref(hw_frame_);
        rc = av_buffersink_get_frame(vk_filt_sink_, hw_frame_);
        if (rc == AVERROR(EAGAIN)) {
            // Prime libplacebo's pl_queue once at startup so subsequent steady-state frames
            // execute in a single GPU pass instead of 2x per frame.
            vk_src_f->pts = vk_filt_qpts_++;
            rc = av_buffersrc_add_frame_flags(vk_filt_src_, vk_src_f, 0);
            av_frame_free(&vk_src_f);
            if (rc < 0) {
                return fail_and_disable("av_buffersrc_add_frame(prime_flush)", rc);
            }
            av_frame_unref(hw_frame_);
            rc = av_buffersink_get_frame(vk_filt_sink_, hw_frame_);
        } else {
            av_frame_free(&vk_src_f);
        }
        if (rc < 0) {
            av_frame_unref(hw_frame_);
            return fail_and_disable("av_buffersink_get_frame(prime)", rc);
        }
        vk_filt_primed_ = true;
    } else {
        rc = av_buffersrc_add_frame_flags(vk_filt_src_, vk_src_f, 0);
        av_frame_free(&vk_src_f);
        if (rc < 0) {
            return fail_and_disable("av_buffersrc_add_frame", rc);
        }
        av_frame_unref(hw_frame_);
        rc = av_buffersink_get_frame(vk_filt_sink_, hw_frame_);
        if (rc < 0) {
            av_frame_unref(hw_frame_);
            return fail_and_disable("av_buffersink_get_frame", rc);
        }
    }

    out_hw_frame = hw_frame_;
    return true;
#else
    (void)frame;
    (void)out_hw_frame;
    return false;
#endif
}

bool FFmpegVideoEncoder::try_upload_dmabuf_to_vaapi(const CapturedFrame& frame, AVFrame*& out_hw_frame) {
#if RAGUDESK_HAVE_FFMPEG_DRM && defined(RAGUDESK_HAVE_AVFILTER) && RAGUDESK_HAVE_AVFILTER
    if (!use_vaapi_ || va_dmabuf_disabled_ || frame.dmabuf_fd < 0 || frame.drm_format == 0 ||
        frame.width != width_ || frame.height != height_ || frame.dmabuf_stride == 0) {
        return false;
    }

    AVPixelFormat src_sw_fmt = drm_fourcc_to_av_pixfmt(frame.drm_format);
    if (src_sw_fmt == AV_PIX_FMT_NONE) return false;
    if (!avfilter_get_by_name("scale_vaapi")) {
        va_dmabuf_disabled_ = true;
        return false;
    }

    auto fail_and_disable = [&](const char* stage, int err) -> bool {
        char errbuf[128]{};
        av_strerror(err, errbuf, sizeof(errbuf));
        std::cerr << "[FFmpegEncoder] VAAPI DMA-BUF zero-copy disabled (" << stage
                  << ": " << errbuf << "), falling back to CPU/HW transfer\n";
        if (va_filt_graph_) {
            avfilter_graph_free(&va_filt_graph_);
            va_filt_src_ = nullptr;
            va_filt_sink_ = nullptr;
        }
        if (va_import_frames_ctx_) av_buffer_unref(&va_import_frames_ctx_);
        if (drm_frames_ctx_) av_buffer_unref(&drm_frames_ctx_);
        va_import_sw_fmt_ = AV_PIX_FMT_NONE;
        va_dmabuf_disabled_ = true;
        return false;
    };

    if (!drm_device_ctx_) {
        std::string node = find_primary_drm_render_node();
        int drc = av_hwdevice_ctx_create(&drm_device_ctx_, AV_HWDEVICE_TYPE_DRM, node.c_str(), nullptr, 0);
        if (drc < 0) {
            drm_device_ctx_ = nullptr;
            return fail_and_disable("av_hwdevice_ctx_create(DRM)", drc);
        }
    }

    if (!va_filt_graph_ || va_import_sw_fmt_ != src_sw_fmt) {
        if (va_filt_graph_) {
            avfilter_graph_free(&va_filt_graph_);
            va_filt_src_ = nullptr;
            va_filt_sink_ = nullptr;
        }
        if (va_import_frames_ctx_) av_buffer_unref(&va_import_frames_ctx_);
        if (drm_frames_ctx_) av_buffer_unref(&drm_frames_ctx_);

        drm_frames_ctx_ = av_hwframe_ctx_alloc(drm_device_ctx_);
        if (!drm_frames_ctx_) return fail_and_disable("av_hwframe_ctx_alloc(DRM)", AVERROR(ENOMEM));
        auto* dfc = reinterpret_cast<AVHWFramesContext*>(drm_frames_ctx_->data);
        dfc->format = AV_PIX_FMT_DRM_PRIME;
        dfc->sw_format = src_sw_fmt;
        dfc->width = static_cast<int>(width_);
        dfc->height = static_cast<int>(height_);
        int r = av_hwframe_ctx_init(drm_frames_ctx_);
        if (r < 0) return fail_and_disable("av_hwframe_ctx_init(DRM)", r);

        r = av_hwframe_ctx_create_derived(&va_import_frames_ctx_, AV_PIX_FMT_VAAPI,
                                          hw_device_ctx_, drm_frames_ctx_, 0);
        if (r < 0 || !va_import_frames_ctx_) {
            return fail_and_disable("av_hwframe_ctx_create_derived(VAAPI)", r);
        }

        va_filt_graph_ = avfilter_graph_alloc();
        if (!va_filt_graph_) return fail_and_disable("avfilter_graph_alloc", AVERROR(ENOMEM));

        const AVFilter* buf_src = avfilter_get_by_name("buffer");
        const AVFilter* sva_filt = avfilter_get_by_name("scale_vaapi");
        const AVFilter* buf_sink = avfilter_get_by_name("buffersink");
        if (!buf_src || !sva_filt || !buf_sink) {
            return fail_and_disable("avfilter_get_by_name", AVERROR_FILTER_NOT_FOUND);
        }

        va_filt_src_ = avfilter_graph_alloc_filter(va_filt_graph_, buf_src, "in");
        if (!va_filt_src_) return fail_and_disable("alloc_filter(buffer)", AVERROR(ENOMEM));

        AVBufferSrcParameters* spar = av_buffersrc_parameters_alloc();
        if (!spar) return fail_and_disable("av_buffersrc_parameters_alloc", AVERROR(ENOMEM));
        spar->format = AV_PIX_FMT_VAAPI;
        spar->width = static_cast<int>(width_);
        spar->height = static_cast<int>(height_);
        spar->time_base = AVRational{1, static_cast<int>(std::max<uint32_t>(1, fps_))};
        spar->sample_aspect_ratio = AVRational{1, 1};
        spar->hw_frames_ctx = va_import_frames_ctx_;
        r = av_buffersrc_parameters_set(va_filt_src_, spar);
        av_free(spar);
        if (r < 0) return fail_and_disable("av_buffersrc_parameters_set", r);
        r = avfilter_init_str(va_filt_src_, nullptr);
        if (r < 0) return fail_and_disable("init(buffer)", r);

        AVFilterContext* sva_ctx = avfilter_graph_alloc_filter(va_filt_graph_, sva_filt, "scale_vaapi");
        if (!sva_ctx) return fail_and_disable("alloc_filter(scale_vaapi)", AVERROR(ENOMEM));
        sva_ctx->hw_device_ctx = av_buffer_ref(hw_device_ctx_);
        const char* sva_args = (sw_pix_fmt_ == AV_PIX_FMT_P010LE)
                                   ? "format=p010le:mode=fast:out_color_matrix=bt2020nc:out_range=tv"
                                   : "format=nv12:mode=fast:out_color_matrix=bt709:out_range=tv";
        r = avfilter_init_str(sva_ctx, sva_args);
        if (r < 0) return fail_and_disable("init(scale_vaapi)", r);

        va_filt_sink_ = avfilter_graph_alloc_filter(va_filt_graph_, buf_sink, "out");
        if (!va_filt_sink_) return fail_and_disable("alloc_filter(buffersink)", AVERROR(ENOMEM));
        r = avfilter_init_str(va_filt_sink_, nullptr);
        if (r < 0) return fail_and_disable("init(buffersink)", r);

        if ((r = avfilter_link(va_filt_src_, 0, sva_ctx, 0)) < 0 ||
            (r = avfilter_link(sva_ctx, 0, va_filt_sink_, 0)) < 0 ||
            (r = avfilter_graph_config(va_filt_graph_, nullptr)) < 0) {
            return fail_and_disable("avfilter_graph_config", r);
        }
        va_import_sw_fmt_ = src_sw_fmt;
    }

    AVFrame* drm_f = wrap_dmabuf_as_drm_frame(frame, drm_frames_ctx_, pts_);
    if (!drm_f) return false;
    AVFrame* va_src_f = av_frame_alloc();
    if (!va_src_f) {
        av_frame_free(&drm_f);
        return false;
    }

    va_src_f->format = AV_PIX_FMT_VAAPI;
    va_src_f->width = static_cast<int>(width_);
    va_src_f->height = static_cast<int>(height_);
    va_src_f->pts = pts_;
    va_src_f->hw_frames_ctx = av_buffer_ref(va_import_frames_ctx_);

    int rc = av_hwframe_map(va_src_f, drm_f, AV_HWFRAME_MAP_READ);
    av_frame_free(&drm_f);
    if (rc < 0) {
        av_frame_free(&va_src_f);
        return fail_and_disable("av_hwframe_map(DRM->VAAPI)", rc);
    }

    rc = av_buffersrc_add_frame_flags(va_filt_src_, va_src_f, 0);
    av_frame_free(&va_src_f);
    if (rc < 0) {
        return fail_and_disable("av_buffersrc_add_frame(VAAPI)", rc);
    }

    av_frame_unref(hw_frame_);
    rc = av_buffersink_get_frame(va_filt_sink_, hw_frame_);
    if (rc < 0) {
        av_frame_unref(hw_frame_);
        return fail_and_disable("av_buffersink_get_frame(VAAPI)", rc);
    }

    out_hw_frame = hw_frame_;
    return true;
#else
    (void)frame;
    (void)out_hw_frame;
    return false;
#endif
}

void FFmpegVideoEncoder::cache_extradata() {
    cached_param_sets_.clear();
    if (ctx_ && ctx_->extradata && ctx_->extradata_size > 0) {
        if (ctx_->extradata_size >= 4 &&
            ctx_->extradata[0] == 0 && ctx_->extradata[1] == 0 &&
            (ctx_->extradata[2] == 1 || (ctx_->extradata[2] == 0 && ctx_->extradata[3] == 1))) {
            cached_param_sets_.assign(ctx_->extradata, ctx_->extradata + ctx_->extradata_size);
        }
    }
}

namespace {
struct AccessUnit {
    bool independent = false;
    bool has_parameters = false;
};

// An intra-refresh recovery point may carry AV_PKT_FLAG_KEY while its first
// picture still references the previous GOP. Inspect only candidate keys.
// The last three bytes of either Annex B start code are 00 00 01.
AccessUnit inspect_key_packet(VideoCodec codec, const AVPacket& packet) {
    if (codec == VideoCodec::AV1) return {true, true}; // OBUs carry their own sequence headers.
    AccessUnit unit;
    for (int i = 2; i + 1 < packet.size; ++i) {
        const auto* p = packet.data + i;
        if (p[0] != 1 || p[-1] || p[-2]) continue;
        if (codec == VideoCodec::H264) {
            const int type = p[1] & 31;
            if (type == 7 || type == 8) unit.has_parameters = true;
            if (type >= 1 && type <= 5) {
                unit.independent = type == 5;
                break;
            }
        } else {
            const int type = (p[1] >> 1) & 63;
            if (type >= 32 && type <= 34) unit.has_parameters = true;
            if (type < 32) {
                unit.independent = type >= 16 && type <= 21; // BLA, IDR or CRA
                break;
            }
        }
    }
    return unit;
}
} // namespace

void FFmpegVideoEncoder::force_keyframe() {
    force_idr_ = true;
}

bool FFmpegVideoEncoder::encode(const CapturedFrame& frame, EncodedPacket& out_pkt) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!ctx_ || !sws_ || !sw_frame_ || !pkt_) return false;

    out_pkt.data.clear();
    const int64_t cur_pts = pts_++;
    auto apply_meta = [&](AVFrame* f, bool is_idr) {
        f->pts = cur_pts;
        if (is_idr) {
            f->pict_type = AV_PICTURE_TYPE_I;
#ifdef AV_FRAME_FLAG_KEY
            f->flags |= AV_FRAME_FLAG_KEY;
#else
            f->key_frame = 1;
#endif
        } else {
            f->pict_type = AV_PICTURE_TYPE_NONE;
#ifdef AV_FRAME_FLAG_KEY
            f->flags &= ~AV_FRAME_FLAG_KEY;
#else
            f->key_frame = 0;
#endif
        }
    };

    AVFrame* submit_frame = nullptr;
    auto prepare_cpu_frame = [&]() -> bool {
        if (!frame.bgra_data || frame.width < width_ || frame.height < height_ ||
            frame.stride < width_ * 4u) return false;
        if (av_frame_make_writable(sw_frame_) < 0) return false;

        const uint8_t* src_slices[4] = {frame.bgra_data, nullptr, nullptr, nullptr};
        int src_strides[4] = {static_cast<int>(frame.stride), 0, 0, 0};
        const int rows = sws_scale(sws_, src_slices, src_strides, 0, static_cast<int>(height_),
                                   sw_frame_->data, sw_frame_->linesize);
        if (rows != static_cast<int>(height_)) return false;

        submit_frame = sw_frame_;
        if (use_hw_transfer_) {
            av_frame_unref(hw_frame_);
            if (av_hwframe_get_buffer(hw_frames_ctx_, hw_frame_, 0) < 0) return false;
            if (av_hwframe_transfer_data(hw_frame_, sw_frame_, 0) < 0) return false;
            submit_frame = hw_frame_;
        }
        return true;
    };

    if ((use_vulkan_ && try_upload_dmabuf_to_vulkan(frame, submit_frame)) ||
        (use_vaapi_ && try_upload_dmabuf_to_vaapi(frame, submit_frame))) {
        zero_copy_active_ = true;
    } else {
        zero_copy_active_ = false;
        if (!prepare_cpu_frame()) return false;
    }

    // An unusable capture must not consume a pending recovery request.
    const bool is_idr = force_idr_.exchange(false);
    apply_meta(submit_frame, is_idr);
    int send_rc = avcodec_send_frame(ctx_, submit_frame);
    if (send_rc < 0 && zero_copy_active_) {
        char errbuf[128]{};
        av_strerror(send_rc, errbuf, sizeof(errbuf));
        std::cerr << "[FFmpegEncoder] " << (use_vaapi_ ? "VAAPI" : "Vulkan")
                  << " zero-copy frame rejected by encoder (" << errbuf
                  << "), falling back to CPU/HW transfer\n";
        if (use_vulkan_) vk_dmabuf_disabled_ = true;
        else if (use_vaapi_) va_dmabuf_disabled_ = true;
        zero_copy_active_ = false;
        if (prepare_cpu_frame()) {
            apply_meta(submit_frame, is_idr);
            send_rc = avcodec_send_frame(ctx_, submit_frame);
        }
    }
    if (send_rc < 0) {
        if (is_idr) force_idr_ = true;
        return false;
    }

    av_packet_unref(pkt_);
    int rc = avcodec_receive_packet(ctx_, pkt_);
    if (rc < 0 || (pkt_->flags & AV_PKT_FLAG_CORRUPT)) {
        if (rc != AVERROR(EAGAIN)) force_idr_ = true;
        return false;
    }

    const auto unit = (pkt_->flags & AV_PKT_FLAG_KEY) ? inspect_key_packet(codec_, *pkt_) : AccessUnit{};
    out_pkt.is_keyframe = unit.independent;
    out_pkt.codec = codec_;
    out_pkt.capture_ts_us = frame.capture_ts_us;
    out_pkt.chroma = chroma_;
    out_pkt.color_depth = color_depth_;
    out_pkt.intra_refresh = intra_refresh_;

    if (unit.independent && !unit.has_parameters && !cached_param_sets_.empty()) {
        out_pkt.data.reserve(cached_param_sets_.size() + static_cast<size_t>(pkt_->size));
        out_pkt.data.insert(out_pkt.data.end(), cached_param_sets_.begin(), cached_param_sets_.end());
        out_pkt.data.insert(out_pkt.data.end(), pkt_->data, pkt_->data + pkt_->size);
    } else {
        out_pkt.data.assign(pkt_->data, pkt_->data + pkt_->size);
    }

    av_packet_unref(pkt_);
    return !out_pkt.data.empty();
}

std::vector<EncoderProbeEntry> probe_linux_encoders(uint32_t width,
                                                    uint32_t height,
                                                    uint32_t fps) {
    AvLogLevelGuard quiet_guard(AV_LOG_QUIET);
    (void)quiet_guard;

    struct Candidate {
        const char* name;
        const char* env_key;
        VideoCodec codec;
        bool is_hw;
    };
    const Candidate cands[] = {
        {"h264_vulkan", "vulkan", VideoCodec::H264, true},
        {"hevc_vulkan", "vulkan", VideoCodec::HEVC, true},
        {"av1_vulkan", "vulkan", VideoCodec::AV1, true},
        {"h264_nvenc", "nvenc", VideoCodec::H264, true},
        {"hevc_nvenc", "nvenc", VideoCodec::HEVC, true},
        {"av1_nvenc", "nvenc", VideoCodec::AV1, true},
        {"h264_vaapi", "vaapi", VideoCodec::H264, true},
        {"hevc_vaapi", "vaapi", VideoCodec::HEVC, true},
        {"av1_vaapi", "vaapi", VideoCodec::AV1, true},
        {"libx264", "x264", VideoCodec::H264, false},
        {"libopenh264", "openh264", VideoCodec::H264, false},
    };

    struct EnvRestore {
        const char* key;
        bool had = false;
        std::string val;
        explicit EnvRestore(const char* k) : key(k) {
            if (const char* v = std::getenv(k)) {
                had = true;
                val = v;
            }
        }
        ~EnvRestore() {
            if (had) setenv(key, val.c_str(), 1);
            else unsetenv(key);
        }
    };
    EnvRestore restore_enc("RAGUDESK_ENCODER");
    EnvRestore restore_strict("RAGUDESK_ENCODER_STRICT");

    std::vector<EncoderProbeEntry> out;
    out.reserve(sizeof(cands) / sizeof(cands[0]));

    std::vector<uint8_t> dummy_bgra(static_cast<size_t>(width) * height * 4, 0x20);
    CapturedFrame cf{};
    cf.width = width;
    cf.height = height;
    cf.stride = width * 4;
    cf.bgra_data = dummy_bgra.data();

    VulkanGpuProbe vk = probe_vulkan_gpu();

    for (const auto& c : cands) {
        EncoderProbeEntry e;
        e.name = c.name;
        e.codec = c.codec;
        e.is_hardware = c.is_hw;
        e.compiled_in_ffmpeg = (avcodec_find_encoder_by_name(c.name) != nullptr);
        if (!e.compiled_in_ffmpeg) {
            e.detail = "not compiled in FFmpeg";
            out.push_back(std::move(e));
            continue;
        }

        setenv("RAGUDESK_ENCODER", c.env_key, 1);
        setenv("RAGUDESK_ENCODER_STRICT", "1", 1);

        FFmpegVideoEncoder enc;
        if (enc.init(width, height, fps, 15000, c.codec, true) && enc.name() == c.name) {
            EncodedPacket epkt;
            if (enc.encode(cf, epkt) && !epkt.data.empty()) {
                e.init_ok = true;
                e.detail = "ok";
            } else {
                e.init_ok = false;
                e.detail = "init succeeded but test frame failed";
            }
        } else {
            e.init_ok = false;
            if (std::string(c.env_key) == "vulkan") {
                if (!vk.vulkan_available || vk.hw_device_index < 0) {
                    e.detail = vk.detail.empty() ? "no hardware Vulkan GPU" : vk.detail;
                } else {
                    e.detail = "Vulkan Video extension unsupported for codec on " + vk.device_name;
                }
            } else if (std::string(c.env_key) == "nvenc") {
                e.detail = "no NVIDIA GPU/driver/CUDA";
            } else if (std::string(c.env_key) == "vaapi") {
                e.detail = "VAAPI init failed across /dev/dri/renderD*";
            } else {
                e.detail = "avcodec_open2 failed";
            }
        }
        out.push_back(std::move(e));
    }

    return out;
}

} // namespace novadesk
