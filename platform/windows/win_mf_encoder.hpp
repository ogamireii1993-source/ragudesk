#pragma once

#include "../interfaces.hpp"

#include <memory>
#include <string>

namespace novadesk {

class WinMfEncoder : public IVideoEncoder {
public:
    WinMfEncoder();
    ~WinMfEncoder() override;

    WinMfEncoder(const WinMfEncoder&) = delete;
    WinMfEncoder& operator=(const WinMfEncoder&) = delete;

    bool init(uint32_t width, uint32_t height, uint32_t fps,
              uint32_t bitrate_kbps, VideoCodec codec, bool prefer_hw = true) override;
    bool encode(const CapturedFrame& frame, EncodedPacket& out_pkt) override;
    void force_keyframe() override;
    std::string name() const override;
    VideoCodec codec() const override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace novadesk
