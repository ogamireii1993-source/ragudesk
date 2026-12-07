#include "stun.hpp"
#include "crypto.hpp"

#include <cstdio>

namespace novadesk {

namespace {

inline uint16_t read_be16(const uint8_t* p) {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

inline uint32_t read_be32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

inline void write_be16(uint8_t* p, uint16_t v) {
    p[0] = static_cast<uint8_t>((v >> 8) & 0xFF);
    p[1] = static_cast<uint8_t>(v & 0xFF);
}

inline void write_be32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>((v >> 24) & 0xFF);
    p[1] = static_cast<uint8_t>((v >> 16) & 0xFF);
    p[2] = static_cast<uint8_t>((v >> 8) & 0xFF);
    p[3] = static_cast<uint8_t>(v & 0xFF);
}

std::string ipv4_to_str(uint32_t addr_host_order) {
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%u.%u.%u.%u",
                  (addr_host_order >> 24) & 0xFFu,
                  (addr_host_order >> 16) & 0xFFu,
                  (addr_host_order >> 8) & 0xFFu,
                  addr_host_order & 0xFFu);
    return buf;
}

bool parse_ipv4_str(const std::string& ip, uint32_t& out_addr_host_order) {
    unsigned int a = 0, b = 0, c = 0, d = 0;
    int consumed = 0;
    if (std::sscanf(ip.c_str(), "%u.%u.%u.%u%n", &a, &b, &c, &d, &consumed) != 4 ||
        consumed != static_cast<int>(ip.size())) {
        return false;
    }
    if (a > 255u || b > 255u || c > 255u || d > 255u) return false;
    out_addr_host_order = (a << 24) | (b << 16) | (c << 8) | d;
    return true;
}

} // namespace

std::vector<uint8_t> build_stun_binding_request(std::array<uint8_t, 12>& out_txid) {
    csprng_bytes(out_txid.data(), out_txid.size());
    std::vector<uint8_t> pkt(20, 0);
    write_be16(pkt.data() + 0, kStunBindingRequest);
    write_be16(pkt.data() + 2, 0);
    write_be32(pkt.data() + 4, kStunMagicCookie);
    for (size_t i = 0; i < 12; ++i) pkt[8 + i] = out_txid[i];
    return pkt;
}

bool parse_stun_binding_request(const uint8_t* data,
                                size_t len,
                                std::array<uint8_t, 12>& out_txid) {
    if (!data || len < 20) return false;
    if (read_be16(data + 0) != kStunBindingRequest) return false;
    uint16_t msg_len = read_be16(data + 2);
    if (read_be32(data + 4) != kStunMagicCookie) return false;
    if (20u + msg_len > len) return false;
    for (size_t i = 0; i < 12; ++i) out_txid[i] = data[8 + i];
    return true;
}

std::vector<uint8_t> build_stun_binding_response(const std::array<uint8_t, 12>& txid,
                                                 const std::string& client_ip,
                                                 uint16_t client_port) {
    uint32_t addr_host = 0;
    if (!parse_ipv4_str(client_ip, addr_host)) {
        addr_host = 0x7F000001u; // 127.0.0.1 fallback if non-IPv4 string
    }
    std::vector<uint8_t> pkt(32, 0);
    write_be16(pkt.data() + 0, kStunBindingResponse);
    write_be16(pkt.data() + 2, 12); // attribute header (4) + XOR-MAPPED-ADDRESS IPv4 value (8)
    write_be32(pkt.data() + 4, kStunMagicCookie);
    for (size_t i = 0; i < 12; ++i) pkt[8 + i] = txid[i];

    // Attribute 0x0020 XOR-MAPPED-ADDRESS
    write_be16(pkt.data() + 20, 0x0020u);
    write_be16(pkt.data() + 22, 8);
    pkt[24] = 0x00;
    pkt[25] = 0x01; // IPv4 family
    write_be16(pkt.data() + 26, static_cast<uint16_t>(client_port ^ static_cast<uint16_t>(kStunMagicCookie >> 16)));
    write_be32(pkt.data() + 28, addr_host ^ kStunMagicCookie);
    return pkt;
}

