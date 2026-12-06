#pragma once

#include "net_socket.hpp"
#include "protocol.hpp"

#include <atomic>
#include <chrono>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace novadesk {

struct DiscoveredHost {
    std::string ip;
    std::string hostname;
    std::string os_name;
    std::string encoder;
    std::string host_id;
    std::string mac_address;
    uint16_t tcp_port = kControlPort;
    uint16_t width = 0;
    uint16_t height = 0;
    double rtt_ms = 0.0;
    std::vector<double> rtt_history;
    std::chrono::steady_clock::time_point last_seen;
};

class DiscoveryBeacon {
public:
    DiscoveryBeacon() = default;
    ~DiscoveryBeacon();

    void start(uint16_t tcp_port,
               const std::string& os_name,
               const std::string& encoder,
               uint16_t width,
               uint16_t height,
               const std::string& host_id = "");
    void update_info(const std::string& encoder, uint16_t width, uint16_t height);
    void stop();

private:
    void run();
    std::vector<uint8_t> build_announce_packet(uint64_t echo_probe_ts_us = 0);

    std::atomic<bool> running_{false};
    std::atomic<uint64_t> last_probe_ts_us_{0};
    std::thread thread_;
    UdpSocket sock_;

    std::mutex mu_;
    uint16_t tcp_port_ = kControlPort;
    std::string hostname_;
    std::string os_name_;
    std::string encoder_;
    std::string host_id_;
    std::string mac_address_;
    uint16_t width_ = 0;
    uint16_t height_ = 0;
};

class DiscoveryScanner {
public:
    DiscoveryScanner() = default;
    ~DiscoveryScanner();

    void start(std::function<void(const std::vector<DiscoveredHost>&)> on_update = nullptr);
    void send_probe();
    void stop();
    std::vector<DiscoveredHost> hosts();

private:
    void run();

    std::atomic<bool> running_{false};
    std::atomic<uint64_t> last_probe_ts_us_{0};
    std::thread thread_;
    UdpSocket sock_;
    std::mutex mu_;
    std::unordered_map<std::string, DiscoveredHost> hosts_;
    std::function<void(const std::vector<DiscoveredHost>&)> on_update_;
};

} // namespace novadesk
