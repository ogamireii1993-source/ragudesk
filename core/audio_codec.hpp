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

} // namespace novadesk
