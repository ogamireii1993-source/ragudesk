#include "net_socket.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <limits>
#include <mutex>
#include <unordered_set>

#ifdef _WIN32
#include <iphlpapi.h>
#else
#include <arpa/inet.h>
#include <cerrno>
#include <fcntl.h>
#include <fstream>
#include <ifaddrs.h>
#include <net/if.h>
#ifdef __APPLE__
#include <net/if_dl.h>
#endif
#include <netdb.h>
#include <netinet/ip.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace novadesk {

namespace {

#ifdef _WIN32
using NativeSocket = SOCKET;
using SockLen = int;

void ensure_winsock() {
    static std::once_flag once;
    std::call_once(once, []() {
        WSADATA wsa{};
        ::WSAStartup(MAKEWORD(2, 2), &wsa);
    });
}

inline NativeSocket to_native(SocketHandle fd) {
    return static_cast<NativeSocket>(fd);
}

inline bool last_err_is_intr() {
    return ::WSAGetLastError() == WSAEINTR;
}

inline void close_raw_socket(SocketHandle fd) {
    if (fd != kInvalidSocket) {
        ::closesocket(to_native(fd));
    }
}

inline void shutdown_and_close_raw(SocketHandle fd) {
    if (fd != kInvalidSocket) {
        ::shutdown(to_native(fd), SD_BOTH);
        ::closesocket(to_native(fd));
    }
}

inline int poll_one(SocketHandle fd, short events, int timeout_ms, short* revents_out = nullptr) {
    WSAPOLLFD pfd{};
    pfd.fd = to_native(fd);
    pfd.events = events;
    int prc = ::WSAPoll(&pfd, 1, timeout_ms);
    if (revents_out) *revents_out = pfd.revents;
    return prc;
}

PIP_ADAPTER_ADDRESSES query_ipv4_adapters(std::vector<uint8_t>& buf) {
    ensure_winsock();
    ULONG buf_len = 15000;
    buf.resize(buf_len);
    PIP_ADAPTER_ADDRESSES addrs = reinterpret_cast<PIP_ADAPTER_ADDRESSES>(buf.data());
    ULONG rc = ::GetAdaptersAddresses(AF_INET, GAA_FLAG_INCLUDE_PREFIX, nullptr, addrs, &buf_len);
    if (rc == ERROR_BUFFER_OVERFLOW) {
        buf.resize(buf_len);
        addrs = reinterpret_cast<PIP_ADAPTER_ADDRESSES>(buf.data());
        rc = ::GetAdaptersAddresses(AF_INET, GAA_FLAG_INCLUDE_PREFIX, nullptr, addrs, &buf_len);
    }
    return (rc == ERROR_SUCCESS) ? addrs : nullptr;
}
#else
using NativeSocket = int;
using SockLen = socklen_t;

inline void ensure_winsock() {}

inline NativeSocket to_native(SocketHandle fd) {
    return fd;
}

inline bool last_err_is_intr() {
    return errno == EINTR;
}

inline void close_raw_socket(SocketHandle fd) {
    if (fd != kInvalidSocket) {
        ::close(fd);
    }
}

inline void shutdown_and_close_raw(SocketHandle fd) {
    if (fd != kInvalidSocket) {
        ::shutdown(fd, SHUT_RDWR);
        ::close(fd);
    }
}

inline int poll_one(SocketHandle fd, short events, int timeout_ms, short* revents_out = nullptr) {
    struct pollfd pfd{fd, events, 0};
    int prc = ::poll(&pfd, 1, timeout_ms);
    if (revents_out) *revents_out = pfd.revents;
    return prc;
}
#endif

inline int send_flags_no_sigpipe() {
#ifdef MSG_NOSIGNAL
    return MSG_NOSIGNAL;
#else
    return 0;
#endif
}

inline void apply_nosigpipe(SocketHandle fd) {
#ifdef SO_NOSIGPIPE
    int one = 1;
    ::setsockopt(to_native(fd), SOL_SOCKET, SO_NOSIGPIPE,
                 reinterpret_cast<const char*>(&one), sizeof(one));
#else
    (void)fd;
#endif
}

inline void apply_low_delay_tos(SocketHandle fd) {
#ifndef _WIN32
    int tos = IPTOS_LOWDELAY;
    ::setsockopt(to_native(fd), IPPROTO_IP, IP_TOS, &tos, sizeof(tos));
#else
    (void)fd;
#endif
}

} // namespace

