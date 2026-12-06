#pragma once

#include <cstdint>
#include <vector>

namespace novadesk {

// Zero-algorithmic-delay Stereo IMA-ADPCM codec for 48kHz audio (10ms = 480 samples/ch).
// Encoded packet size for 480 stereo samples: 8-byte state header + 480 bytes = 488 bytes (~390 kbps).
class ImaAdpcmEncoder {
public:
    void reset();
    std::vector<uint8_t> encode(const int16_t* pcm_interleaved, size_t frames);

private:
    int32_t pred_[2]{0, 0};
    int32_t idx_[2]{0, 0};
};

class ImaAdpcmDecoder {
public:
    void reset();
    std::vector<int16_t> decode(const uint8_t* data, size_t len, size_t expected_frames);
};

// Zero-algorithmic-delay 4-Channel IMA-ADPCM codec for DualSense 48kHz quadraphonic audio
// (ch0=Speaker L, ch1=Speaker R, ch2=Haptic L, ch3=Haptic R).
// Format: 16-byte self-contained header (4 x [pred_lo, pred_hi, idx, 0]) + 2 * frames bytes
// (byte 0 = ch0_lo | ch1_hi, byte 1 = ch2_lo | ch3_hi per frame).
// 480 frames (10ms @ 48kHz) = 16 + 960 = 976 bytes total -> fits in a single UDP datagram.
class ImaAdpcm4chEncoder {
public:
    void reset();
    std::vector<uint8_t> encode(const int16_t* pcm_interleaved_4ch, size_t frames);

private:
    int32_t pred_[4]{0, 0, 0, 0};
    int32_t idx_[4]{0, 0, 0, 0};
};

class ImaAdpcm4chDecoder {
public:
    void reset();
    std::vector<int16_t> decode(const uint8_t* data, size_t len, size_t expected_frames = 0);
};

} // namespace novadesk
