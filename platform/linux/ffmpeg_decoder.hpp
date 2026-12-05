#pragma once

#include "../interfaces.hpp"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libswscale/swscale.h>
}

#include <mutex>
#include <string>

namespace novadesk {

class FFmpegVideoDecoder : public IVideoDecoder {
public:
    FFmpegVideoDecoder() = default;
    ~FFmpegVideoDecoder() override;

    bool init(VideoCodec codec) override;
    bool decode(const uint8_t* data, size_t len, DecodedFrame& out_frame) override;
    std::string name() const override { return decoder_name_; }

private:
    void cleanup();

    std::mutex mu_;
    AVCodecContext* ctx_ = nullptr;
    AVFrame* frame_ = nullptr;
    AVPacket* pkt_ = nullptr;
    SwsContext* sws_ = nullptr;
    int sws_w_ = 0;
    int sws_h_ = 0;
    int sws_fmt_ = -1;
    VideoCodec codec_ = VideoCodec::H264;
    std::string decoder_name_ = "none";
};

} // namespace novadesk