std::string Endpoint::ip_string() const {
    if (!valid) return {};
    ensure_winsock();
    char buf[INET_ADDRSTRLEN]{};
    ::inet_ntop(AF_INET, &addr.sin_addr, buf, sizeof(buf));
    return std::string(buf);
}

uint16_t Endpoint::port() const {
    return valid ? ntohs(addr.sin_port) : 0;
}

bool Endpoint::equals(const Endpoint& other) const {
    return valid && other.valid &&
           addr.sin_addr.s_addr == other.addr.sin_addr.s_addr &&
           addr.sin_port == other.addr.sin_port;
}

TcpSocket::~TcpSocket() {
    close();
}

TcpSocket::TcpSocket(TcpSocket&& other) noexcept : fd_(other.fd_.exchange(kInvalidSocket)) {}

TcpSocket& TcpSocket::operator=(TcpSocket&& other) noexcept {
    if (this != &other) {
        close();
        fd_.store(other.fd_.exchange(kInvalidSocket));
    }
    return *this;
}

void TcpSocket::close() {
    SocketHandle fd = fd_.exchange(kInvalidSocket);
    shutdown_and_close_raw(fd);
}

void TcpSocket::configure_low_latency() {
    SocketHandle fd = fd_.load();
    if (fd == kInvalidSocket) return;
    int one = 1;
    ::setsockopt(to_native(fd), IPPROTO_TCP, TCP_NODELAY,
                 reinterpret_cast<const char*>(&one), sizeof(one));
    apply_low_delay_tos(fd);
    apply_nosigpipe(fd);
}

TcpSocket TcpSocket::connect_to(const std::string& host, uint16_t port, int timeout_ms) {
    ensure_winsock();
    struct addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo* res = nullptr;
    std::string port_str = std::to_string(port);
    if (::getaddrinfo(host.c_str(), port_str.c_str(), &hints, &res) != 0 || !res) {
        return {};
    }

    SocketHandle fd = static_cast<SocketHandle>(::socket(res->ai_family, res->ai_socktype, res->ai_protocol));
    if (fd == kInvalidSocket) {
        ::freeaddrinfo(res);
        return {};
    }

#ifdef _WIN32
    u_long nonblock = 1;
    ::ioctlsocket(to_native(fd), FIONBIO, &nonblock);

    int rc = ::connect(to_native(fd), res->ai_addr, static_cast<int>(res->ai_addrlen));
    ::freeaddrinfo(res);

    if (rc == SOCKET_ERROR) {
        if (::WSAGetLastError() != WSAEWOULDBLOCK) {
            close_raw_socket(fd);
            return {};
        }
        short revents = 0;
        int prc = poll_one(fd, POLLOUT, timeout_ms, &revents);
        if (prc <= 0) {
            close_raw_socket(fd);
            return {};
        }
        int so_err = 0;
        SockLen slen = sizeof(so_err);
        ::getsockopt(to_native(fd), SOL_SOCKET, SO_ERROR,
                     reinterpret_cast<char*>(&so_err), &slen);
        if (so_err != 0 || (revents & (POLLERR | POLLHUP)) != 0) {
            close_raw_socket(fd);
            return {};
        }
    }

    u_long blocking = 0;
    ::ioctlsocket(to_native(fd), FIONBIO, &blocking);
#else
    int flags = ::fcntl(fd, F_GETFL, 0);
    ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);

    int rc = ::connect(fd, res->ai_addr, res->ai_addrlen);
    ::freeaddrinfo(res);

    if (rc < 0 && errno != EINPROGRESS) {
        close_raw_socket(fd);
        return {};
    }
    if (rc < 0) {
        short revents = 0;
        int prc = poll_one(fd, POLLOUT, timeout_ms, &revents);
        if (prc <= 0) {
            close_raw_socket(fd);
            return {};
        }
        int so_err = 0;
        SockLen slen = sizeof(so_err);
        ::getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &slen);
        if (so_err != 0) {
            close_raw_socket(fd);
            return {};
        }
    }

    ::fcntl(fd, F_SETFL, flags); // Restore blocking mode
