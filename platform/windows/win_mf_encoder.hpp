#pragma once

#include "../interfaces.hpp"

#include <memory>
#include <string>
#include <vector>

namespace novadesk {

struct WinEncoderProbeEntry {
    std::string name;
    VideoCodec codec = VideoCodec::H264;
    bool hardware = false;
    bool ready = false;
};

std::vector<WinEncoderProbeEntry> probe_win_mf_encoders();
bool probe_win_vulkan_runtime(std::string& out_info);

class WinMfEncoder : public IVideoEncoder {
public:
    WinMfEncoder();
    ~WinMfEncoder() override;

    WinMfEncoder(const WinMfEncoder&) = delete;
    WinMfEncoder& operator=(const WinMfEncoder&) = delete;

    bool init(uint32_t width, uint32_t height, uint32_t fps,
              uint32_t bitrate_kbps, VideoCodec codec, bool prefer_hw = true) override;
    bool init(const VideoEncodeConfig& cfg) override;
    bool encode(const CapturedFrame& frame, EncodedPacket& out_pkt) override;
    void force_keyframe() override;
    bool set_bitrate(uint32_t bitrate_kbps) override;
    std::string name() const override;
    VideoCodec codec() const override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace novadesk
