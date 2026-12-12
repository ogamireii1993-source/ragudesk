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

// Hardware H.264 / HEVC / AV1 (M3+) decoder using Apple VideoToolbox -> Metal-compatible CVPixelBuffer
class MacVTDecoder {
public:
    MacVTDecoder() = default;
    ~MacVTDecoder();

    bool init(VideoCodec codec);
    bool init(VideoCodec codec, bool hdr10, bool yuv444);
    // Returns a retained CVPixelBufferRef on success (caller must CVPixelBufferRelease), or nullptr
    CVPixelBufferRef decode_to_pixel_buffer(const uint8_t* bitstream_data, size_t len);
    std::string name() const {
        if (codec_ == VideoCodec::AV1) return "VideoToolbox-AV1";
        if (codec_ == VideoCodec::HEVC) return hdr10_ ? "VideoToolbox-HEVC-HDR10" : "VideoToolbox-HEVC";
        return yuv444_ ? "VideoToolbox-H264-444" : "VideoToolbox-H264";
    }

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
    bool hdr10_ = false;
    bool yuv444_ = false;
    VTDecompressionSessionRef session_ = nullptr;
    CMVideoFormatDescriptionRef fmt_desc_ = nullptr;

    std::vector<uint8_t> vps_;
    std::vector<uint8_t> sps_;
    std::vector<uint8_t> pps_;
    std::vector<uint8_t> av1_seq_obu_;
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
    bool init(const VideoEncodeConfig& cfg) override;
    bool encode(const CapturedFrame& frame, EncodedPacket& out_pkt) override;
    void force_keyframe() override;
    bool set_bitrate(uint32_t bitrate_kbps) override;
    std::string name() const override { return encoder_name_; }
    VideoCodec codec() const override { return codec_; }

private:
    void cleanup();
    bool apply_bitrate_locked(uint32_t bitrate_kbps);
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
    bool main10_ = false;
    bool direct_capture_ = true;
    bool constrain_rate_ = false;
    std::string encoder_name_ = "VideoToolbox";
    std::atomic<bool> force_idr_{false};

    EncodedPacket pending_pkt_;
    bool has_pending_pkt_ = false;
};

} // namespace novadesk
