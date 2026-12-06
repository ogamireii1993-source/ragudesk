#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <netinet/in.h>
#endif
#include <string>
#include <vector>

namespace novadesk {

#ifdef _WIN32
using SocketHandle = uintptr_t;
inline constexpr SocketHandle kInvalidSocket = static_cast<SocketHandle>(~0ull);
#else
using SocketHandle = int;
inline constexpr SocketHandle kInvalidSocket = -1;
#endif

struct Endpoint {
    sockaddr_in addr{};
    bool valid = false;

    std::string ip_string() const;
    uint16_t port() const;
    bool equals(const Endpoint& other) const;
};

class TcpSocket {
public:
    TcpSocket() = default;
    explicit TcpSocket(SocketHandle fd) : fd_(fd) {}
    ~TcpSocket();

    TcpSocket(const TcpSocket&) = delete;
    TcpSocket& operator=(const TcpSocket&) = delete;
    TcpSocket(TcpSocket&& other) noexcept;
    TcpSocket& operator=(TcpSocket&& other) noexcept;

    static TcpSocket connect_to(const std::string& host, uint16_t port, int timeout_ms = 5000);

    bool valid() const { return fd_.load(std::memory_order_relaxed) != kInvalidSocket; }
    SocketHandle fd() const { return fd_.load(std::memory_order_relaxed); }
    void close();

    void configure_low_latency();
    bool send_all(const uint8_t* data, size_t len);
    bool recv_all(uint8_t* data, size_t len, int timeout_ms = -1);
    // Returns >0 bytes read, 0 on timeout, -1 on EOF/error.
    int recv_some(uint8_t* data, size_t max_len, int timeout_ms = 100);
    bool poll_readable(int timeout_ms);
    std::string peer_ip() const;

private:
    std::atomic<SocketHandle> fd_{kInvalidSocket};
};

class TcpListener {
public:
    TcpListener() = default;
    ~TcpListener();

    TcpListener(const TcpListener&) = delete;
    TcpListener& operator=(const TcpListener&) = delete;

    bool listen_on(uint16_t port, const std::string& bind_ip = "0.0.0.0");
    void close();
    bool valid() const { return fd_.load(std::memory_order_relaxed) != kInvalidSocket; }
    SocketHandle fd() const { return fd_.load(std::memory_order_relaxed); }
    uint16_t local_port() const;

    // Returns invalid TcpSocket on timeout or stop
    TcpSocket accept_one(int timeout_ms = 200);

private:
    std::atomic<SocketHandle> fd_{kInvalidSocket};
};

class UdpSocket {
public:
    UdpSocket() = default;
    ~UdpSocket();

    UdpSocket(const UdpSocket&) = delete;
    UdpSocket& operator=(const UdpSocket&) = delete;

    bool bind_any(uint16_t port = 0, bool reuse_addr = true, bool enable_broadcast = false);
    void close();
    bool valid() const { return fd_.load(std::memory_order_relaxed) != kInvalidSocket; }
    SocketHandle fd() const { return fd_.load(std::memory_order_relaxed); }
    uint16_t local_port() const;

    void configure_buffers(int sndbuf_bytes = 4 * 1024 * 1024,
                           int rcvbuf_bytes = 4 * 1024 * 1024);

    static Endpoint resolve(const std::string& host, uint16_t port);

    bool send_to(const uint8_t* data, size_t len, const Endpoint& dst);
    int recv_from(uint8_t* buf, size_t max_len, Endpoint& src, int timeout_ms = 10);
    int recv_from_nowait(uint8_t* buf, size_t max_len, Endpoint& src);

private:
    std::atomic<SocketHandle> fd_{kInvalidSocket};
};

std::vector<std::string> get_local_lan_ips();
std::vector<std::string> get_local_broadcast_ips();
std::string get_local_hostname();
std::string get_local_primary_mac();
bool parse_mac_address(const std::string& mac_str, uint8_t out_mac[6]);
bool send_wake_on_lan(const std::string& mac_str);

} // namespace novadesk
