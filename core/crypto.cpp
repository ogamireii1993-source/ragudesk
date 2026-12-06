#include "crypto.hpp"

#include <algorithm>
#include <cstring>
#include <limits>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace novadesk {

namespace {

inline uint32_t load_le32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

inline void store_le32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFF);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFF);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xFF);
    p[3] = static_cast<uint8_t>((v >> 24) & 0xFF);
}

inline void store_le64(uint8_t* p, uint64_t v) {
    for (int i = 0; i < 8; ++i) p[i] = static_cast<uint8_t>((v >> (8 * i)) & 0xFF);
}

inline uint32_t load_be32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

inline void store_be32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>((v >> 24) & 0xFF);
    p[1] = static_cast<uint8_t>((v >> 16) & 0xFF);
    p[2] = static_cast<uint8_t>((v >> 8) & 0xFF);
    p[3] = static_cast<uint8_t>(v & 0xFF);
}

inline uint32_t rotl32(uint32_t x, int n) {
    return (x << n) | (x >> (32 - n));
}

inline uint32_t rotr32(uint32_t x, int n) {
    return (x >> n) | (x << (32 - n));
}

// ============================================================================
// SHA-256
// ============================================================================
struct Sha256Ctx {
    uint32_t state[8] = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
    };
    uint64_t bitlen = 0;
    uint8_t buf[64]{};
    size_t buf_len = 0;

    void transform(const uint8_t block[64]) {
        static constexpr uint32_t K[64] = {
            0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
            0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
            0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
            0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
            0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
            0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
            0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
            0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
            0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
            0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
            0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
            0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
            0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
            0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
            0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
            0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
        };

        uint32_t w[64];
        for (int i = 0; i < 16; ++i) w[i] = load_be32(block + i * 4);
        for (int i = 16; i < 64; ++i) {
            uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
            uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }

        uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
        uint32_t e = state[4], f = state[5], g = state[6], h = state[7];

        for (int i = 0; i < 64; ++i) {
            uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
            uint32_t ch = (e & f) ^ ((~e) & g);
            uint32_t temp1 = h + S1 + ch + K[i] + w[i];
            uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
            uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            uint32_t temp2 = S0 + maj;

            h = g; g = f; f = e; e = d + temp1;
            d = c; c = b; b = a; a = temp1 + temp2;
        }

        state[0] += a; state[1] += b; state[2] += c; state[3] += d;
        state[4] += e; state[5] += f; state[6] += g; state[7] += h;
    }

    void update(const uint8_t* data, size_t len) {
        if (!data || len == 0) return;
        bitlen += static_cast<uint64_t>(len) * 8;
        size_t i = 0;
        if (buf_len > 0) {
            size_t take = std::min(64 - buf_len, len);
            std::memcpy(buf + buf_len, data, take);
            buf_len += take;
            i += take;
            if (buf_len == 64) {
                transform(buf);
                buf_len = 0;
            }
        }
        while (i + 64 <= len) {
            transform(data + i);
            i += 64;
        }
        if (i < len) {
            buf_len = len - i;
            std::memcpy(buf, data + i, buf_len);
        }
    }

    Bytes32 finish() {
        buf[buf_len++] = 0x80;
        if (buf_len > 56) {
            while (buf_len < 64) buf[buf_len++] = 0;
            transform(buf);
            buf_len = 0;
        }
        while (buf_len < 56) buf[buf_len++] = 0;
        for (int i = 0; i < 8; ++i) {
            buf[56 + i] = static_cast<uint8_t>((bitlen >> (56 - i * 8)) & 0xFF);
        }
        transform(buf);
        Bytes32 out{};
        for (int i = 0; i < 8; ++i) store_be32(out.data() + i * 4, state[i]);
        return out;
    }
};

// ============================================================================
// X25519 (RFC 7748, TweetNaCl-style 16-limb 25.5-bit arithmetic in int64_t)
// ============================================================================
using gf = int64_t[16];

