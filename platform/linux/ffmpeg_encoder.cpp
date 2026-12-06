#include "ffmpeg_encoder.hpp"

extern "C" {
#include <libavutil/imgutils.h>
#include <libavutil/log.h>
}

#ifndef AV_PROFILE_H264_MAIN
#define AV_PROFILE_H264_MAIN FF_PROFILE_H264_MAIN
#endif
#ifndef AV_PROFILE_HEVC_MAIN
#define AV_PROFILE_HEVC_MAIN FF_PROFILE_HEVC_MAIN
#endif

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <filesystem>
#include <string>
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

void configure_common_rc(AVCodecContext* ctx, uint32_t width, uint32_t height,
                         uint32_t fps, uint32_t bitrate_kbps) {
    ctx->width = static_cast<int>(width);
    ctx->height = static_cast<int>(height);
    ctx->time_base = AVRational{1, static_cast<int>(fps)};
    ctx->framerate = AVRational{static_cast<int>(fps), 1};
    ctx->sample_aspect_ratio = AVRational{1, 1};
    ctx->gop_size = static_cast<int>(fps * 4);
    ctx->max_b_frames = 0;
    ctx->bit_rate = static_cast<int64_t>(bitrate_kbps) * 1000;
    ctx->colorspace = AVCOL_SPC_BT709;
    ctx->color_range = AVCOL_RANGE_MPEG;
    ctx->color_primaries = AVCOL_PRI_BT709;
    ctx->color_trc = AVCOL_TRC_BT709;
}

} // namespace

std::vector<std::string> enumerate_vaapi_render_nodes() {
    std::vector<std::string> nodes;
    const char* env_dev = std::getenv("RAGUDESK_VAAPI_DEVICE");
    if (env_dev && *env_dev) {
        nodes.emplace_back(env_dev);
    }

    std::vector<std::string> scanned;
    std::error_code ec;
    const std::filesystem::path dri_dir("/dev/dri");
    if (std::filesystem::exists(dri_dir, ec) && std::filesystem::is_directory(dri_dir, ec)) {
        for (const auto& entry : std::filesystem::directory_iterator(dri_dir, ec)) {
            if (ec) break;
            std::string fname = entry.path().filename().string();
            if (fname.rfind("renderD", 0) == 0) {
                scanned.push_back(entry.path().string());
            }
        }
    }
    std::sort(scanned.begin(), scanned.end());
    for (const auto& p : scanned) {
        if (std::find(nodes.begin(), nodes.end(), p) == nodes.end()) {
            nodes.push_back(p);
        }
    }
    if (nodes.empty()) {
        nodes.emplace_back("/dev/dri/renderD128");
    }
    return nodes;
}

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
    use_vaapi_ = false;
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
    const int* coeffs = sws_getCoefficients(SWS_CS_ITU709);
    sws_setColorspaceDetails(sws_, coeffs, 1, coeffs, 0, 0, 1 << 16, 1 << 16);
    sw_pix_fmt_ = pix_fmt;
    return true;
}