bool parse_stun_binding_response(const uint8_t* data,
                                 size_t len,
                                 const std::array<uint8_t, 12>& expected_txid,
                                 std::string& out_ip,
                                 uint16_t& out_port) {
    if (!data || len < 20) return false;
    if (read_be16(data + 0) != kStunBindingResponse) return false;
    uint16_t msg_len = read_be16(data + 2);
    if (read_be32(data + 4) != kStunMagicCookie) return false;
    if (20u + msg_len > len) return false;

    for (size_t i = 0; i < 12; ++i) {
        if (data[8 + i] != expected_txid[i]) return false;
    }

    bool have_fallback = false;
    std::string fb_ip;
    uint16_t fb_port = 0;

    size_t pos = 20;
    const size_t end = 20u + msg_len;
    while (pos + 4 <= end) {
        uint16_t attr_type = read_be16(data + pos);
        uint16_t attr_len = read_be16(data + pos + 2);
        pos += 4;
        if (pos + attr_len > end) break;

        if ((attr_type == 0x0020u || attr_type == 0x0001u) && attr_len >= 8) {
            uint8_t family = data[pos + 1];
            if (family == 0x01) { // IPv4
                uint16_t port = read_be16(data + pos + 2);
                uint32_t addr = read_be32(data + pos + 4);
                if (attr_type == 0x0020u) {
                    port ^= static_cast<uint16_t>(kStunMagicCookie >> 16);
                    addr ^= kStunMagicCookie;
                    out_port = port;
                    out_ip = ipv4_to_str(addr);
                    return true;
                } else {
                    have_fallback = true;
                    fb_port = port;
                    fb_ip = ipv4_to_str(addr);
                }
            }
        }
        size_t padded = (static_cast<size_t>(attr_len) + 3u) & ~size_t(3u);
        pos += padded;
    }

    if (have_fallback) {
        out_ip = fb_ip;
        out_port = fb_port;
        return true;
    }
    return false;
}

bool stun_discover_public_endpoint(UdpSocket& sock,
                                   const std::string& stun_host,
                                   uint16_t stun_port,
                                   std::string& out_ip,
                                   uint16_t& out_port,
                                   int timeout_ms) {
    if (!sock.valid()) return false;
    Endpoint dst = UdpSocket::resolve(stun_host, stun_port);
    if (!dst.valid) return false;

    std::array<uint8_t, 12> txid{};
    auto req = build_stun_binding_request(txid);
    if (!sock.send_to(req.data(), req.size(), dst)) return false;

    uint8_t buf[1024];
    Endpoint src;
    int elapsed = 0;
    const int step = 100;
    while (elapsed < timeout_ms) {
        int n = sock.recv_from(buf, sizeof(buf), src, step);
        elapsed += step;
        if (n >= 20 && parse_stun_binding_response(buf, static_cast<size_t>(n), txid, out_ip, out_port)) {
            return true;
        }
    }
    return false;
}

NatProbeResult probe_nat_type(UdpSocket& sock,
                              const std::string& stun1_host,
                              uint16_t stun1_port,
                              const std::string& stun2_host,
                              uint16_t stun2_port,
                              int timeout_ms) {
    NatProbeResult res;
    std::string ip1;
    uint16_t port1 = 0;
    if (!stun_discover_public_endpoint(sock, stun1_host, stun1_port, ip1, port1, timeout_ms)) {
        res.summary = "STUN unreachable / UDP blocked";
        return res;
    }
    res.ok = true;
    res.public_ip = ip1;
    res.public_port = port1;

    if (stun2_host.empty() || stun2_port == 0) {
        res.symmetric_nat = false;
        res.summary = "Public endpoint discovered (single STUN)";
        return res;
    }

    std::string ip2;
    uint16_t port2 = 0;
    if (!stun_discover_public_endpoint(sock, stun2_host, stun2_port, ip2, port2, timeout_ms)) {
        res.symmetric_nat = false;
        res.summary = "Public endpoint discovered (single STUN)";
        return res;
    }

    if (port2 != port1 || ip2 != ip1) {
        res.symmetric_nat = true;
        res.summary = "Symmetric NAT / CGNAT (Relay fallback)";
    } else {
        res.symmetric_nat = false;
        res.summary = "Cone / Endpoint-Independent NAT (P2P ready)";
    }
    return res;
}

} // namespace novadesk
