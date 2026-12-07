#pragma once

#include "net_socket.hpp"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace novadesk {

// Pure C++20 RFC 5389 STUN Binding Request/Response helper (IPv4).
inline constexpr uint32_t kStunMagicCookie = 0x2112A442u;
inline constexpr uint16_t kStunBindingRequest = 0x0001u;
inline constexpr uint16_t kStunBindingResponse = 0x0101u;

std::vector<uint8_t> build_stun_binding_request(std::array<uint8_t, 12>& out_txid);

bool parse_stun_binding_request(const uint8_t* data,
                                size_t len,
                                std::array<uint8_t, 12>& out_txid);

std::vector<uint8_t> build_stun_binding_response(const std::array<uint8_t, 12>& txid,
                                                 const std::string& client_ip,
                                                 uint16_t client_port);

bool parse_stun_binding_response(const uint8_t* data,
                                 size_t len,
                                 const std::array<uint8_t, 12>& expected_txid,
                                 std::string& out_ip,
                                 uint16_t& out_port);

bool stun_discover_public_endpoint(UdpSocket& sock,
                                   const std::string& stun_host,
                                   uint16_t stun_port,
                                   std::string& out_ip,
                                   uint16_t& out_port,
                                   int timeout_ms = 1500);

struct NatProbeResult {
    bool ok = false;
    std::string public_ip;
    uint16_t public_port = 0;
    bool symmetric_nat = false;
    std::string summary;
};

NatProbeResult probe_nat_type(UdpSocket& sock,
                              const std::string& stun1_host,
                              uint16_t stun1_port,
                              const std::string& stun2_host,
                              uint16_t stun2_port,
                              int timeout_ms = 1200);

} // namespace novadesk