bool FFmpegVideoEncoder::init(uint32_t width, uint32_t height, uint32_t fps,
                              uint32_t bitrate_kbps, VideoCodec codec, bool prefer_hw) {
    std::lock_guard<std::mutex> lk(mu_);
    cleanup();

    // Ensure even dimensions >= 64 for YUV420 / NV12 / HW encoders
    width_ = width & ~1u;
    height_ = height & ~1u;
    if (width_ < 64 || height_ < 64 || fps == 0) return false;
    codec_ = codec;
    pts_ = 0;
    force_idr_ = true;

    const char* env_enc = std::getenv("RAGUDESK_ENCODER");
    std::string forced = env_enc ? to_lower_ascii(env_enc) : "";
    const char* env_strict = std::getenv("RAGUDESK_ENCODER_STRICT");
    bool strict = env_strict && (std::string(env_strict) == "1" || to_lower_ascii(env_strict) == "true");

    auto try_sw_fallback = [&]() -> bool {
        cleanup();
        if (init_libx264(width_, height_, fps, bitrate_kbps)) {
            codec_ = VideoCodec::H264;
            return true;
        }
        cleanup();
        if (init_sw_openh264(width_, height_, fps, bitrate_kbps)) {
            codec_ = VideoCodec::H264;
            return true;
        }
        cleanup();
        return false;
    };

    if (!forced.empty() && forced != "auto") {
        if (forced == "nvenc") {
            if (init_nvenc(width_, height_, fps, bitrate_kbps, codec)) return true;
            cleanup();
            if (codec == VideoCodec::HEVC && init_nvenc(width_, height_, fps, bitrate_kbps, VideoCodec::H264)) {
                return true;
            }
            cleanup();
            return strict ? false : try_sw_fallback();
        }
        if (forced == "vaapi") {
            if (init_vaapi(width_, height_, fps, bitrate_kbps, codec)) return true;
            cleanup();
            if (codec == VideoCodec::HEVC && init_vaapi(width_, height_, fps, bitrate_kbps, VideoCodec::H264)) {
                return true;
            }
            cleanup();
            return strict ? false : try_sw_fallback();
        }
        if (forced == "x264" || forced == "libx264") {
            if (init_libx264(width_, height_, fps, bitrate_kbps)) return true;
            cleanup();
            return strict ? false : try_sw_fallback();
        }
        if (forced == "openh264" || forced == "libopenh264") {
            if (init_sw_openh264(width_, height_, fps, bitrate_kbps)) return true;
            cleanup();
            return strict ? false : try_sw_fallback();
        }
    }

    if (prefer_hw) {
        if (codec == VideoCodec::HEVC) {
            if (init_nvenc(width_, height_, fps, bitrate_kbps, VideoCodec::HEVC)) return true;
            cleanup();
            if (init_vaapi(width_, height_, fps, bitrate_kbps, VideoCodec::HEVC)) return true;
            cleanup();
            if (init_nvenc(width_, height_, fps, bitrate_kbps, VideoCodec::H264)) return true;
            cleanup();
            if (init_vaapi(width_, height_, fps, bitrate_kbps, VideoCodec::H264)) return true;
            cleanup();
        } else {
            if (init_nvenc(width_, height_, fps, bitrate_kbps, VideoCodec::H264)) return true;
            cleanup();
            if (init_vaapi(width_, height_, fps, bitrate_kbps, VideoCodec::H264)) return true;
            cleanup();
        }
    }

    return try_sw_fallback();
}

bool FFmpegVideoEncoder::init_nvenc(uint32_t width, uint32_t height, uint32_t fps,
                                    uint32_t bitrate_kbps, VideoCodec codec) {
    const char* cname = (codec == VideoCodec::HEVC) ? "hevc_nvenc" : "h264_nvenc";
    const AVCodec* enc = avcodec_find_encoder_by_name(cname);
    if (!enc) return false;

    // Fast clean pre-check on non-NVIDIA machines to avoid repeated FFmpeg libcuda error logs.
    if (void* cuda = ::dlopen("libcuda.so.1", RTLD_LAZY | RTLD_LOCAL)) {
        ::dlclose(cuda);
    } else {
        return false;
    }

    auto try_open = [&](bool legacy_preset) -> bool {
        if (ctx_) avcodec_free_context(&ctx_);
        ctx_ = avcodec_alloc_context3(enc);
        if (!ctx_) return false;

        configure_common_rc(ctx_, width, height, fps, bitrate_kbps);
        // NVENC in FFmpeg accepts system-memory NV12 directly without external CUDA/DRM boilerplate.
        ctx_->pix_fmt = AV_PIX_FMT_NV12;
        ctx_->rc_max_rate = static_cast<int64_t>(bitrate_kbps) * 1200;
        ctx_->rc_buffer_size = static_cast<int>(bitrate_kbps * 1000 / 4);
        ctx_->profile = (codec == VideoCodec::HEVC) ? AV_PROFILE_HEVC_MAIN : AV_PROFILE_H264_MAIN;

        if (!legacy_preset) {
            av_opt_set(ctx_->priv_data, "preset", "p1", 0);
            av_opt_set(ctx_->priv_data, "tune", "ull", 0);
        } else {
            av_opt_set(ctx_->priv_data, "preset", "fast", 0);
        }
        av_opt_set(ctx_->priv_data, "rc", "cbr", 0);
        av_opt_set_int(ctx_->priv_data, "zerolatency", 1, 0);
        av_opt_set_int(ctx_->priv_data, "delay", 0, 0);
        av_opt_set_int(ctx_->priv_data, "bf", 0, 0);
        av_opt_set_int(ctx_->priv_data, "forced-idr", 1, 0);
        av_opt_set_int(ctx_->priv_data, "aud", 1, 0);
        av_opt_set_int(ctx_->priv_data, "no-scenecut", 1, 0);

        return avcodec_open2(ctx_, enc, nullptr) >= 0;
    };

    if (!try_open(false)) {
        if (!try_open(true)) {
            return false;
        }
    }

    if (!init_sw_buffers_and_sws(width, height, AV_PIX_FMT_NV12)) {
        return false;
    }

    use_vaapi_ = false;
    codec_ = codec;
    encoder_name_ = cname;
    cache_extradata();
    return true;
}