#endif
    TcpSocket sock(fd);
    sock.configure_low_latency();
    return sock;
}

bool TcpSocket::send_all(const uint8_t* data, size_t len) {
    SocketHandle fd = fd_.load();
    if (fd == kInvalidSocket) return false;
    size_t sent = 0;
    while (sent < len) {
        int chunk = static_cast<int>(std::min<size_t>(
            len - sent, static_cast<size_t>(std::numeric_limits<int>::max())));
        auto n = ::send(to_native(fd),
                        reinterpret_cast<const char*>(data + sent),
                        chunk,
                        send_flags_no_sigpipe());
        if (n < 0) {
            if (last_err_is_intr()) continue;
            return false;
        }
        if (n == 0) return false;
        sent += static_cast<size_t>(n);
    }
    return true;
}

bool TcpSocket::recv_all(uint8_t* data, size_t len, int timeout_ms) {
    SocketHandle fd = fd_.load();
    if (fd == kInvalidSocket) return false;
    size_t got = 0;
    while (got < len) {
        if (timeout_ms >= 0) {
            int prc = poll_one(fd, POLLIN, timeout_ms);
            if (prc < 0 && last_err_is_intr()) continue;
            if (prc <= 0) return false;
        }
        int chunk = static_cast<int>(std::min<size_t>(
            len - got, static_cast<size_t>(std::numeric_limits<int>::max())));
        auto n = ::recv(to_native(fd),
                        reinterpret_cast<char*>(data + got),
                        chunk,
                        0);
        if (n < 0) {
            if (last_err_is_intr()) continue;
            return false;
        }
        if (n == 0) return false;
        got += static_cast<size_t>(n);
    }
    return true;
}

int TcpSocket::recv_some(uint8_t* data, size_t max_len, int timeout_ms) {
    SocketHandle fd = fd_.load();
    if (fd == kInvalidSocket || !data || max_len == 0) return -1;
    if (timeout_ms >= 0) {
        int prc = poll_one(fd, POLLIN, timeout_ms);
        if (prc == 0) return 0;
        if (prc < 0) {
            return last_err_is_intr() ? 0 : -1;
        }
    }
    int chunk = static_cast<int>(std::min<size_t>(
        max_len, static_cast<size_t>(std::numeric_limits<int>::max())));
    auto n = ::recv(to_native(fd), reinterpret_cast<char*>(data), chunk, 0);
    if (n < 0) {
        return last_err_is_intr() ? 0 : -1;
    }
    if (n == 0) return -1;
    return static_cast<int>(n);
}

bool TcpSocket::poll_readable(int timeout_ms) {
    SocketHandle fd = fd_.load();
    if (fd == kInvalidSocket) return false;
    short revents = 0;
    int prc = poll_one(fd, POLLIN, timeout_ms, &revents);
    return prc > 0 && (revents & (POLLIN | POLLERR | POLLHUP)) != 0;
}

std::string TcpSocket::peer_ip() const {
    SocketHandle fd = fd_.load();
    if (fd == kInvalidSocket) return {};
    sockaddr_in sa{};
    SockLen len = sizeof(sa);
    if (::getpeername(to_native(fd), reinterpret_cast<sockaddr*>(&sa), &len) != 0) return {};
    char buf[INET_ADDRSTRLEN]{};
    ::inet_ntop(AF_INET, &sa.sin_addr, buf, sizeof(buf));
    return std::string(buf);
}

// ============================================================================
// TcpListener
// ============================================================================
TcpListener::~TcpListener() {
    close();
}

bool TcpListener::listen_on(uint16_t port, const std::string& bind_ip) {
    ensure_winsock();
    close();
    SocketHandle fd = static_cast<SocketHandle>(::socket(AF_INET, SOCK_STREAM, 0));
    if (fd == kInvalidSocket) return false;

    int one = 1;
    ::setsockopt(to_native(fd), SOL_SOCKET, SO_REUSEADDR,
                 reinterpret_cast<const char*>(&one), sizeof(one));

    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_port = htons(port);
    if (::inet_pton(AF_INET, bind_ip.c_str(), &sa.sin_addr) != 1) {
        sa.sin_addr.s_addr = INADDR_ANY;
    }

    if (::bind(to_native(fd), reinterpret_cast<sockaddr*>(&sa), sizeof(sa)) != 0 ||
        ::listen(to_native(fd), 16) != 0) {
        close_raw_socket(fd);
        return false;
    }
    fd_.store(fd);
    return true;
}