inline void car25519(gf o) {
    for (int i = 0; i < 16; ++i) {
        o[i] += (1LL << 16);
        int64_t c = o[i] >> 16;
        o[(i + 1) * (i < 15)] += c - 1 + 37 * (c - 1) * (i == 15);
        o[i] -= c * (1LL << 16);
    }
}

inline void sel25519(gf p, gf q, int b) {
    int64_t c = ~(static_cast<int64_t>(b) - 1);
    for (int i = 0; i < 16; ++i) {
        int64_t t = c & (p[i] ^ q[i]);
        p[i] ^= t;
        q[i] ^= t;
    }
}

inline void pack25519(uint8_t* o, const gf n) {
    gf m, t;
    for (int i = 0; i < 16; ++i) t[i] = n[i];
    car25519(t);
    car25519(t);
    car25519(t);
    for (int j = 0; j < 2; ++j) {
        m[0] = t[0] - 0xffed;
        for (int i = 1; i < 15; ++i) {
            m[i] = t[i] - 0xffff - ((m[i - 1] >> 16) & 1);
            m[i - 1] &= 0xffff;
        }
        m[15] = t[15] - 0x7fff - ((m[14] >> 16) & 1);
        int b = static_cast<int>((m[15] >> 16) & 1);
        m[14] &= 0xffff;
        sel25519(t, m, 1 - b);
    }
    for (int i = 0; i < 16; ++i) {
        o[2 * i] = static_cast<uint8_t>(t[i] & 0xff);
        o[2 * i + 1] = static_cast<uint8_t>((t[i] >> 8) & 0xff);
    }
}

inline void unpack25519(gf o, const uint8_t* n) {
    for (int i = 0; i < 16; ++i) {
        o[i] = static_cast<int64_t>(n[2 * i]) + (static_cast<int64_t>(n[2 * i + 1]) << 8);
    }
    o[15] &= 0x7fff;
}

inline void A(gf o, const gf a, const gf b) {
    for (int i = 0; i < 16; ++i) o[i] = a[i] + b[i];
}

inline void Z(gf o, const gf a, const gf b) {
    for (int i = 0; i < 16; ++i) o[i] = a[i] - b[i];
}

inline void M(gf o, const gf a, const gf b) {
    int64_t t[31]{};
    for (int i = 0; i < 16; ++i) {
        for (int j = 0; j < 16; ++j) {
            t[i + j] += a[i] * b[j];
        }
    }
    for (int i = 0; i < 15; ++i) t[i] += 38 * t[i + 16];
    for (int i = 0; i < 16; ++i) o[i] = t[i];
    car25519(o);
    car25519(o);
}

inline void S(gf o, const gf a) { M(o, a, a); }

inline void inv25519(gf o, const gf i) {
    gf c;
    for (int a = 0; a < 16; ++a) c[a] = i[a];
    for (int a = 253; a >= 0; --a) {
        S(c, c);
        if (a != 2 && a != 4) M(c, c, i);
    }
    for (int a = 0; a < 16; ++a) o[a] = c[a];
}

void scalarmult_x25519(uint8_t* q, const uint8_t* n, const uint8_t* p) {
    uint8_t z[32];
    std::memcpy(z, n, 32);
    z[31] = static_cast<uint8_t>((z[31] & 127) | 64);
    z[0] &= 248;

    gf x, a{}, b{}, c{}, d{}, e, f;
    unpack25519(x, p);
    for (int i = 0; i < 16; ++i) b[i] = x[i];
    a[0] = 1;
    d[0] = 1;

    static const gf k121665 = {0xdb41, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};

    for (int i = 254; i >= 0; --i) {
        int r = (z[i >> 3] >> (i & 7)) & 1;
        sel25519(a, b, r);
        sel25519(c, d, r);
        A(e, a, c);
        Z(a, a, c);
        A(c, b, d);
        Z(b, b, d);
        S(d, e);
        S(f, a);
        M(a, c, a);
        M(c, b, e);
        A(e, a, c);
        Z(a, a, c);
        S(b, a);
        Z(c, d, f);
        M(a, c, k121665);
        A(a, a, d);
        M(c, c, a);
        M(a, d, f);
        M(d, b, x);
        S(b, e);
        sel25519(a, b, r);
        sel25519(c, d, r);
    }
    inv25519(c, c);
    M(a, a, c);
    pack25519(q, a);
}

