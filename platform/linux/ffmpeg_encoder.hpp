#pragma once

#include "../interfaces.hpp"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libavutil/opt.h>
#include <libswscale/swscale.h>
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
    bool encode(const CapturedFrame& frame, EncodedPacket& out_pkt) override;
    void force_keyframe() override;
    std::string name() const override { return encoder_name_; }
    VideoCodec codec() const override { return codec_; }

private:
    bool init_nvenc(uint32_t width, uint32_t height, uint32_t fps,
                    uint32_t bitrate_kbps, VideoCodec codec);
    bool init_vaapi(uint32_t width, uint32_t height, uint32_t fps,
                    uint32_t bitrate_kbps, VideoCodec codec);
    bool init_libx264(uint32_t width, uint32_t height, uint32_t fps,
                      uint32_t bitrate_kbps);
    bool init_sw_openh264(uint32_t width, uint32_t height, uint32_t fps,
                          uint32_t bitrate_kbps);
    bool init_sw_buffers_and_sws(uint32_t width, uint32_t height, AVPixelFormat pix_fmt);
    void cleanup();
    void cache_extradata();
    bool has_param_nal(const uint8_t* data, size_t len) const;

    std::mutex mu_;
    AVBufferRef* hw_device_ctx_ = nullptr;
    AVBufferRef* hw_frames_ctx_ = nullptr;
    AVCodecContext* ctx_ = nullptr;
    SwsContext* sws_ = nullptr;
    AVFrame* sw_frame_ = nullptr;
    AVFrame* hw_frame_ = nullptr;
    AVPacket* pkt_ = nullptr;

    uint32_t width_ = 0;
    uint32_t height_ = 0;
    bool use_vaapi_ = false;
    AVPixelFormat sw_pix_fmt_ = AV_PIX_FMT_YUV420P;
    VideoCodec codec_ = VideoCodec::H264;
    std::string encoder_name_ = "none";
    int64_t pts_ = 0;
    std::atomic<bool> force_idr_{false};
    std::vector<uint8_t> cached_param_sets_;
};

} // namespace novadesk
