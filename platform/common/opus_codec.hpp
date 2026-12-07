#pragma once

#include "../interfaces.hpp"

#include <cstdint>
#include <mutex>
#include <vector>

struct OpusEncoder;
struct OpusDecoder;

namespace novadesk {

class OpusAudioEncoder : public IAudioPacketEncoder {
public:
    OpusAudioEncoder() = default;
    ~OpusAudioEncoder() override;

    static bool is_compiled();
    AudioCodec codec() const override { return AudioCodec::OPUS; }
    bool init(uint32_t sample_rate, uint8_t channels, uint32_t bitrate_kbps, bool voice_mode = false) override;
    bool set_bitrate(uint32_t bitrate_kbps) override;
    bool encode(const int16_t* pcm_in, size_t frame_count, std::vector<uint8_t>& out_packet) override;
    void close() override;

private:
    std::mutex mu_;
    OpusEncoder* enc_ = nullptr;
    uint32_t sample_rate_ = 48000;
    uint8_t channels_ = 2;
};

class OpusAudioDecoder : public IAudioPacketDecoder {
public:
    OpusAudioDecoder() = default;
    ~OpusAudioDecoder() override;

    static bool is_compiled();
    AudioCodec codec() const override { return AudioCodec::OPUS; }
    bool init(uint32_t sample_rate, uint8_t channels) override;
    bool decode(const uint8_t* data, size_t len, size_t frame_count, std::vector<int16_t>& out_pcm) override;
    bool decode_plc(size_t frame_count, std::vector<int16_t>& out_pcm) override;
    void close() override;

private:
    std::mutex mu_;
    OpusDecoder* dec_ = nullptr;
    uint32_t sample_rate_ = 48000;
    uint8_t channels_ = 2;
};

} // namespace novadesk
