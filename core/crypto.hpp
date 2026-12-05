#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace novadesk {

using Bytes32 = std::array<uint8_t, 32>;
using Bytes12 = std::array<uint8_t, 12>;

// Cryptographically secure random bytes from /dev/urandom
bool csprng_bytes(uint8_t* out, size_t len);

// SHA-256 (streaming + one-shot)
class Sha256Hasher {
public:
    Sha256Hasher();
    void update(const uint8_t* data, size_t len);
    Bytes32 finish();

private:
    uint32_t state_[8];
    uint64_t bitlen_ = 0;
    uint8_t buf_[64]{};
    size_t buf_len_ = 0;
};

Bytes32 sha256(const uint8_t* data, size_t len);
inline Bytes32 sha256(const std::vector<uint8_t>& v) {
    return sha256(v.data(), v.size());
}
inline Bytes32 sha256(const std::string& s) {
    return sha256(reinterpret_cast<const uint8_t*>(s.data()), s.size());
}

// HMAC-SHA256
Bytes32 hmac_sha256(const uint8_t* key, size_t key_len, const uint8_t* msg, size_t msg_len);
inline Bytes32 hmac_sha256(const Bytes32& key, const uint8_t* msg, size_t msg_len) {
    return hmac_sha256(key.data(), key.size(), msg, msg_len);
}

// HKDF-SHA256 (RFC 5869)
std::vector<uint8_t> hkdf_sha256(const uint8_t* salt, size_t salt_len,
                                 const uint8_t* ikm, size_t ikm_len,
                                 const uint8_t* info, size_t info_len,
                                 size_t out_len);

// X25519 (RFC 7748)
void x25519_public_from_private(Bytes32& pub_out, const Bytes32& priv);
bool x25519_keypair(Bytes32& pub_out, Bytes32& priv_out);
bool x25519_shared_secret(Bytes32& shared_out, const Bytes32& my_priv, const Bytes32& their_pub);

// ChaCha20-Poly1305 AEAD (RFC 8439)
// Output layout: ciphertext (pt_len bytes) + 16-byte Poly1305 tag
std::vector<uint8_t> chacha20_poly1305_encrypt(const Bytes32& key,
                                               const Bytes12& nonce,
                                               const uint8_t* aad, size_t aad_len,
                                               const uint8_t* pt, size_t pt_len);

bool chacha20_poly1305_decrypt(const Bytes32& key,
                               const Bytes12& nonce,
                               const uint8_t* aad, size_t aad_len,
                               const uint8_t* ct_and_tag, size_t ct_and_tag_len,
                               std::vector<uint8_t>& pt_out);

// Constant-time memory compare
bool constant_time_eq(const uint8_t* a, const uint8_t* b, size_t len);

// Session cipher managing directional TCP and UDP keys + anti-replay
class SessionCipher {
public:
    void init(const Bytes32& shared_secret,
              const Bytes32& client_nonce,
              const Bytes32& host_nonce,
              bool is_host);

    bool enabled() const { return initialized_; }

    // TCP encryption uses implicit monotonic counter nonce (0, 1, 2...)
    std::vector<uint8_t> encrypt_tcp(const uint8_t* aad, size_t aad_len,
                                     const uint8_t* pt, size_t pt_len);
    bool decrypt_tcp(const uint8_t* aad, size_t aad_len,
                     const uint8_t* ct, size_t ct_len,
                     std::vector<uint8_t>& pt_out);

    // UDP encryption uses explicit 64-bit packet_seq in header as nonce + replay window
    std::vector<uint8_t> encrypt_udp(uint64_t seq,
                                     const uint8_t* aad, size_t aad_len,
                                     const uint8_t* pt, size_t pt_len);
    bool decrypt_udp(uint64_t seq,
                     const uint8_t* aad, size_t aad_len,
                     const uint8_t* ct, size_t ct_len,
                     std::vector<uint8_t>& pt_out);

    const Bytes32& auth_key() const { return auth_key_; }

private:
    static Bytes12 make_nonce(uint32_t domain, uint64_t seq);
    bool check_and_update_replay(uint64_t seq);

    bool initialized_ = false;
    Bytes32 tcp_tx_key_{};
    Bytes32 tcp_rx_key_{};
    Bytes32 udp_tx_key_{};
    Bytes32 udp_rx_key_{};
    Bytes32 auth_key_{};

    uint64_t tcp_tx_seq_ = 0;
    uint64_t tcp_rx_seq_ = 0;

    static constexpr size_t kReplayWindowPackets = 1024;
    static constexpr size_t kReplayWords = kReplayWindowPackets / 64;
    uint64_t udp_max_seq_ = 0;
    std::array<uint64_t, kReplayWords> udp_replay_bits_{};
    bool udp_seen_any_ = false;
};

} // namespace novadesk
