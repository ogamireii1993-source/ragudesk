#include "audio_codec.hpp"

#include <algorithm>

namespace novadesk {

namespace {

constexpr int kIndexTable[16] = {
    -1, -1, -1, -1, 2, 4, 6, 8,
    -1, -1, -1, -1, 2, 4, 6, 8
};

constexpr int kStepTable[89] = {
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17,
    19, 21, 23, 25, 28, 31, 34, 37, 41, 45,
    50, 55, 60, 66, 73, 80, 88, 97, 107, 118,
    130, 143, 157, 173, 190, 209, 230, 253, 279, 307,
    337, 371, 408, 449, 494, 544, 598, 658, 724, 796,
    876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066,
    2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358,
    5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899,
    15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767
};

inline uint8_t encode_nibble(int16_t sample, int32_t& predictor, int32_t& index) {
    int step = kStepTable[index];
    int32_t diff = static_cast<int32_t>(sample) - predictor;
    uint8_t nibble = 0;
    if (diff < 0) {
        nibble = 8;
        diff = -diff;
    }

    int delta = step >> 3;
    if (diff >= step) {
        nibble |= 4;
        diff -= step;
        delta += step;
    }
    step >>= 1;
    if (diff >= step) {
        nibble |= 2;
        diff -= step;
        delta += step;
    }
    step >>= 1;
    if (diff >= step) {
        nibble |= 1;
        delta += step;
    }

    if (nibble & 8) predictor -= delta;
    else predictor += delta;
    predictor = std::clamp<int32_t>(predictor, -32768, 32767);

    index = std::clamp<int32_t>(index + kIndexTable[nibble], 0, 88);
    return nibble;
}

inline int16_t decode_nibble(uint8_t nibble, int32_t& predictor, int32_t& index) {
    int step = kStepTable[index];
    int delta = step >> 3;
    if (nibble & 4) delta += step;
    if (nibble & 2) delta += (step >> 1);
    if (nibble & 1) delta += (step >> 2);

    if (nibble & 8) predictor -= delta;
    else predictor += delta;
    predictor = std::clamp<int32_t>(predictor, -32768, 32767);

    index = std::clamp<int32_t>(index + kIndexTable[nibble], 0, 88);
    return static_cast<int16_t>(predictor);
}

} // namespace

void ImaAdpcmEncoder::reset() {
    pred_[0] = pred_[1] = 0;
    idx_[0] = idx_[1] = 0;
}

std::vector<uint8_t> ImaAdpcmEncoder::encode(const int16_t* pcm_interleaved, size_t frames) {
    std::vector<uint8_t> out(8 + frames);
    // Header contains starting predictor/index for L and R so each UDP packet is self-contained
    // even if a previous packet was dropped!
    if (frames > 0) {
        pred_[0] = pcm_interleaved[0];
        pred_[1] = pcm_interleaved[1];
    }
    out[0] = static_cast<uint8_t>(pred_[0] & 0xFF);
    out[1] = static_cast<uint8_t>((pred_[0] >> 8) & 0xFF);
    out[2] = static_cast<uint8_t>(idx_[0]);
    out[3] = 0;
    out[4] = static_cast<uint8_t>(pred_[1] & 0xFF);
    out[5] = static_cast<uint8_t>((pred_[1] >> 8) & 0xFF);
    out[6] = static_cast<uint8_t>(idx_[1]);
    out[7] = 0;

    for (size_t i = 0; i < frames; ++i) {
        uint8_t n_l = encode_nibble(pcm_interleaved[i * 2 + 0], pred_[0], idx_[0]);
        uint8_t n_r = encode_nibble(pcm_interleaved[i * 2 + 1], pred_[1], idx_[1]);
        out[8 + i] = static_cast<uint8_t>((n_l & 0x0F) | ((n_r & 0x0F) << 4));
    }
    return out;
}

void ImaAdpcmDecoder::reset() {}

std::vector<int16_t> ImaAdpcmDecoder::decode(const uint8_t* data, size_t len, size_t expected_frames) {
    if (len < 8) return {};
    int32_t pred_l = static_cast<int16_t>(static_cast<uint16_t>(data[0]) |
                                          (static_cast<uint16_t>(data[1]) << 8));
    int32_t idx_l = std::clamp<int32_t>(data[2], 0, 88);
    int32_t pred_r = static_cast<int16_t>(static_cast<uint16_t>(data[4]) |
                                          (static_cast<uint16_t>(data[5]) << 8));
    int32_t idx_r = std::clamp<int32_t>(data[6], 0, 88);

    size_t avail = len - 8;
    size_t frames = (expected_frames > 0) ? std::min(expected_frames, avail) : avail;
    std::vector<int16_t> pcm(frames * 2);
    for (size_t i = 0; i < frames; ++i) {
        uint8_t b = data[8 + i];
        pcm[i * 2 + 0] = decode_nibble(b & 0x0F, pred_l, idx_l);
        pcm[i * 2 + 1] = decode_nibble((b >> 4) & 0x0F, pred_r, idx_r);
    }
    return pcm;
}

} // namespace novadesk