// ============================================================================
// ChaCha20 & Poly1305 (RFC 8439)
// ============================================================================
inline void quarter_round(uint32_t s[16], int a, int b, int c, int d) {
    s[a] += s[b]; s[d] = rotl32(s[d] ^ s[a], 16);
    s[c] += s[d]; s[b] = rotl32(s[b] ^ s[c], 12);
    s[a] += s[b]; s[d] = rotl32(s[d] ^ s[a], 8);
    s[c] += s[d]; s[b] = rotl32(s[b] ^ s[c], 7);
}

void chacha20_block(const uint32_t key[8], uint32_t counter, const uint32_t nonce[3], uint8_t out[64]) {
    uint32_t s[16] = {
        0x61707865u, 0x3320646eu, 0x79622d32u, 0x6b206574u,
        key[0], key[1], key[2], key[3],
        key[4], key[5], key[6], key[7],
        counter, nonce[0], nonce[1], nonce[2]
    };
    uint32_t w[16];
    std::memcpy(w, s, sizeof(w));
    for (int i = 0; i < 10; ++i) {
        quarter_round(w, 0, 4, 8, 12);
        quarter_round(w, 1, 5, 9, 13);
        quarter_round(w, 2, 6, 10, 14);
        quarter_round(w, 3, 7, 11, 15);
        quarter_round(w, 0, 5, 10, 15);
        quarter_round(w, 1, 6, 11, 12);
        quarter_round(w, 2, 7, 8, 13);
        quarter_round(w, 3, 4, 9, 14);
    }
    for (int i = 0; i < 16; ++i) {
        store_le32(out + i * 4, w[i] + s[i]);
    }
}

void chacha20_xor(const Bytes32& key, uint32_t counter, const Bytes12& nonce,
                  const uint8_t* in, uint8_t* out, size_t len) {
    uint32_t k[8], n[3];
    for (int i = 0; i < 8; ++i) k[i] = load_le32(key.data() + i * 4);
    for (int i = 0; i < 3; ++i) n[i] = load_le32(nonce.data() + i * 4);

    uint8_t block[64];
    size_t off = 0;
    while (off < len) {
        chacha20_block(k, counter++, n, block);
        size_t nbytes = std::min<size_t>(64, len - off);
        for (size_t i = 0; i < nbytes; ++i) {
            out[off + i] = in[off + i] ^ block[i];
        }
        off += nbytes;
    }
}

struct Poly1305 {
    uint32_t r[5]{};
    uint32_t h[5]{};
    uint32_t pad[4]{};
    uint8_t buf[16]{};
    size_t buf_len = 0;

    void init(const uint8_t key32[32]) {
        r[0] = (load_le32(key32 + 0)) & 0x3ffffff;
        r[1] = (load_le32(key32 + 3) >> 2) & 0x3ffff03;
        r[2] = (load_le32(key32 + 6) >> 4) & 0x3ffc0ff;
        r[3] = (load_le32(key32 + 9) >> 6) & 0x3f03fff;
        r[4] = (load_le32(key32 + 12) >> 8) & 0x00fffff;
        for (int i = 0; i < 4; ++i) pad[i] = load_le32(key32 + 16 + i * 4);
    }

