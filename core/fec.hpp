#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace novadesk {

// Pure C++20 GF(2^8) Systematic Cauchy Reed-Solomon Erasure FEC (zero dependencies).
// Primitive polynomial: x^8 + x^4 + x^3 + x^2 + 1 (0x11D).
// Supports up to kMaxDataShards=64 data packets + kMaxParityShards=16 parity packets per FEC block.
inline constexpr size_t kFecMaxDataShards = 64;
inline constexpr size_t kFecMaxParityShards = 16;

class RsFecEncoder {
public:
    static bool encode_parity(const std::vector<const uint8_t*>& shards,
                               size_t shard_len,
                               uint8_t parity_count,
                               std::vector<std::vector<uint8_t>>& out_parity);
};

class RsFecDecoder {
public:
    // all_shards size must be (k + m), each buffer either shard_len bytes (if present[i] != 0)
    // or resized/filled with recovered bytes (up to <= m missing data shards recovered in-place).
    static bool recover(size_t k,
                        size_t m,
                        size_t shard_len,
                        std::vector<std::vector<uint8_t>>& all_shards,
                        std::vector<uint8_t>& present);
};

} // namespace novadesk
