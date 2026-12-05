#include "net_socket.hpp"

#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netdb.h>
#include <netinet/ip.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#include <unordered_set>

namespace novadesk {

namespace {

inline int send_flags_no_sigpipe() {
#ifdef MSG_NOSIGNAL
    return MSG_NOSIGNAL;
#else
    return 0;
#endif
}

inline void apply_nosigpipe(int fd) {
#ifdef SO_NOSIGPIPE
    int one = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#else
    (void)fd;
#endif
}

} // namespace

std::string Endpoint::ip_string() const {
    if (!valid) return {};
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

TcpSocket::TcpSocket(TcpSocket&& other) noexcept : fd_(other.fd_.exchange(-1)) {}

TcpSocket& TcpSocket::operator=(TcpSocket&& other) noexcept {
    if (this != &other) {
        close();
        fd_.store(other.fd_.exchange(-1));
    }
    return *this;
}

void TcpSocket::close() {
    int fd = fd_.exchange(-1);
    if (fd >= 0) {
        ::shutdown(fd, SHUT_RDWR);
        ::close(fd);
    }
}

void TcpSocket::configure_low_latency() {
    int fd = fd_.load();
    if (fd < 0) return;
    int one = 1;
    ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    int tos = IPTOS_LOWDELAY;
    ::setsockopt(fd, IPPROTO_IP, IP_TOS, &tos, sizeof(tos));
    apply_nosigpipe(fd);
}

TcpSocket TcpSocket::connect_to(const std::string& host, uint16_t port, int timeout_ms) {
    struct addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo* res = nullptr;
    std::string port_str = std::to_string(port);
    if (::getaddrinfo(host.c_str(), port_str.c_str(), &hints, &res) != 0 || !res) {
        return {};
    }

    int fd = ::socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (fd < 0) {
        ::freeaddrinfo(res);
        return {};
    }

    int flags = ::fcntl(fd, F_GETFL, 0);
    ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);

    int rc = ::connect(fd, res->ai_addr, res->ai_addrlen);
    ::freeaddrinfo(res);

    if (rc < 0 && errno != EINPROGRESS) {
        ::close(fd);
        return {};
    }
    if (rc < 0) {
        struct pollfd pfd{fd, POLLOUT, 0};
        int prc = ::poll(&pfd, 1, timeout_ms);
        if (prc <= 0) {
            ::close(fd);
            return {};
        }
        int so_err = 0;
        socklen_t slen = sizeof(so_err);
        ::getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &slen);
        if (so_err != 0) {
            ::close(fd);
            return {};
        }
    }

    ::fcntl(fd, F_SETFL, flags); // Restore blocking mode
    TcpSocket sock(fd);
    sock.configure_low_latency();
    return sock;
}

bool TcpSocket::send_all(const uint8_t* data, size_t len) {
    int fd = fd_.load();
    if (fd < 0) return false;
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = ::send(fd, data + sent, len - sent, send_flags_no_sigpipe());
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        sent += static_cast<size_t>(n);
    }
    return true;
}

bool TcpSocket::recv_all(uint8_t* data, size_t len, int timeout_ms) {
    int fd = fd_.load();
    if (fd < 0) return false;
    size_t got = 0;
    while (got < len) {
        if (timeout_ms >= 0) {
            struct pollfd pfd{fd, POLLIN, 0};
            int prc = ::poll(&pfd, 1, timeout_ms);
            if (prc <= 0) return false;
        }
        ssize_t n = ::recv(fd, data + got, len - got, 0);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        got += static_cast<size_t>(n);
    }
    return true;
}

bool TcpSocket::poll_readable(int timeout_ms) {
    int fd = fd_.load();
    if (fd < 0) return false;
    struct pollfd pfd{fd, POLLIN, 0};
    int prc = ::poll(&pfd, 1, timeout_ms);
    return prc > 0 && (pfd.revents & (POLLIN | POLLERR | POLLHUP));
}

std::string TcpSocket::peer_ip() const {
    int fd = fd_.load();
    if (fd < 0) return {};
    sockaddr_in sa{};
    socklen_t len = sizeof(sa);
    if (::getpeername(fd, reinterpret_cast<sockaddr*>(&sa), &len) != 0) return {};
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
    close();
    fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd_ < 0) return false;

    int one = 1;
    ::setsockopt(fd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_port = htons(port);
    if (::inet_pton(AF_INET, bind_ip.c_str(), &sa.sin_addr) != 1) {
        sa.sin_addr.s_addr = INADDR_ANY;
    }

    if (::bind(fd_, reinterpret_cast<sockaddr*>(&sa), sizeof(sa)) != 0 ||
        ::listen(fd_, 8) != 0) {
        close();
        return false;
    }
    return true;
}

void TcpListener::close() {
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
}

