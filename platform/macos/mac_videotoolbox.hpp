#pragma once

#include "../interfaces.hpp"

#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <VideoToolbox/VideoToolbox.h>

#include <atomic>
#include <mutex>
#include <string>
#include <vector>

namespace novadesk {

// Hardware H.264 / HEVC decoder using Apple VideoToolbox -> NV12 CVPixelBuffer (Metal-compatible)
class MacVTDecoder {
public:
    MacVTDecoder() = default;
    ~MacVTDecoder();

    bool init(VideoCodec codec);
    // Returns a retained CVPixelBufferRef on success (caller must CVPixelBufferRelease), or nullptr
    CVPixelBufferRef decode_to_pixel_buffer(const uint8_t* annexb_data, size_t len);
    std::string name() const { return (codec_ == VideoCodec::HEVC) ? "VideoToolbox-HEVC" : "VideoToolbox-H264"; }

private:
    void reset_session();
    bool rebuild_format_and_session();
    static void vt_output_callback(void* decompressionOutputRefCon,
                                   void* sourceFrameRefCon,
                                   OSStatus status,
                                   VTDecodeInfoFlags infoFlags,
                                   CVImageBufferRef imageBuffer,
                                   CMTime presentationTimeStamp,
                                   CMTime presentationDuration);

    std::mutex mu_;
    VideoCodec codec_ = VideoCodec::H264;
    VTDecompressionSessionRef session_ = nullptr;
    CMVideoFormatDescriptionRef fmt_desc_ = nullptr;

    std::vector<uint8_t> vps_;
    std::vector<uint8_t> sps_;
    std::vector<uint8_t> pps_;
    bool params_dirty_ = false;

    CVPixelBufferRef latest_pb_ = nullptr;
};

// Hardware H.264 / HEVC encoder using Apple VideoToolbox -> Annex-B
class MacVTEncoder : public IVideoEncoder {
public:
    MacVTEncoder() = default;
    ~MacVTEncoder() override;

    bool init(uint32_t width, uint32_t height, uint32_t fps,
              uint32_t bitrate_kbps, VideoCodec codec, bool prefer_hw = true) override;
    bool encode(const CapturedFrame& frame, EncodedPacket& out_pkt) override;
    void force_keyframe() override;
    std::string name() const override { return encoder_name_; }
    VideoCodec codec() const override { return codec_; }

private:
    void cleanup();
    static void vt_encode_callback(void* outputCallbackRefCon,
                                   void* sourceFrameRefCon,
                                   OSStatus status,
                                   VTEncodeInfoFlags infoFlags,
                                   CMSampleBufferRef sampleBuffer);

    std::mutex mu_;
    VTCompressionSessionRef session_ = nullptr;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    uint32_t fps_ = 60;
    int64_t frame_pts_ = 0;
    VideoCodec codec_ = VideoCodec::H264;
    std::string encoder_name_ = "VideoToolbox";
    std::atomic<bool> force_idr_{false};

    EncodedPacket pending_pkt_;
    bool has_pending_pkt_ = false;
};

} // namespace novadesk