    void block(const uint8_t m[16], bool final_block) {
        uint32_t hibit = final_block ? 0u : (1u << 24);
        uint32_t r0 = r[0], r1 = r[1], r2 = r[2], r3 = r[3], r4 = r[4];
        uint32_t s1 = r1 * 5, s2 = r2 * 5, s3 = r3 * 5, s4 = r4 * 5;

        uint32_t h0 = h[0] + (load_le32(m + 0) & 0x3ffffff);
        uint32_t h1 = h[1] + ((load_le32(m + 3) >> 2) & 0x3ffffff);
        uint32_t h2 = h[2] + ((load_le32(m + 6) >> 4) & 0x3ffffff);
        uint32_t h3 = h[3] + ((load_le32(m + 9) >> 6) & 0x3ffffff);
        uint32_t h4 = h[4] + ((load_le32(m + 12) >> 8) | hibit);

        uint64_t d0 = static_cast<uint64_t>(h0) * r0 + static_cast<uint64_t>(h1) * s4 +
                      static_cast<uint64_t>(h2) * s3 + static_cast<uint64_t>(h3) * s2 +
                      static_cast<uint64_t>(h4) * s1;
        uint64_t d1 = static_cast<uint64_t>(h0) * r1 + static_cast<uint64_t>(h1) * r0 +
                      static_cast<uint64_t>(h2) * s4 + static_cast<uint64_t>(h3) * s3 +
                      static_cast<uint64_t>(h4) * s2;
        uint64_t d2 = static_cast<uint64_t>(h0) * r2 + static_cast<uint64_t>(h1) * r1 +
                      static_cast<uint64_t>(h2) * r0 + static_cast<uint64_t>(h3) * s4 +
                      static_cast<uint64_t>(h4) * s3;
        uint64_t d3 = static_cast<uint64_t>(h0) * r3 + static_cast<uint64_t>(h1) * r2 +
                      static_cast<uint64_t>(h2) * r1 + static_cast<uint64_t>(h3) * r0 +
                      static_cast<uint64_t>(h4) * s4;
        uint64_t d4 = static_cast<uint64_t>(h0) * r4 + static_cast<uint64_t>(h1) * r3 +
                      static_cast<uint64_t>(h2) * r2 + static_cast<uint64_t>(h3) * r1 +
                      static_cast<uint64_t>(h4) * r0;

        uint32_t c;
        c = static_cast<uint32_t>(d0 >> 26); h0 = static_cast<uint32_t>(d0) & 0x3ffffff; d1 += c;
        c = static_cast<uint32_t>(d1 >> 26); h1 = static_cast<uint32_t>(d1) & 0x3ffffff; d2 += c;
        c = static_cast<uint32_t>(d2 >> 26); h2 = static_cast<uint32_t>(d2) & 0x3ffffff; d3 += c;
        c = static_cast<uint32_t>(d3 >> 26); h3 = static_cast<uint32_t>(d3) & 0x3ffffff; d4 += c;
        c = static_cast<uint32_t>(d4 >> 26); h4 = static_cast<uint32_t>(d4) & 0x3ffffff; h0 += c * 5;
        c = h0 >> 26; h0 &= 0x3ffffff; h1 += c;

        h[0] = h0; h[1] = h1; h[2] = h2; h[3] = h3; h[4] = h4;
    }

    void update(const uint8_t* data, size_t len) {
        if (!data || len == 0) return;
        size_t i = 0;
        if (buf_len > 0) {
            size_t take = std::min(16 - buf_len, len);
            std::memcpy(buf + buf_len, data, take);
            buf_len += take;
            i += take;
            if (buf_len == 16) {
                block(buf, false);
                buf_len = 0;
            }
        }
        while (i + 16 <= len) {
            block(data + i, false);
            i += 16;
        }
        if (i < len) {
            buf_len = len - i;
            std::memcpy(buf, data + i, buf_len);
        }
    }

    void pad16(size_t n) {
        size_t rem = n % 16;
        if (rem != 0) {
            uint8_t zeros[16]{};
            update(zeros, 16 - rem);
        }
    }

