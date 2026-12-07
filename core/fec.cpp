#include "fec.hpp"

#include <algorithm>
#include <cstring>

namespace novadesk {

namespace {

struct Gf256Tables {
    uint8_t exp[512]{};
    uint8_t log[256]{};

    constexpr Gf256Tables() {
        uint16_t x = 1;
        for (int i = 0; i < 255; ++i) {
            exp[i] = static_cast<uint8_t>(x);
            log[x] = static_cast<uint8_t>(i);
            x <<= 1;
            if (x & 0x100) x ^= 0x11D;
        }
        for (int i = 255; i < 512; ++i) {
            exp[i] = exp[i - 255];
        }
        log[0] = 0;
    }

    uint8_t mul(uint8_t a, uint8_t b) const {
        if (a == 0 || b == 0) return 0;
        return exp[static_cast<int>(log[a]) + static_cast<int>(log[b])];
    }

    uint8_t inv(uint8_t a) const {
        if (a == 0) return 0;
        return exp[255 - static_cast<int>(log[a])];
    }
};

constexpr Gf256Tables kGf;

// Systematic Cauchy generator: parity row p in [0..m-1], data col c in [0..k-1]
// Uses disjoint element sets X = {0..m-1}, Y = {kFecMaxParityShards .. kFecMaxParityShards+k-1}.
// Any k x k submatrix of [I_k ; Cauchy] is guaranteed invertible over GF(2^8).
inline uint8_t cauchy_coeff(size_t parity_row, size_t data_col) {
    uint8_t x = static_cast<uint8_t>(parity_row);
    uint8_t y = static_cast<uint8_t>(kFecMaxParityShards + data_col);
    return kGf.inv(x ^ y);
}

bool invert_gf_matrix(std::vector<uint8_t>& mat, size_t n) {
    std::vector<uint8_t> inv(n * n, 0);
    for (size_t i = 0; i < n; ++i) inv[i * n + i] = 1;

    for (size_t col = 0; col < n; ++col) {
        size_t pivot = col;
        while (pivot < n && mat[pivot * n + col] == 0) ++pivot;
        if (pivot == n) return false;

        if (pivot != col) {
            for (size_t j = 0; j < n; ++j) {
                std::swap(mat[col * n + j], mat[pivot * n + j]);
                std::swap(inv[col * n + j], inv[pivot * n + j]);
            }
        }

        uint8_t pv = mat[col * n + col];
        uint8_t pv_inv = kGf.inv(pv);
        if (pv != 1) {
            for (size_t j = 0; j < n; ++j) {
                mat[col * n + j] = kGf.mul(mat[col * n + j], pv_inv);
                inv[col * n + j] = kGf.mul(inv[col * n + j], pv_inv);
            }
        }

        for (size_t row = 0; row < n; ++row) {
            if (row == col) continue;
            uint8_t factor = mat[row * n + col];
            if (factor == 0) continue;
            for (size_t j = 0; j < n; ++j) {
                mat[row * n + j] ^= kGf.mul(factor, mat[col * n + j]);
                inv[row * n + j] ^= kGf.mul(factor, inv[col * n + j]);
            }
        }
    }

    mat.swap(inv);
    return true;
}

void gf_mul_add_row(uint8_t* dst, const uint8_t* src, size_t len, uint8_t coeff) {
    if (coeff == 0) return;
    if (coeff == 1) {
        for (size_t i = 0; i < len; ++i) dst[i] ^= src[i];
        return;
    }
    const uint8_t clog = kGf.log[coeff];
    for (size_t i = 0; i < len; ++i) {
        uint8_t b = src[i];
        if (b != 0) {
            dst[i] ^= kGf.exp[static_cast<int>(clog) + static_cast<int>(kGf.log[b])];
        }
    }
}

} // namespace

bool RsFecEncoder::encode_parity(const std::vector<const uint8_t*>& shards,
                                 size_t shard_len,
                                 uint8_t parity_count,
                                 std::vector<std::vector<uint8_t>>& out_parity) {
    out_parity.clear();
    const size_t k = shards.size();
    const size_t m = parity_count;
    if (k == 0 || k > kFecMaxDataShards || m == 0 || m > kFecMaxParityShards || shard_len == 0) {
        return false;
    }
    for (const uint8_t* s : shards) {
        if (!s) return false;
    }

    out_parity.assign(m, std::vector<uint8_t>(shard_len, 0));
    for (size_t p = 0; p < m; ++p) {
        uint8_t* dst = out_parity[p].data();
        for (size_t c = 0; c < k; ++c) {
            gf_mul_add_row(dst, shards[c], shard_len, cauchy_coeff(p, c));
        }
    }
    return true;
}

bool RsFecDecoder::recover(size_t k,
                           size_t m,
                           size_t shard_len,
                           std::vector<std::vector<uint8_t>>& all_shards,
                           std::vector<uint8_t>& present) {
    if (k == 0 || k > kFecMaxDataShards || m == 0 || m > kFecMaxParityShards || shard_len == 0) {
        return false;
    }
    if (all_shards.size() < k + m || present.size() < k + m) return false;

    std::vector<size_t> missing_data;
    for (size_t i = 0; i < k; ++i) {
        if (!present[i]) missing_data.push_back(i);
    }
    if (missing_data.empty()) return true;
    if (missing_data.size() > m) return false;

    std::vector<size_t> recv_rows;
    recv_rows.reserve(k);
    for (size_t i = 0; i < k + m && recv_rows.size() < k; ++i) {
        if (present[i]) {
            if (all_shards[i].size() != shard_len) return false;
            recv_rows.push_back(i);
        }
    }
    if (recv_rows.size() < k) return false;

    std::vector<uint8_t> submat(k * k, 0);
    for (size_t r = 0; r < k; ++r) {
        size_t row_id = recv_rows[r];
        if (row_id < k) {
            submat[r * k + row_id] = 1;
        } else {
            size_t prow = row_id - k;
            for (size_t c = 0; c < k; ++c) {
                submat[r * k + c] = cauchy_coeff(prow, c);
            }
        }
    }

    if (!invert_gf_matrix(submat, k)) return false;

    for (size_t col : missing_data) {
        all_shards[col].assign(shard_len, 0);
        uint8_t* dst = all_shards[col].data();
        for (size_t r = 0; r < k; ++r) {
            uint8_t coeff = submat[col * k + r];
            gf_mul_add_row(dst, all_shards[recv_rows[r]].data(), shard_len, coeff);
        }
        present[col] = 1;
    }
    return true;
}

} // namespace novadesk
