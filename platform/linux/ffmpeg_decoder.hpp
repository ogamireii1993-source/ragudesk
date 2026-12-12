#pragma once

#include "../interfaces.hpp"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libswscale/swscale.h>
}

#include <cstdint>
#include <mutex>
#include <string>

namespace novadesk {

class FFmpegVideoDecoder : public IVideoDecoder {
public:
    FFmpegVideoDecoder() = default;
    ~FFmpegVideoDecoder() override;

    static constexpr bool has_vulkan_zero_copy_build() {
#if __has_include(<vulkan/vulkan.h>)
        return true;
#else
        return false;
#endif
    }

    bool init(VideoCodec codec) override;
    bool init(VideoCodec codec, DecoderBackendPref pref) override;
    enum class DecodeResult { Frame, NeedInput, Error };
    // Only Error invalidates the reference chain. NeedInput is normal buffering.
    DecodeResult decode_packet(const uint8_t* data, size_t len, DecodedFrame& out_frame);
    bool decode(const uint8_t* data, size_t len, DecodedFrame& out_frame) override;
    bool export_vulkan_handles(void** out_inst, void** out_phys_dev, void** out_dev) const;
    std::string name() const override { return decoder_name_; }

private:
    bool init_hw(VideoCodec codec, AVHWDeviceType hw_type, const char* dev_arg,
                 AVPixelFormat target_pix_fmt, const char* tag);
    bool init_sw(VideoCodec codec);
    bool copy_frame(DecodedFrame& out_frame);
    void cleanup();

    std::mutex mu_;
    AVBufferRef* hw_device_ctx_ = nullptr;
    AVCodecContext* ctx_ = nullptr;
    AVFrame* frame_ = nullptr;
    AVFrame* sw_frame_ = nullptr;
    AVPacket* pkt_ = nullptr;
    SwsContext* sws_ = nullptr;
    AVPixelFormat hw_pix_fmt_ = AV_PIX_FMT_NONE;
    VideoCodec codec_ = VideoCodec::H264;
    DecoderBackendPref pref_ = DecoderBackendPref::AUTO;
    std::string decoder_name_ = "none";
};

} // namespace novadesk