    void finish(uint8_t tag[16]) {
        if (buf_len > 0) {
            buf[buf_len++] = 1;
            while (buf_len < 16) buf[buf_len++] = 0;
            block(buf, true);
        }

        uint32_t h0 = h[0], h1 = h[1], h2 = h[2], h3 = h[3], h4 = h[4];
        uint32_t c;
        c = h1 >> 26; h1 &= 0x3ffffff; h2 += c;
        c = h2 >> 26; h2 &= 0x3ffffff; h3 += c;
        c = h3 >> 26; h3 &= 0x3ffffff; h4 += c;
        c = h4 >> 26; h4 &= 0x3ffffff; h0 += c * 5;
        c = h0 >> 26; h0 &= 0x3ffffff; h1 += c;

        uint32_t g0 = h0 + 5; c = g0 >> 26; g0 &= 0x3ffffff;
        uint32_t g1 = h1 + c; c = g1 >> 26; g1 &= 0x3ffffff;
        uint32_t g2 = h2 + c; c = g2 >> 26; g2 &= 0x3ffffff;
        uint32_t g3 = h3 + c; c = g3 >> 26; g3 &= 0x3ffffff;
        uint32_t g4 = h4 + c - (1u << 26);

        uint32_t mask = (g4 >> 31) - 1;
        g0 &= mask; g1 &= mask; g2 &= mask; g3 &= mask; g4 &= mask;
        mask = ~mask;
        h0 = (h0 & mask) | g0;
        h1 = (h1 & mask) | g1;
        h2 = (h2 & mask) | g2;
        h3 = (h3 & mask) | g3;
        h4 = (h4 & mask) | g4;

        h0 = (h0) | (h1 << 26);
        h1 = (h1 >> 6) | (h2 << 20);
        h2 = (h2 >> 12) | (h3 << 14);
        h3 = (h3 >> 18) | (h4 << 8);

        uint64_t f;
        f = static_cast<uint64_t>(h0) + pad[0]; h0 = static_cast<uint32_t>(f);
        f = static_cast<uint64_t>(h1) + pad[1] + (f >> 32); h1 = static_cast<uint32_t>(f);
        f = static_cast<uint64_t>(h2) + pad[2] + (f >> 32); h2 = static_cast<uint32_t>(f);
        f = static_cast<uint64_t>(h3) + pad[3] + (f >> 32); h3 = static_cast<uint32_t>(f);

        store_le32(tag + 0, h0);
        store_le32(tag + 4, h1);
        store_le32(tag + 8, h2);
        store_le32(tag + 12, h3);
    }
};

void compute_poly1305_tag(const Bytes32& key, const Bytes12& nonce,
                          const uint8_t* aad, size_t aad_len,
                          const uint8_t* ct, size_t ct_len,
                          uint8_t tag_out[16]) {
    uint32_t k[8], n[3];
    for (int i = 0; i < 8; ++i) k[i] = load_le32(key.data() + i * 4);
    for (int i = 0; i < 3; ++i) n[i] = load_le32(nonce.data() + i * 4);

    uint8_t otk_block[64];
    chacha20_block(k, 0, n, otk_block);

    Poly1305 p;
    p.init(otk_block);
    p.update(aad, aad_len);
    p.pad16(aad_len);
    p.update(ct, ct_len);
    p.pad16(ct_len);

    uint8_t lens[16];
    store_le64(lens, static_cast<uint64_t>(aad_len));
    store_le64(lens + 8, static_cast<uint64_t>(ct_len));
    p.update(lens, 16);
    p.finish(tag_out);
}

} // namespace

bool csprng_bytes(uint8_t* out, size_t len) {
    if (!out || len == 0) return true;
#ifdef _WIN32
    size_t got = 0;
    while (got < len) {
        size_t rem = len - got;
        ULONG chunk = rem > static_cast<size_t>(std::numeric_limits<ULONG>::max())
                          ? std::numeric_limits<ULONG>::max()
                          : static_cast<ULONG>(rem);
        if (BCryptGenRandom(nullptr, out + got, chunk, BCRYPT_USE_SYSTEM_PREFERRED_RNG) != 0) {
            return false;
        }
        got += chunk;
    }
    return true;
#else
    int fd = ::open("/dev/urandom", O_RDONLY);
    if (fd < 0) return false;
    size_t got = 0;
    while (got < len) {
        ssize_t n = ::read(fd, out + got, len - got);
        if (n <= 0) {
            ::close(fd);
            return false;
        }
        got += static_cast<size_t>(n);
    }
    ::close(fd);
    return true;
#endif
}

