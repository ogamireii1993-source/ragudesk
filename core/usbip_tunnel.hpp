#pragma once

#include "net_socket.hpp"
#include "protocol.hpp"
#include "session.hpp"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace novadesk {

inline constexpr uint16_t kDefaultUsbIpPort = 3240;

// Portable encrypted USB/IP TCP proxy helper.
// Multiplexes arbitrary local TCP streams (default 127.0.0.1:3240 for usbipd / usbip-win2 /
// Linux vhci-hcd) over an existing encrypted SecureTcpChannel using:
//   USBIP_TUNNEL_OPEN  (0x50): [channel_id: u32][target_port: u16]
//   USBIP_TUNNEL_DATA  (0x51): [channel_id: u32][raw_bytes...]
//   USBIP_TUNNEL_CLOSE (0x52): [channel_id: u32][reason: u8]
class UsbIpTunnelBridge {
public:
    using SendFn = std::function<bool(TcpMsgType, const std::vector<uint8_t>&)>;

    UsbIpTunnelBridge() = default;
    ~UsbIpTunnelBridge();

    UsbIpTunnelBridge(const UsbIpTunnelBridge&) = delete;
    UsbIpTunnelBridge& operator=(const UsbIpTunnelBridge&) = delete;

    // Bind outbound encrypted message transport (thread-safe).
    void set_sender(SendFn send_fn);
    void attach_channel(SecureTcpChannel* channel);

    // Configure local target address for incoming USBIP_TUNNEL_OPEN requests (default 127.0.0.1:3240).
    void set_forward_target(const std::string& host, uint16_t default_port = kDefaultUsbIpPort);

    // Start a local TCP listener (default 127.0.0.1:3240) that accepts local USB/IP clients
    // and tunnels each connection to remote_target_port over the encrypted channel.
    // Pass local_listen_port = 0 to bind an ephemeral OS-assigned port (query via local_listen_port()).
    bool start_local_listener(uint16_t local_listen_port = kDefaultUsbIpPort,
                              uint16_t remote_target_port = kDefaultUsbIpPort,
                              const std::string& bind_ip = "127.0.0.1");
    void stop_local_listener();
    uint16_t local_listen_port() const;

    // Dispatch incoming encrypted frames from peer's tcp_rx_loop:
    void on_tunnel_open(const uint8_t* payload, size_t len);
    void on_tunnel_data(const uint8_t* payload, size_t len);
    void on_tunnel_close(const uint8_t* payload, size_t len);

    // Close all active channels and stop any local listener.
    void stop_all();

    size_t active_channel_count() const;

private:
    struct Channel {
        uint32_t id = 0;
        TcpSocket sock;
        std::atomic<bool> closed{false};
        std::thread rx_thread;
    };

    bool send_frame(TcpMsgType type, const std::vector<uint8_t>& payload);
    void send_close_frame(uint32_t channel_id, uint8_t reason);
    void accept_loop();
    void channel_rx_loop(std::shared_ptr<Channel> ch);
    void close_and_remove_channel(uint32_t channel_id, bool notify_peer, uint8_t reason);
    void reap_finished_channels();

    mutable std::mutex send_mu_;
    SendFn send_fn_;

    mutable std::mutex cfg_mu_;
    std::string forward_host_ = "127.0.0.1";
    uint16_t default_target_port_ = kDefaultUsbIpPort;

    std::atomic<bool> listen_running_{false};
    TcpListener listener_;
    std::atomic<uint16_t> bound_listen_port_{0};
    uint16_t remote_target_port_ = kDefaultUsbIpPort;
    std::thread accept_thread_;

    std::atomic<uint32_t> next_channel_id_{1};
    mutable std::mutex channels_mu_;
    std::unordered_map<uint32_t, std::shared_ptr<Channel>> channels_;
    std::vector<std::shared_ptr<Channel>> retired_;
};

} // namespace novadesk