void TcpListener::close() {
    SocketHandle fd = fd_.exchange(kInvalidSocket);
    shutdown_and_close_raw(fd);
}

uint16_t TcpListener::local_port() const {
    SocketHandle fd = fd_.load();
    if (fd == kInvalidSocket) return 0;
    sockaddr_in sa{};
    SockLen len = sizeof(sa);
    if (::getsockname(to_native(fd), reinterpret_cast<sockaddr*>(&sa), &len) != 0) return 0;
    return ntohs(sa.sin_port);
}

TcpSocket TcpListener::accept_one(int timeout_ms) {
    SocketHandle fd = fd_.load();
    if (fd == kInvalidSocket) return {};
    int prc = poll_one(fd, POLLIN, timeout_ms);
    if (prc <= 0) return {};
    sockaddr_in peer{};
    SockLen len = sizeof(peer);
    SocketHandle cfd = static_cast<SocketHandle>(
        ::accept(to_native(fd), reinterpret_cast<sockaddr*>(&peer), &len));
    if (cfd == kInvalidSocket) return {};
    TcpSocket sock(cfd);
    sock.configure_low_latency();
    return sock;
}

// ============================================================================
// UdpSocket
// ============================================================================
UdpSocket::~UdpSocket() {
    close();
}

bool UdpSocket::bind_any(uint16_t port, bool reuse_addr, bool enable_broadcast) {
    ensure_winsock();
    close();
    SocketHandle new_fd = static_cast<SocketHandle>(::socket(AF_INET, SOCK_DGRAM, 0));
    if (new_fd == kInvalidSocket) return false;

    int one = 1;
    if (reuse_addr) {
        ::setsockopt(to_native(new_fd), SOL_SOCKET, SO_REUSEADDR,
                     reinterpret_cast<const char*>(&one), sizeof(one));
#ifdef SO_REUSEPORT
        ::setsockopt(to_native(new_fd), SOL_SOCKET, SO_REUSEPORT,
                     reinterpret_cast<const char*>(&one), sizeof(one));
#endif
    }
    if (enable_broadcast) {
        ::setsockopt(to_native(new_fd), SOL_SOCKET, SO_BROADCAST,
                     reinterpret_cast<const char*>(&one), sizeof(one));
    }
#ifdef _WIN32
    {
        constexpr DWORD kSioUdpConnReset = 0x9800000Cu;
        BOOL conn_reset = FALSE;
        DWORD bytes_ret = 0;
        ::WSAIoctl(to_native(new_fd), kSioUdpConnReset, &conn_reset, sizeof(conn_reset),
                   nullptr, 0, &bytes_ret, nullptr, nullptr);
    }
#endif
    apply_low_delay_tos(new_fd);
    apply_nosigpipe(new_fd);

    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_port = htons(port);
    sa.sin_addr.s_addr = INADDR_ANY;
    if (::bind(to_native(new_fd), reinterpret_cast<sockaddr*>(&sa), sizeof(sa)) != 0) {
        close_raw_socket(new_fd);
        return false;
    }
    fd_.store(new_fd);
    return true;
}

void UdpSocket::close() {
    SocketHandle fd = fd_.exchange(kInvalidSocket);
    close_raw_socket(fd);
}

uint16_t UdpSocket::local_port() const {
    SocketHandle fd = fd_.load();
    if (fd == kInvalidSocket) return 0;
    sockaddr_in sa{};
    SockLen len = sizeof(sa);
    if (::getsockname(to_native(fd), reinterpret_cast<sockaddr*>(&sa), &len) != 0) return 0;
    return ntohs(sa.sin_port);
}

