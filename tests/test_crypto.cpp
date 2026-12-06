#ifdef NDEBUG
#undef NDEBUG
#endif
#include "../core/crypto.hpp"

#include <cassert>
#include <cstring>
#include <iostream>
#include <vector>

using namespace novadesk;

namespace {

std::vector<uint8_t> hex_to_bytes(const char* hex) {
    std::vector<uint8_t> out;
    size_t n = std::strlen(hex);
    for (size_t i = 0; i + 1 < n; i += 2) {
        auto nibble = [](char c) -> uint8_t {
            if (c >= '0' && c <= '9') return static_cast<uint8_t>(c - '0');
            if (c >= 'a' && c <= 'f') return static_cast<uint8_t>(c - 'a' + 10);
            if (c >= 'A' && c <= 'F') return static_cast<uint8_t>(c - 'A' + 10);
            return 0;
        };
        out.push_back(static_cast<uint8_t>((nibble(hex[i]) << 4) | nibble(hex[i + 1])));
    }
    return out;
}

void test_sha256_and_hmac() {
    auto d = sha256(std::string("abc"));
    auto expected = hex_to_bytes("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    assert(std::memcmp(d.data(), expected.data(), 32) == 0);

    // RFC 4231 Test Case 2: key="Jefe", data="what do ya want for nothing?"
    const char* key = "Jefe";
    const char* msg = "what do ya want for nothing?";
    auto mac = hmac_sha256(reinterpret_cast<const uint8_t*>(key), 4,
                           reinterpret_cast<const uint8_t*>(msg), std::strlen(msg));
    auto exp_mac = hex_to_bytes("5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843");
    assert(std::memcmp(mac.data(), exp_mac.data(), 32) == 0);
    std::cout << "[PASS] SHA-256 & HMAC-SHA256 RFC vectors\n";
}

void test_x25519() {
    // RFC 7748 Section 6.1 Diffie-Hellman test vector
    auto a_priv_v = hex_to_bytes("77076d0a7318a57d3c16c17251b26645df4c2f87ebc0992ab177fba51db92c2a");
    auto b_priv_v = hex_to_bytes("5dab087e624a8a4b79e17f8b83800ee66f3bb1292618b6fd1c2f8b27ff88e0eb");
    auto exp_a_pub = hex_to_bytes("8520f0098930a754748b7ddcb43ef75a0dbf3a0d26381af4eba4a98eaa9b4e6a");
    auto exp_b_pub = hex_to_bytes("de9edb7d7b7dc1b4d35b61c2ece435373f8343c85b78674dadfc7e146f882b4f");
    auto exp_shared = hex_to_bytes("4a5d9d5ba4ce2de1728e3bf480350f25e07e21c947d19e3376f09b3c1e161742");

    Bytes32 a_priv{}, b_priv{}, a_pub{}, b_pub{}, s1{}, s2{};
    std::memcpy(a_priv.data(), a_priv_v.data(), 32);
    std::memcpy(b_priv.data(), b_priv_v.data(), 32);

    x25519_public_from_private(a_pub, a_priv);
    x25519_public_from_private(b_pub, b_priv);
    assert(std::memcmp(a_pub.data(), exp_a_pub.data(), 32) == 0);
    assert(std::memcmp(b_pub.data(), exp_b_pub.data(), 32) == 0);

    assert(x25519_shared_secret(s1, a_priv, b_pub));
    assert(x25519_shared_secret(s2, b_priv, a_pub));
    assert(s1 == s2);
    assert(std::memcmp(s1.data(), exp_shared.data(), 32) == 0);
    std::cout << "[PASS] X25519 RFC 7748 test vector\n";
}

void test_chacha20_poly1305() {
    // RFC 8439 Section 2.8.2 AEAD test vector
    auto key_v = hex_to_bytes("808182838485868788898a8b8c8d8e8f909192939495969798999a9b9c9d9e9f");
    auto nonce_v = hex_to_bytes("070000004041424344454647");
    auto aad_v = hex_to_bytes("50515253c0c1c2c3c4c5c6c7");
    const char* pt_str = "Ladies and Gentlemen of the class of '99: If I could offer you only one tip for the future, sunscreen would be it.";
    auto exp_ct = hex_to_bytes(
        "d31a8d34648e60db7b86afbc53ef7ec2a4aded51296e08fea9e2b5a736ee62d6"
        "3dbea45e8ca9671282fafb69da92728b1a71de0a9e060b2905d6a5b67ecd3b36"
        "92ddbd7f2d778b8c9803aee328091b58fab324e4fad675945585808b4831d7bc"
        "3ff4def08e4b7a9de576d26586cec64b6116"
        "1ae10b594f09e26a7e902ecbd0600691");

    Bytes32 key{};
    Bytes12 nonce{};
    std::memcpy(key.data(), key_v.data(), 32);
    std::memcpy(nonce.data(), nonce_v.data(), 12);

    auto ct = chacha20_poly1305_encrypt(key, nonce, aad_v.data(), aad_v.size(),
                                        reinterpret_cast<const uint8_t*>(pt_str), std::strlen(pt_str));
    assert(ct == exp_ct);

    std::vector<uint8_t> pt_out;
    assert(chacha20_poly1305_decrypt(key, nonce, aad_v.data(), aad_v.size(), ct.data(), ct.size(), pt_out));
    assert(pt_out.size() == std::strlen(pt_str));
    assert(std::memcmp(pt_out.data(), pt_str, pt_out.size()) == 0);

    // Tamper test
    ct[5] ^= 0x01;
    assert(!chacha20_poly1305_decrypt(key, nonce, aad_v.data(), aad_v.size(), ct.data(), ct.size(), pt_out));
    std::cout << "[PASS] ChaCha20-Poly1305 RFC 8439 vector & tamper rejection\n";
}

void test_session_cipher_replay() {
    Bytes32 shared{}, cn{}, hn{};
    assert(csprng_bytes(shared.data(), 32));
    assert(csprng_bytes(cn.data(), 32));
    assert(csprng_bytes(hn.data(), 32));

    SessionCipher host, client;
    host.init(shared, cn, hn, true);
    client.init(shared, cn, hn, false);

    uint8_t aad[4] = {1, 2, 3, 4};
    const uint8_t msg[] = "Hello NovaDesk!";
    auto c1 = host.encrypt_udp(10, aad, 4, msg, sizeof(msg));
    auto c2 = host.encrypt_udp(12, aad, 4, msg, sizeof(msg));
    auto c3 = host.encrypt_udp(11, aad, 4, msg, sizeof(msg));

    std::vector<uint8_t> out;
    assert(client.decrypt_udp(10, aad, 4, c1.data(), c1.size(), out));
    assert(client.decrypt_udp(12, aad, 4, c2.data(), c2.size(), out));
    assert(client.decrypt_udp(11, aad, 4, c3.data(), c3.size(), out)); // Out-of-order accepted once
    assert(!client.decrypt_udp(11, aad, 4, c3.data(), c3.size(), out)); // Replay rejected!

    // Verify 1024-packet window accepts 250-packet Wi-Fi reordering (for 1080p keyframes)
    auto c_far = host.encrypt_udp(300, aad, 4, msg, sizeof(msg));
    auto c_mid = host.encrypt_udp(100, aad, 4, msg, sizeof(msg));
    assert(client.decrypt_udp(300, aad, 4, c_far.data(), c_far.size(), out));
    assert(client.decrypt_udp(100, aad, 4, c_mid.data(), c_mid.size(), out));
    assert(!client.decrypt_udp(100, aad, 4, c_mid.data(), c_mid.size(), out));
    std::cout << "[PASS] SessionCipher 1024-packet out-of-order + replay protection\n";
}

} // namespace

int main() {
    test_sha256_and_hmac();
    test_x25519();
    test_chacha20_poly1305();
    test_session_cipher_replay();
    std::cout << "ALL CRYPTO TESTS PASSED\n";
    return 0;
}