Sha256Hasher::Sha256Hasher()
    : state_{
          0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
          0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
      } {}

void Sha256Hasher::update(const uint8_t* data, size_t len) {
    Sha256Ctx ctx;
    std::memcpy(ctx.state, state_, sizeof(state_));
    ctx.bitlen = bitlen_;
    ctx.buf_len = buf_len_;
    if (buf_len_ > 0) std::memcpy(ctx.buf, buf_, buf_len_);
    ctx.update(data, len);
    std::memcpy(state_, ctx.state, sizeof(state_));
    bitlen_ = ctx.bitlen;
    buf_len_ = ctx.buf_len;
    if (buf_len_ > 0) std::memcpy(buf_, ctx.buf, buf_len_);
}

Bytes32 Sha256Hasher::finish() {
    Sha256Ctx ctx;
    std::memcpy(ctx.state, state_, sizeof(state_));
    ctx.bitlen = bitlen_;
    ctx.buf_len = buf_len_;
    if (buf_len_ > 0) std::memcpy(ctx.buf, buf_, buf_len_);
    return ctx.finish();
}

Bytes32 sha256(const uint8_t* data, size_t len) {
    Sha256Ctx ctx;
    ctx.update(data, len);
    return ctx.finish();
}

Bytes32 hmac_sha256(const uint8_t* key, size_t key_len, const uint8_t* msg, size_t msg_len) {
    uint8_t k_pad[64]{};
    if (key_len > 64) {
        Bytes32 kh = sha256(key, key_len);
        std::memcpy(k_pad, kh.data(), 32);
    } else if (key_len > 0) {
        std::memcpy(k_pad, key, key_len);
    }

    uint8_t ipad[64], opad[64];
    for (int i = 0; i < 64; ++i) {
        ipad[i] = k_pad[i] ^ 0x36;
        opad[i] = k_pad[i] ^ 0x5c;
    }

    Sha256Ctx inner;
    inner.update(ipad, 64);
    inner.update(msg, msg_len);
    Bytes32 ih = inner.finish();

    Sha256Ctx outer;
    outer.update(opad, 64);
    outer.update(ih.data(), ih.size());
    return outer.finish();
}

std::vector<uint8_t> hkdf_sha256(const uint8_t* salt, size_t salt_len,
                                 const uint8_t* ikm, size_t ikm_len,
                                 const uint8_t* info, size_t info_len,
                                 size_t out_len) {
    static const uint8_t zero_salt[32]{};
    const uint8_t* s = (salt && salt_len > 0) ? salt : zero_salt;
    size_t slen = (salt && salt_len > 0) ? salt_len : sizeof(zero_salt);

    Bytes32 prk = hmac_sha256(s, slen, ikm, ikm_len);
    std::vector<uint8_t> okm;
    okm.reserve(out_len);

    Bytes32 t{};
    size_t t_len = 0;
    uint8_t counter = 1;
    while (okm.size() < out_len) {
        std::vector<uint8_t> msg;
        msg.reserve(t_len + info_len + 1);
        if (t_len > 0) msg.insert(msg.end(), t.begin(), t.end());
        if (info && info_len > 0) msg.insert(msg.end(), info, info + info_len);
        msg.push_back(counter++);
        t = hmac_sha256(prk, msg.data(), msg.size());
        t_len = t.size();
        size_t take = std::min(out_len - okm.size(), t.size());
        okm.insert(okm.end(), t.begin(), t.begin() + take);
    }
    return okm;
}