void UdpSocket::configure_buffers(int sndbuf_bytes, int rcvbuf_bytes) {
    SocketHandle fd = fd_.load();
    if (fd == kInvalidSocket) return;
    auto set_with_fallback = [fd](int opt, int requested) {
        const int candidates[] = {requested, 2 * 1024 * 1024, 1 * 1024 * 1024, 512 * 1024, 256 * 1024};
        for (int i = 0; i < 5; ++i) {
            int sz = candidates[i];
            if (sz <= 0 || (i > 0 && sz >= requested)) continue;
            if (::setsockopt(to_native(fd), SOL_SOCKET, opt,
                             reinterpret_cast<const char*>(&sz), sizeof(sz)) == 0) {
                return;
            }
        }
    };
    set_with_fallback(SO_SNDBUF, sndbuf_bytes);
    set_with_fallback(SO_RCVBUF, rcvbuf_bytes);
}

Endpoint UdpSocket::resolve(const std::string& host, uint16_t port) {
    ensure_winsock();
    Endpoint ep{};
    struct addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    struct addrinfo* res = nullptr;
    std::string port_str = std::to_string(port);
    if (::getaddrinfo(host.c_str(), port_str.c_str(), &hints, &res) == 0 && res) {
        std::memcpy(&ep.addr, res->ai_addr, sizeof(sockaddr_in));
        ep.valid = true;
        ::freeaddrinfo(res);
    }
    return ep;
}

bool UdpSocket::send_to(const uint8_t* data, size_t len, const Endpoint& dst) {
    SocketHandle fd = fd_.load();
    if (fd == kInvalidSocket || !dst.valid) return false;
    if (len > static_cast<size_t>(std::numeric_limits<int>::max())) return false;
    auto n = ::sendto(to_native(fd),
                      reinterpret_cast<const char*>(data),
                      static_cast<int>(len),
                      send_flags_no_sigpipe(),
                      reinterpret_cast<const sockaddr*>(&dst.addr),
                      sizeof(dst.addr));
    return n == static_cast<decltype(n)>(len);
}

int UdpSocket::recv_from(uint8_t* buf, size_t max_len, Endpoint& src, int timeout_ms) {
    SocketHandle fd = fd_.load();
    if (fd == kInvalidSocket) return -1;
    if (timeout_ms >= 0) {
        short revents = 0;
        int prc = poll_one(fd, POLLIN, timeout_ms, &revents);
        if (prc == 0) return 0;
        if (prc < 0) return -1;
        if ((revents & POLLIN) == 0) return 0;
    }
    SockLen addrlen = sizeof(src.addr);
    int want = static_cast<int>(std::min<size_t>(
        max_len, static_cast<size_t>(std::numeric_limits<int>::max())));
    auto n = ::recvfrom(to_native(fd),
                        reinterpret_cast<char*>(buf),
                        want,
                        0,
                        reinterpret_cast<sockaddr*>(&src.addr),
                        &addrlen);
    if (n <= 0) return -1;
    src.valid = true;
    return static_cast<int>(n);
}

int UdpSocket::recv_from_nowait(uint8_t* buf, size_t max_len, Endpoint& src) {
    SocketHandle fd = fd_.load();
    if (fd == kInvalidSocket) return -1;
#ifdef _WIN32
    WSAPOLLFD pfd{};
    pfd.fd = to_native(fd);
    pfd.events = POLLIN;
    int prc = ::WSAPoll(&pfd, 1, 0);
    if (prc < 0) return -1;
    if (prc == 0 || (pfd.revents & POLLIN) == 0) return 0;
    SockLen addrlen = sizeof(src.addr);
    int want = static_cast<int>(std::min<size_t>(
        max_len, static_cast<size_t>(std::numeric_limits<int>::max())));
    int n = ::recvfrom(to_native(fd),
                       reinterpret_cast<char*>(buf),
                       want,
                       0,
                       reinterpret_cast<sockaddr*>(&src.addr),
                       &addrlen);
    if (n == SOCKET_ERROR) {
        if (::WSAGetLastError() == WSAEWOULDBLOCK) return 0;
        return -1;
    }
    if (n == 0) return 0;
    src.valid = true;
    return n;
#else
    SockLen addrlen = sizeof(src.addr);
    ssize_t n = ::recvfrom(fd, buf, max_len, MSG_DONTWAIT,
                           reinterpret_cast<sockaddr*>(&src.addr), &addrlen);
    if (n < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK) return 0;
        return -1;
    }
    if (n == 0) return 0;
    src.valid = true;
    return static_cast<int>(n);