bool FFmpegVideoEncoder::init_vaapi(uint32_t width, uint32_t height, uint32_t fps,
                                    uint32_t bitrate_kbps, VideoCodec codec) {
    const char* cname = (codec == VideoCodec::HEVC) ? "hevc_vaapi" : "h264_vaapi";
    const AVCodec* enc = avcodec_find_encoder_by_name(cname);
    if (!enc) return false;

    auto nodes = enumerate_vaapi_render_nodes();
    for (const auto& node : nodes) {
        cleanup();

        if (av_hwdevice_ctx_create(&hw_device_ctx_, AV_HWDEVICE_TYPE_VAAPI,
                                   node.c_str(), nullptr, 0) < 0) {
            continue;
        }

        ctx_ = avcodec_alloc_context3(enc);
        if (!ctx_) continue;

        configure_common_rc(ctx_, width, height, fps, bitrate_kbps);
        ctx_->pix_fmt = AV_PIX_FMT_VAAPI;
        ctx_->rc_max_rate = static_cast<int64_t>(bitrate_kbps) * 1250;
        ctx_->rc_buffer_size = static_cast<int>(bitrate_kbps * 1000 / 2);
        ctx_->profile = (codec == VideoCodec::HEVC) ? AV_PROFILE_HEVC_MAIN : AV_PROFILE_H264_MAIN;

        av_opt_set(ctx_->priv_data, "rc_mode", "VBR", 0);
        av_opt_set_int(ctx_->priv_data, "async_depth", 1, 0);

        hw_frames_ctx_ = av_hwframe_ctx_alloc(hw_device_ctx_);
        if (!hw_frames_ctx_) continue;
        auto* fctx = reinterpret_cast<AVHWFramesContext*>(hw_frames_ctx_->data);
        fctx->format = AV_PIX_FMT_VAAPI;
        fctx->sw_format = AV_PIX_FMT_NV12;
        fctx->width = static_cast<int>(width);
        fctx->height = static_cast<int>(height);
        fctx->initial_pool_size = 8;
        if (av_hwframe_ctx_init(hw_frames_ctx_) < 0) continue;

        ctx_->hw_frames_ctx = av_buffer_ref(hw_frames_ctx_);
        if (avcodec_open2(ctx_, enc, nullptr) < 0) continue;

        hw_frame_ = av_frame_alloc();
        if (!hw_frame_ || !init_sw_buffers_and_sws(width, height, AV_PIX_FMT_NV12)) {
            continue;
        }

        use_vaapi_ = true;
        codec_ = codec;
        encoder_name_ = cname;
        cache_extradata();
        return true;
    }

    cleanup();
    return false;
}

