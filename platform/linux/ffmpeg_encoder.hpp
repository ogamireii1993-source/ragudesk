#pragma once

#include "../interfaces.hpp"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libavutil/opt.h>
#include <libswscale/swscale.h>
#if defined(RAGUDESK_HAVE_AVFILTER) && RAGUDESK_HAVE_AVFILTER
#include <libavfilter/avfilter.h>
#else
struct AVFilterGraph;
struct AVFilterContext;
#endif
}

#include <atomic>
#include <mutex>
#include <string>
#include <vector>

namespace novadesk {

struct EncoderProbeEntry {
    std::string name;
    VideoCodec codec = VideoCodec::H264;
    bool is_hardware = false;
    bool compiled_in_ffmpeg = false;
    bool init_ok = false;
    std::string detail;
};

std::vector<std::string> enumerate_vaapi_render_nodes();
std::vector<EncoderProbeEntry> probe_linux_encoders(uint32_t width = 1280,
                                                    uint32_t height = 720,
                                                    uint32_t fps = 60);

class FFmpegVideoEncoder : public IVideoEncoder {
public:
    FFmpegVideoEncoder() = default;
    ~FFmpegVideoEncoder() override;

    bool init(uint32_t width, uint32_t height, uint32_t fps,
              uint32_t bitrate_kbps, VideoCodec codec, bool prefer_hw = true) override;
    bool init(const VideoEncodeConfig& cfg) override;
    bool encode(const CapturedFrame& frame, EncodedPacket& out_pkt) override;
    void force_keyframe() override;
    bool set_bitrate(uint32_t bitrate_kbps) override;
    bool is_zero_copy() const override { return zero_copy_active_; }
    std::string name() const override { return encoder_name_; }
    VideoCodec codec() const override { return codec_; }

private:
    bool init_vulkan(const VideoEncodeConfig& cfg, bool require_exact_444 = false);
    bool init_nvenc(const VideoEncodeConfig& cfg, bool require_exact_444 = false);
    bool init_vaapi(const VideoEncodeConfig& cfg);
    bool init_libx264(const VideoEncodeConfig& cfg);
    bool init_sw_openh264(const VideoEncodeConfig& cfg);
    bool init_sw_buffers_and_sws(uint32_t width, uint32_t height, AVPixelFormat pix_fmt);
    bool reopen_hw_codec_for_bitrate_locked(uint32_t kbps);
    bool try_upload_dmabuf_to_vulkan(const CapturedFrame& frame, AVFrame*& out_hw_frame);
    bool try_upload_dmabuf_to_vaapi(const CapturedFrame& frame, AVFrame*& out_hw_frame);
    void cleanup();
    void cache_extradata();
    bool has_param_nal(const uint8_t* data, size_t len) const;

    std::mutex mu_;
    AVBufferRef* drm_device_ctx_ = nullptr;
    AVBufferRef* hw_device_ctx_ = nullptr;
    AVBufferRef* hw_frames_ctx_ = nullptr;
    AVCodecContext* ctx_ = nullptr;
    SwsContext* sws_ = nullptr;
    AVFrame* sw_frame_ = nullptr;
    AVFrame* hw_frame_ = nullptr;
    AVPacket* pkt_ = nullptr;
    AVBufferRef* drm_frames_ctx_ = nullptr;
    AVBufferRef* vk_import_frames_ctx_ = nullptr;
    AVFilterGraph* vk_filt_graph_ = nullptr;
    AVFilterContext* vk_filt_src_ = nullptr;
    AVFilterContext* vk_filt_sink_ = nullptr;
    AVPixelFormat vk_import_sw_fmt_ = AV_PIX_FMT_NONE;
    int64_t vk_filt_qpts_ = 0;
    bool vk_filt_primed_ = false;
    bool vk_dmabuf_disabled_ = false;
    AVBufferRef* va_import_frames_ctx_ = nullptr;
    AVFilterGraph* va_filt_graph_ = nullptr;
    AVFilterContext* va_filt_src_ = nullptr;
    AVFilterContext* va_filt_sink_ = nullptr;
    AVPixelFormat va_import_sw_fmt_ = AV_PIX_FMT_NONE;
    bool va_dmabuf_disabled_ = false;
    uint64_t last_hw_reopen_us_ = 0;
    VideoEncodeConfig active_cfg_{};
    std::string active_tune_ = "ull";
    bool active_vk_ir_ = false;

    uint32_t width_ = 0;
    uint32_t height_ = 0;
    uint32_t fps_ = 60;
    bool use_hw_transfer_ = false;
    bool use_vulkan_ = false;
    bool use_vaapi_ = false;
    bool zero_copy_active_ = false;
    AVPixelFormat sw_pix_fmt_ = AV_PIX_FMT_YUV420P;
    VideoCodec codec_ = VideoCodec::H264;
    ChromaFormat chroma_ = ChromaFormat::YUV420;
    ColorDepth color_depth_ = ColorDepth::BIT8_SDR;
    bool intra_refresh_ = false;
    std::string encoder_name_ = "none";
    int64_t pts_ = 0;
    std::atomic<bool> force_idr_{false};
    std::vector<uint8_t> cached_param_sets_;
};

} // namespace novadesk