#endif
}

std::vector<std::string> get_local_lan_ips() {
    std::vector<std::string> ips;
#ifdef _WIN32
    std::vector<uint8_t> buf;
    PIP_ADAPTER_ADDRESSES addrs = query_ipv4_adapters(buf);
    if (!addrs) return ips;
    for (PIP_ADAPTER_ADDRESSES a = addrs; a != nullptr; a = a->Next) {
        if (a->IfType == IF_TYPE_SOFTWARE_LOOPBACK || a->OperStatus != IfOperStatusUp) continue;
        for (PIP_ADAPTER_UNICAST_ADDRESS u = a->FirstUnicastAddress; u != nullptr; u = u->Next) {
            if (!u->Address.lpSockaddr || u->Address.lpSockaddr->sa_family != AF_INET) continue;
            auto* sa = reinterpret_cast<const sockaddr_in*>(u->Address.lpSockaddr);
            char ip_buf[INET_ADDRSTRLEN]{};
            if (!::inet_ntop(AF_INET, &sa->sin_addr, ip_buf, sizeof(ip_buf))) continue;
            std::string ip(ip_buf);
            if (ip == "127.0.0.1" || ip.rfind("169.254.", 0) == 0) continue;
            ips.push_back(std::move(ip));
        }
    }
#else
    struct ifaddrs* ifa = nullptr;
    if (::getifaddrs(&ifa) != 0 || !ifa) return ips;
    for (auto* p = ifa; p != nullptr; p = p->ifa_next) {
        if (!p->ifa_addr || p->ifa_addr->sa_family != AF_INET) continue;
        auto* sa = reinterpret_cast<sockaddr_in*>(p->ifa_addr);
        char buf[INET_ADDRSTRLEN]{};
        ::inet_ntop(AF_INET, &sa->sin_addr, buf, sizeof(buf));
        std::string ip(buf);
        if (ip == "127.0.0.1" || ip.rfind("169.254.", 0) == 0) continue;
        ips.push_back(ip);
    }
    ::freeifaddrs(ifa);
#endif
    return ips;
}

std::vector<std::string> get_local_broadcast_ips() {
    std::vector<std::string> bcasts;
    std::unordered_set<std::string> seen;
#ifdef _WIN32
    std::vector<uint8_t> buf;
    PIP_ADAPTER_ADDRESSES addrs = query_ipv4_adapters(buf);
    if (!addrs) return bcasts;
    for (PIP_ADAPTER_ADDRESSES a = addrs; a != nullptr; a = a->Next) {
        if (a->IfType == IF_TYPE_SOFTWARE_LOOPBACK || a->OperStatus != IfOperStatusUp) continue;
        for (PIP_ADAPTER_UNICAST_ADDRESS u = a->FirstUnicastAddress; u != nullptr; u = u->Next) {
            if (!u->Address.lpSockaddr || u->Address.lpSockaddr->sa_family != AF_INET) continue;
            auto* sa = reinterpret_cast<const sockaddr_in*>(u->Address.lpSockaddr);
            char ip_buf[INET_ADDRSTRLEN]{};
            if (!::inet_ntop(AF_INET, &sa->sin_addr, ip_buf, sizeof(ip_buf))) continue;
            std::string ip(ip_buf);
            if (ip.empty() || ip == "0.0.0.0" ||
                ip.rfind("127.", 0) == 0 || ip.rfind("169.254.", 0) == 0) {
                continue;
            }
            uint8_t prefix = u->OnLinkPrefixLength;
            if (prefix > 32) continue;
            uint32_t mask = (prefix == 0) ? 0u : htonl(0xFFFFFFFFu << (32u - prefix));
            in_addr baddr{};
            baddr.s_addr = sa->sin_addr.s_addr | ~mask;
            char b_buf[INET_ADDRSTRLEN]{};
            if (!::inet_ntop(AF_INET, &baddr, b_buf, sizeof(b_buf))) continue;
            std::string bip(b_buf);
            if (bip.empty() || bip == "0.0.0.0" ||
                bip.rfind("127.", 0) == 0 || bip.rfind("169.254.", 0) == 0) {
                continue;
            }
            if (seen.insert(bip).second) {
                bcasts.push_back(std::move(bip));
            }
        }
    }
#else
    struct ifaddrs* ifa = nullptr;
    if (::getifaddrs(&ifa) != 0 || !ifa) return bcasts;
    for (auto* p = ifa; p != nullptr; p = p->ifa_next) {
        if ((p->ifa_flags & IFF_UP) == 0 ||
            (p->ifa_flags & IFF_BROADCAST) == 0 ||
            (p->ifa_flags & IFF_LOOPBACK) != 0) {
            continue;
        }
        if (!p->ifa_broadaddr || p->ifa_broadaddr->sa_family != AF_INET) continue;
        auto* ba = reinterpret_cast<sockaddr_in*>(p->ifa_broadaddr);
        char buf[INET_ADDRSTRLEN]{};
        if (!::inet_ntop(AF_INET, &ba->sin_addr, buf, sizeof(buf))) continue;
        std::string ip(buf);
        if (ip.empty() || ip == "0.0.0.0" ||
            ip.rfind("127.", 0) == 0 || ip.rfind("169.254.", 0) == 0) {
            continue;
        }
        if (seen.insert(ip).second) {
            bcasts.push_back(std::move(ip));
        }
    }
    ::freeifaddrs(ifa);
#endif
    return bcasts;
}