bool FFmpegVideoEncoder::init_libx264(uint32_t width, uint32_t height, uint32_t fps,
                                     uint32_t bitrate_kbps) {
    const AVCodec* enc = avcodec_find_encoder_by_name("libx264");
    if (!enc) return false;

    ctx_ = avcodec_alloc_context3(enc);
    if (!ctx_) return false;

    configure_common_rc(ctx_, width, height, fps, bitrate_kbps);
    ctx_->pix_fmt = AV_PIX_FMT_YUV420P;
    ctx_->rc_max_rate = static_cast<int64_t>(bitrate_kbps) * 1100;
    ctx_->rc_buffer_size = static_cast<int>(bitrate_kbps * 1000 / 10);
    ctx_->thread_count = 4;
    ctx_->thread_type = FF_THREAD_SLICE;

    av_opt_set(ctx_->priv_data, "preset", "ultrafast", 0);
    av_opt_set(ctx_->priv_data, "tune", "zerolatency", 0);
    av_opt_set(ctx_->priv_data, "repeat-headers", "1", 0);

    if (avcodec_open2(ctx_, enc, nullptr) < 0) return false;
    if (!init_sw_buffers_and_sws(width, height, AV_PIX_FMT_YUV420P)) return false;

    use_vaapi_ = false;
    codec_ = VideoCodec::H264;
    encoder_name_ = "libx264";
    cache_extradata();
    return true;
}

bool FFmpegVideoEncoder::init_sw_openh264(uint32_t width, uint32_t height, uint32_t fps,
                                          uint32_t bitrate_kbps) {
    const AVCodec* enc = avcodec_find_encoder_by_name("libopenh264");
    if (!enc) return false;

    ctx_ = avcodec_alloc_context3(enc);
    if (!ctx_) return false;

    configure_common_rc(ctx_, width, height, fps, bitrate_kbps);
    ctx_->pix_fmt = AV_PIX_FMT_YUV420P;
    ctx_->rc_max_rate = static_cast<int64_t>(bitrate_kbps) * 1100;
    ctx_->rc_buffer_size = static_cast<int>(bitrate_kbps * 1000 / 10);

    av_opt_set_int(ctx_->priv_data, "allow_skip_frames", 0, 0);
    av_opt_set(ctx_->priv_data, "slice_mode", "n_slices", 0);

    if (avcodec_open2(ctx_, enc, nullptr) < 0) return false;
    if (!init_sw_buffers_and_sws(width, height, AV_PIX_FMT_YUV420P)) return false;

    use_vaapi_ = false;
    codec_ = VideoCodec::H264;
    encoder_name_ = "libopenh264";
    cache_extradata();
    return true;
}

void FFmpegVideoEncoder::cache_extradata() {
    if (ctx_ && ctx_->extradata && ctx_->extradata_size > 0) {
        // Annex-B extradata when present (for codecs that strip parameter sets on later frames)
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
    if (!ctx_ || !sws_ || !sw_frame_ || !pkt_ || !frame.bgra_data) return false;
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
#ifdef AV_FRAME_FLAG_KEY
        submit_frame->flags |= AV_FRAME_FLAG_KEY;
#else
        submit_frame->key_frame = 1;
#endif
    } else {
        submit_frame->pict_type = AV_PICTURE_TYPE_NONE;
#ifdef AV_FRAME_FLAG_KEY
        submit_frame->flags &= ~AV_FRAME_FLAG_KEY;
#else
        submit_frame->key_frame = 0;
#endif
    }

    if (avcodec_send_frame(ctx_, submit_frame) < 0) return false;

    av_packet_unref(pkt_);
    int rc = avcodec_receive_packet(ctx_, pkt_);
    if (rc == AVERROR(EAGAIN) || rc == AVERROR_EOF || rc < 0) return false;

    bool is_key = (pkt_->flags & AV_PKT_FLAG_KEY) != 0;
    out_pkt.is_keyframe = is_key;
    out_pkt.codec = codec_;
    out_pkt.capture_ts_us = frame.capture_ts_us;

    if (is_key && !cached_param_sets_.empty() &&
        !has_param_nal(pkt_->data, static_cast<size_t>(pkt_->size))) {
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
        {"h264_nvenc", "nvenc", VideoCodec::H264, true},
        {"hevc_nvenc", "nvenc", VideoCodec::HEVC, true},
        {"h264_vaapi", "vaapi", VideoCodec::H264, true},
        {"hevc_vaapi", "vaapi", VideoCodec::HEVC, true},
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
            if (std::string(c.env_key) == "nvenc") {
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