void x25519_public_from_private(Bytes32& pub_out, const Bytes32& priv) {
    Bytes32 basepoint{};
    basepoint[0] = 9;
    scalarmult_x25519(pub_out.data(), priv.data(), basepoint.data());
}

bool x25519_keypair(Bytes32& pub_out, Bytes32& priv_out) {
    if (!csprng_bytes(priv_out.data(), priv_out.size())) return false;
    priv_out[0] &= 248;
    priv_out[31] &= 127;
    priv_out[31] |= 64;
    x25519_public_from_private(pub_out, priv_out);
    return true;
}

bool x25519_shared_secret(Bytes32& shared_out, const Bytes32& my_priv, const Bytes32& their_pub) {
    scalarmult_x25519(shared_out.data(), my_priv.data(), their_pub.data());
    uint8_t acc = 0;
    for (uint8_t b : shared_out) acc |= b;
    return acc != 0; // Reject all-zero low-order points
}

bool constant_time_eq(const uint8_t* a, const uint8_t* b, size_t len) {
    uint8_t diff = 0;
    for (size_t i = 0; i < len; ++i) diff |= (a[i] ^ b[i]);
    return diff == 0;
}

std::vector<uint8_t> chacha20_poly1305_encrypt(const Bytes32& key,
                                               const Bytes12& nonce,
                                               const uint8_t* aad, size_t aad_len,
                                               const uint8_t* pt, size_t pt_len) {
    std::vector<uint8_t> out(pt_len + 16);
    if (pt_len > 0) {
        chacha20_xor(key, 1, nonce, pt, out.data(), pt_len);
    }
    compute_poly1305_tag(key, nonce, aad, aad_len, out.data(), pt_len, out.data() + pt_len);
    return out;
}

bool chacha20_poly1305_decrypt(const Bytes32& key,
                               const Bytes12& nonce,
                               const uint8_t* aad, size_t aad_len,
                               const uint8_t* ct_and_tag, size_t ct_and_tag_len,
                               std::vector<uint8_t>& pt_out) {
    if (ct_and_tag_len < 16) return false;
    size_t ct_len = ct_and_tag_len - 16;
    uint8_t expected_tag[16];
    compute_poly1305_tag(key, nonce, aad, aad_len, ct_and_tag, ct_len, expected_tag);
    if (!constant_time_eq(expected_tag, ct_and_tag + ct_len, 16)) {
        return false;
    }
    pt_out.resize(ct_len);
    if (ct_len > 0) {
        chacha20_xor(key, 1, nonce, ct_and_tag, pt_out.data(), ct_len);
    }
    return true;
}

// ============================================================================
// SessionCipher
// ============================================================================
void SessionCipher::init(const Bytes32& shared_secret,
                         const Bytes32& client_nonce,
                         const Bytes32& host_nonce,
                         bool is_host) {
    uint8_t salt[64];
    std::memcpy(salt, client_nonce.data(), 32);
    std::memcpy(salt + 32, host_nonce.data(), 32);

    static const char kInfo[] = "novadesk-v1-session-keys";
    auto okm = hkdf_sha256(salt, sizeof(salt),
                           shared_secret.data(), shared_secret.size(),
                           reinterpret_cast<const uint8_t*>(kInfo), sizeof(kInfo) - 1,
                           32 * 5);

    Bytes32 c2h_tcp{}, h2c_tcp{}, c2h_udp{}, h2c_udp{};
    std::memcpy(c2h_tcp.data(), okm.data() + 0, 32);
    std::memcpy(h2c_tcp.data(), okm.data() + 32, 32);
    std::memcpy(c2h_udp.data(), okm.data() + 64, 32);
    std::memcpy(h2c_udp.data(), okm.data() + 96, 32);
    std::memcpy(auth_key_.data(), okm.data() + 128, 32);

    if (is_host) {
        tcp_tx_key_ = h2c_tcp;
        tcp_rx_key_ = c2h_tcp;
        udp_tx_key_ = h2c_udp;
        udp_rx_key_ = c2h_udp;
    } else {
        tcp_tx_key_ = c2h_tcp;
        tcp_rx_key_ = h2c_tcp;
        udp_tx_key_ = c2h_udp;
        udp_rx_key_ = h2c_udp;
    }

    tcp_tx_seq_ = 0;
    tcp_rx_seq_ = 0;
    udp_max_seq_ = 0;
    udp_replay_bits_.fill(0);
    udp_seen_any_ = false;
    initialized_ = true;
}