std::string get_local_hostname() {
    ensure_winsock();
    char buf[256]{};
    if (::gethostname(buf, sizeof(buf) - 1) == 0 && buf[0] != '\0') {
        return std::string(buf);
    }
    return "novadesk-host";
}

bool parse_mac_address(const std::string& mac_str, uint8_t out_mac[6]) {
    if (mac_str.size() != 17) return false;
    bool all_zero = true;
    for (int i = 0; i < 6; ++i) {
        char c0 = mac_str[static_cast<size_t>(i * 3)];
        char c1 = mac_str[static_cast<size_t>(i * 3 + 1)];
        auto hex_val = [](char ch) -> int {
            if (ch >= '0' && ch <= '9') return ch - '0';
            if (ch >= 'a' && ch <= 'f') return 10 + (ch - 'a');
            if (ch >= 'A' && ch <= 'F') return 10 + (ch - 'A');
            return -1;
        };
        int hi = hex_val(c0);
        int lo = hex_val(c1);
        if (hi < 0 || lo < 0) return false;
        if (i < 5) {
            char sep = mac_str[static_cast<size_t>(i * 3 + 2)];
            if (sep != ':' && sep != '-') return false;
        }
        out_mac[i] = static_cast<uint8_t>((hi << 4) | lo);
        if (out_mac[i] != 0) all_zero = false;
    }
    return !all_zero;
}

