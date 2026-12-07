#pragma once

#include "net_socket.hpp"
#include "protocol.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace novadesk {

inline constexpr uint16_t kRelayTcpPort = 47998;
inline constexpr uint16_t kRelayUdpPort = 47999;
inline constexpr uint32_t kRelayTcpMagic = 0x5244524Cu; // "RDRL"
inline constexpr uint32_t kRelayUdpMagic = 0x52445552u; // "RDUR"
inline constexpr uint32_t kPunchMagic    = 0x5244504Eu; // "RDPN"

enum class RelayMsgType : uint8_t {
    HOST_REGISTER      = 0x01,
    HOST_REGISTER_ACK  = 0x02,
    HOST_HEARTBEAT     = 0x03,
    HOST_HEARTBEAT_ACK = 0x04,
    RELAY_INFO_REQ     = 0x05,
    RELAY_INFO_RESP    = 0x06,

    CLIENT_LOOKUP      = 0x10,
    CLIENT_LOOKUP_RESP = 0x11,
    PUNCH_NOTIFY       = 0x12,

    TCP_BRIDGE_HOST    = 0x20,
    TCP_BRIDGE_CLIENT  = 0x21,
    TCP_BRIDGE_READY   = 0x22,
};

std::string normalize_remote_id(const std::string& raw);
bool parse_host_port(const std::string& spec,
                     uint16_t default_port,
                     std::string& out_host,
                     uint16_t& out_port);

bool send_relay_frame(TcpSocket& sock, RelayMsgType type, const std::vector<uint8_t>& payload = {});
bool recv_relay_frame(TcpSocket& sock,
                      RelayMsgType& out_type,
                      std::vector<uint8_t>& out_payload,
                      int timeout_ms = 5000);

// 12-byte blind UDP relay envelope: [kRelayUdpMagic:4 LE][bridge_token:8 LE][opaque inner payload...]
std::vector<uint8_t> pack_relay_udp(uint64_t bridge_token, const uint8_t* inner, size_t inner_len);
bool unpack_relay_udp(const uint8_t* datagram,
                      size_t len,
                      uint64_t& out_bridge_token,
                      const uint8_t*& out_inner,
                      size_t& out_inner_len);

class RelayServer {
public:
    struct Options {
        uint16_t tcp_port = kRelayTcpPort;
        uint16_t udp_port = kRelayUdpPort;
        std::string bind_ip = "0.0.0.0";
        std::string auth_token;
        size_t max_hosts = 1024;
        bool verbose = false;
    };

    struct Stats {
        size_t registered_hosts = 0;
        uint64_t lookups = 0;
        uint64_t tcp_bridges = 0;
        uint64_t udp_packets_relayed = 0;
        uint64_t stun_responses = 0;
    };

    RelayServer() = default;
    ~RelayServer();

    RelayServer(const RelayServer&) = delete;
    RelayServer& operator=(const RelayServer&) = delete;

    bool start(const Options& opts);
    void stop();
    bool is_running() const { return running_.load(std::memory_order_relaxed); }
    uint16_t tcp_port() const { return tcp_port_; }
    uint16_t udp_port() const { return udp_port_; }
    Stats stats() const;

private:
    struct RegisteredHost {
        std::string norm_id;
        std::string lan_ip;
        std::string pub_ip;
        uint16_t host_tcp_port = kControlPort;
        uint16_t host_udp_port = kMediaPort;
        uint16_t host_lan_udp_port = kMediaPort;
        std::shared_ptr<TcpSocket> ctrl_sock;
        std::shared_ptr<std::mutex> write_mu;
        std::chrono::steady_clock::time_point last_seen;
    };

    struct PendingBridge {
        std::shared_ptr<TcpSocket> host_sock;
        std::shared_ptr<TcpSocket> client_sock;
        std::chrono::steady_clock::time_point created;
    };

    struct UdpPeerPair {
        Endpoint a{};
        Endpoint b{};
        std::chrono::steady_clock::time_point last_seen;
    };

    void tcp_accept_loop();
    void udp_relay_loop();
    void handle_tcp_connection(std::shared_ptr<TcpSocket> sock);
    void run_host_control(const std::string& norm_id, std::shared_ptr<TcpSocket> sock);
    void handle_bridge_join(RelayMsgType role, uint64_t token, std::shared_ptr<TcpSocket> sock);
    void run_tcp_bridge(std::shared_ptr<TcpSocket> host_sock, std::shared_ptr<TcpSocket> client_sock);
    void track_socket(const std::shared_ptr<TcpSocket>& sock);
    void untrack_socket(const std::shared_ptr<TcpSocket>& sock);
    void spawn_worker(std::function<void()> fn);
    void reap_finished_workers();

    Options opts_{};
    std::atomic<bool> running_{false};
    TcpListener listener_;
    UdpSocket udp_sock_;
    uint16_t tcp_port_ = 0;
    uint16_t udp_port_ = 0;

    std::thread accept_thread_;
    std::thread udp_thread_;

    mutable std::mutex hosts_mu_;
    std::unordered_map<std::string, RegisteredHost> hosts_;

    std::mutex bridges_mu_;
    std::unordered_map<uint64_t, PendingBridge> pending_bridges_;

    std::mutex udp_peers_mu_;
    std::unordered_map<uint64_t, UdpPeerPair> udp_peers_;

    std::mutex socks_mu_;
    std::vector<std::shared_ptr<TcpSocket>> active_socks_;

    std::mutex workers_mu_;
    struct WorkerEntry {
        std::shared_ptr<std::atomic<bool>> done;
        std::thread th;
    };
    std::vector<WorkerEntry> workers_;

    std::atomic<uint64_t> lookups_{0};
    std::atomic<uint64_t> tcp_bridges_{0};
    std::atomic<uint64_t> udp_packets_{0};
    std::atomic<uint64_t> stun_responses_{0};
};

struct RelayConnectResult {
    bool ok = false;
    std::string error;
    TcpSocket tcp_sock;
    Endpoint udp_ep{};
    uint64_t bridge_token = 0;
    bool udp_is_relayed = false;
};

RelayConnectResult relay_connect_client(const std::string& relay_host,
                                        uint16_t relay_tcp_port,
                                        const std::string& remote_id,
                                        const std::string& auth_token,
                                        UdpSocket& client_udp_sock,
                                        int timeout_ms = 5000,
                                        bool force_relay = false);

} // namespace novadesk