Bytes12 SessionCipher::make_nonce(uint32_t domain, uint64_t seq) {
    Bytes12 n{};
    store_le32(n.data(), domain);
    store_le64(n.data() + 4, seq);
    return n;
}

std::vector<uint8_t> SessionCipher::encrypt_tcp(const uint8_t* aad, size_t aad_len,
                                                const uint8_t* pt, size_t pt_len) {
    Bytes12 nonce = make_nonce(0x54435031u, tcp_tx_seq_++);
    return chacha20_poly1305_encrypt(tcp_tx_key_, nonce, aad, aad_len, pt, pt_len);
}

bool SessionCipher::decrypt_tcp(const uint8_t* aad, size_t aad_len,
                                const uint8_t* ct, size_t ct_len,
                                std::vector<uint8_t>& pt_out) {
    Bytes12 nonce = make_nonce(0x54435031u, tcp_rx_seq_);
    if (!chacha20_poly1305_decrypt(tcp_rx_key_, nonce, aad, aad_len, ct, ct_len, pt_out)) {
        return false;
    }
    ++tcp_rx_seq_;
    return true;
}

bool SessionCipher::check_and_update_replay(uint64_t seq) {
    if (!udp_seen_any_) {
        udp_seen_any_ = true;
        udp_max_seq_ = seq;
        udp_replay_bits_.fill(0);
        udp_replay_bits_[seq % kReplayWindowPackets / 64] |= (1ULL << (seq % 64));
        return true;
    }
    if (seq > udp_max_seq_) {
        uint64_t shift = seq - udp_max_seq_;
        if (shift >= kReplayWindowPackets) {
            udp_replay_bits_.fill(0);
        } else {
            for (uint64_t s = udp_max_seq_ + 1; s <= seq; ++s) {
                size_t slot = (s % kReplayWindowPackets) / 64;
                uint64_t bit = 1ULL << (s % 64);
                udp_replay_bits_[slot] &= ~bit;
            }
        }
        udp_max_seq_ = seq;
        udp_replay_bits_[(seq % kReplayWindowPackets) / 64] |= (1ULL << (seq % 64));
        return true;
    }
    uint64_t diff = udp_max_seq_ - seq;
    if (diff >= kReplayWindowPackets) return false; // Too old
    size_t slot = (seq % kReplayWindowPackets) / 64;
    uint64_t bit = 1ULL << (seq % 64);
    if (udp_replay_bits_[slot] & bit) return false; // Replay
    udp_replay_bits_[slot] |= bit;
    return true;
}

std::vector<uint8_t> SessionCipher::encrypt_udp(uint64_t seq,
                                                const uint8_t* aad, size_t aad_len,
                                                const uint8_t* pt, size_t pt_len) {
    Bytes12 nonce = make_nonce(0x55445031u, seq);
    return chacha20_poly1305_encrypt(udp_tx_key_, nonce, aad, aad_len, pt, pt_len);
}

bool SessionCipher::decrypt_udp(uint64_t seq,
                                const uint8_t* aad, size_t aad_len,
                                const uint8_t* ct, size_t ct_len,
                                std::vector<uint8_t>& pt_out) {
    // Verify AEAD BEFORE mutating replay window
    Bytes12 nonce = make_nonce(0x55445031u, seq);
    if (!chacha20_poly1305_decrypt(udp_rx_key_, nonce, aad, aad_len, ct, ct_len, pt_out)) {
        return false;
    }
    return check_and_update_replay(seq);
}

} // namespace novadesk