std::string get_local_primary_mac() {
#ifdef _WIN32
    std::vector<uint8_t> buf;
    PIP_ADAPTER_ADDRESSES addrs = query_ipv4_adapters(buf);
    if (!addrs) return {};
    for (PIP_ADAPTER_ADDRESSES a = addrs; a != nullptr; a = a->Next) {
        if (a->IfType == IF_TYPE_SOFTWARE_LOOPBACK || a->OperStatus != IfOperStatusUp) continue;
        if (a->PhysicalAddressLength != 6) continue;
        bool has_lan_ip = false;
        for (PIP_ADAPTER_UNICAST_ADDRESS u = a->FirstUnicastAddress; u != nullptr; u = u->Next) {
            if (!u->Address.lpSockaddr || u->Address.lpSockaddr->sa_family != AF_INET) continue;
            auto* sa = reinterpret_cast<const sockaddr_in*>(u->Address.lpSockaddr);
            char ip_buf[INET_ADDRSTRLEN]{};
            if (!::inet_ntop(AF_INET, &sa->sin_addr, ip_buf, sizeof(ip_buf))) continue;
            std::string ip(ip_buf);
            if (ip != "127.0.0.1" && ip.rfind("169.254.", 0) != 0) {
                has_lan_ip = true;
                break;
            }
        }
        if (!has_lan_ip) continue;
        char mac_buf[24]{};
        std::snprintf(mac_buf, sizeof(mac_buf), "%02X:%02X:%02X:%02X:%02X:%02X",
                      a->PhysicalAddress[0], a->PhysicalAddress[1], a->PhysicalAddress[2],
                      a->PhysicalAddress[3], a->PhysicalAddress[4], a->PhysicalAddress[5]);
        uint8_t check[6]{};
        if (parse_mac_address(mac_buf, check)) {
            return std::string(mac_buf);
        }
    }
    return {};
#else
    struct ifaddrs* ifa = nullptr;
    if (::getifaddrs(&ifa) != 0 || !ifa) return {};

    std::string active_if;
    for (auto* p = ifa; p != nullptr; p = p->ifa_next) {
        if (!p->ifa_name || !p->ifa_addr || p->ifa_addr->sa_family != AF_INET) continue;
        if ((p->ifa_flags & IFF_UP) == 0 || (p->ifa_flags & IFF_LOOPBACK) != 0) continue;
        auto* sa = reinterpret_cast<sockaddr_in*>(p->ifa_addr);
        char buf[INET_ADDRSTRLEN]{};
        if (!::inet_ntop(AF_INET, &sa->sin_addr, buf, sizeof(buf))) continue;
        std::string ip(buf);
        if (ip == "127.0.0.1" || ip.rfind("169.254.", 0) == 0) continue;
        active_if = p->ifa_name;
        break;
    }

    std::string mac_out;
#ifdef __APPLE__
    for (auto* p = ifa; p != nullptr; p = p->ifa_next) {
        if (!p->ifa_name || !p->ifa_addr || p->ifa_addr->sa_family != AF_LINK) continue;
        if (!active_if.empty() && active_if != p->ifa_name) continue;
        auto* sdl = reinterpret_cast<const sockaddr_dl*>(p->ifa_addr);
        if (sdl->sdl_alen == 6) {
            const uint8_t* ptr = reinterpret_cast<const uint8_t*>(LLADDR(sdl));
            char mac_buf[24]{};
            std::snprintf(mac_buf, sizeof(mac_buf), "%02X:%02X:%02X:%02X:%02X:%02X",
                          ptr[0], ptr[1], ptr[2], ptr[3], ptr[4], ptr[5]);
            uint8_t check[6]{};
            if (parse_mac_address(mac_buf, check)) {
                mac_out = mac_buf;
                break;
            }
        }
    }
#else
    auto read_sys_mac = [](const std::string& ifn) -> std::string {
        std::ifstream ifs("/sys/class/net/" + ifn + "/address");
        if (!ifs.is_open()) return {};
        std::string line;
        std::getline(ifs, line);
        while (!line.empty() && (line.back() == '\n' || line.back() == '\r' || line.back() == ' ')) {
            line.pop_back();
        }
        uint8_t check[6]{};
        if (!parse_mac_address(line, check)) return {};
        for (char& ch : line) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
        return line;
    };
    if (!active_if.empty()) {
        mac_out = read_sys_mac(active_if);
    }
    if (mac_out.empty()) {
        for (auto* p = ifa; p != nullptr; p = p->ifa_next) {
            if (!p->ifa_name) continue;
            if ((p->ifa_flags & IFF_LOOPBACK) != 0) continue;
            mac_out = read_sys_mac(p->ifa_name);
            if (!mac_out.empty()) break;
        }
    }
#endif
    ::freeifaddrs(ifa);
    return mac_out;
#endif
}

bool send_wake_on_lan(const std::string& mac_str) {
    uint8_t mac[6]{};
    if (!parse_mac_address(mac_str, mac)) return false;

    uint8_t pkt[102]{};
    std::memset(pkt, 0xFF, 6);
    for (int i = 0; i < 16; ++i) {
        std::memcpy(pkt + 6 + i * 6, mac, 6);
    }

    UdpSocket sock;
    if (!sock.bind_any(0, true, true)) return false;

    bool sent_any = false;
    std::unordered_set<std::string> targets{"255.255.255.255"};
    for (const auto& b : get_local_broadcast_ips()) {
        targets.insert(b);
    }
    for (const auto& ip : targets) {
        for (uint16_t port : {uint16_t{9}, uint16_t{7}}) {
            Endpoint ep = UdpSocket::resolve(ip, port);
            if (sock.send_to(pkt, sizeof(pkt), ep)) {
                sent_any = true;
            }
        }
    }
    return sent_any;
}

} // namespace novadesk