TcpSocket TcpListener::accept_one(int timeout_ms) {
    if (fd_ < 0) return {};
    struct pollfd pfd{fd_, POLLIN, 0};
    int prc = ::poll(&pfd, 1, timeout_ms);
    if (prc <= 0) return {};
    sockaddr_in peer{};
    socklen_t len = sizeof(peer);
    int cfd = ::accept(fd_, reinterpret_cast<sockaddr*>(&peer), &len);
    if (cfd < 0) return {};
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
    close();
    int new_fd = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (new_fd < 0) return false;

    int one = 1;
    if (reuse_addr) {
        ::setsockopt(new_fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
#ifdef SO_REUSEPORT
        ::setsockopt(new_fd, SOL_SOCKET, SO_REUSEPORT, &one, sizeof(one));
#endif
    }
    if (enable_broadcast) {
        ::setsockopt(new_fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));
    }
    int tos = IPTOS_LOWDELAY;
    ::setsockopt(new_fd, IPPROTO_IP, IP_TOS, &tos, sizeof(tos));
    apply_nosigpipe(new_fd);

    sockaddr_in sa{};
    sa.sin_family = AF_INET;
    sa.sin_port = htons(port);
    sa.sin_addr.s_addr = INADDR_ANY;
    if (::bind(new_fd, reinterpret_cast<sockaddr*>(&sa), sizeof(sa)) != 0) {
        ::close(new_fd);
        return false;
    }
    fd_.store(new_fd);
    return true;
}

void UdpSocket::close() {
    int fd = fd_.exchange(-1);
    if (fd >= 0) {
        ::close(fd);
    }
}

uint16_t UdpSocket::local_port() const {
    int fd = fd_.load();
    if (fd < 0) return 0;
    sockaddr_in sa{};
    socklen_t len = sizeof(sa);
    if (::getsockname(fd, reinterpret_cast<sockaddr*>(&sa), &len) != 0) return 0;
    return ntohs(sa.sin_port);
}

void UdpSocket::configure_buffers(int sndbuf_bytes, int rcvbuf_bytes) {
    int fd = fd_.load();
    if (fd < 0) return;
    auto set_with_fallback = [fd](int opt, int requested) {
        const int candidates[] = {requested, 2 * 1024 * 1024, 1 * 1024 * 1024, 512 * 1024, 256 * 1024};
        for (int i = 0; i < 5; ++i) {
            int sz = candidates[i];
            if (sz <= 0 || (i > 0 && sz >= requested)) continue;
            if (::setsockopt(fd, SOL_SOCKET, opt, &sz, sizeof(sz)) == 0) return;
        }
    };
    set_with_fallback(SO_SNDBUF, sndbuf_bytes);
    set_with_fallback(SO_RCVBUF, rcvbuf_bytes);
}

Endpoint UdpSocket::resolve(const std::string& host, uint16_t port) {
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
    int fd = fd_.load();
    if (fd < 0 || !dst.valid) return false;
    ssize_t n = ::sendto(fd, data, len, send_flags_no_sigpipe(),
                         reinterpret_cast<const sockaddr*>(&dst.addr), sizeof(dst.addr));
    return n == static_cast<ssize_t>(len);
}

int UdpSocket::recv_from(uint8_t* buf, size_t max_len, Endpoint& src, int timeout_ms) {
    int fd = fd_.load();
    if (fd < 0) return -1;
    if (timeout_ms >= 0) {
        struct pollfd pfd{fd, POLLIN, 0};
        int prc = ::poll(&pfd, 1, timeout_ms);
        if (prc == 0) return 0;
        if (prc < 0) return -1;
    }
    socklen_t addrlen = sizeof(src.addr);
    ssize_t n = ::recvfrom(fd, buf, max_len, 0,
                           reinterpret_cast<sockaddr*>(&src.addr), &addrlen);
    if (n <= 0) return -1;
    src.valid = true;
    return static_cast<int>(n);
}

int UdpSocket::recv_from_nowait(uint8_t* buf, size_t max_len, Endpoint& src) {
    int fd = fd_.load();
    if (fd < 0) return -1;
    socklen_t addrlen = sizeof(src.addr);
    ssize_t n = ::recvfrom(fd, buf, max_len, MSG_DONTWAIT,
                           reinterpret_cast<sockaddr*>(&src.addr), &addrlen);
    if (n < 0) {
        if (errno == EAGAIN || errno == EWOULDBLOCK) return 0;
        return -1;
    }
    if (n == 0) return 0;
    src.valid = true;
    return static_cast<int>(n);
}

std::vector<std::string> get_local_lan_ips() {
    std::vector<std::string> ips;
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
    return ips;
}

std::vector<std::string> get_local_broadcast_ips() {
    std::vector<std::string> bcasts;
    std::unordered_set<std::string> seen;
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
    return bcasts;
}

std::string get_local_hostname() {
    char buf[256]{};
    if (::gethostname(buf, sizeof(buf) - 1) == 0) {
        return std::string(buf);
    }
    return "novadesk-host";
}

} // namespace novadesk
