#include "discovery.hpp"

#include <algorithm>
#include <cstring>
#include <unordered_set>

namespace novadesk {

namespace {
constexpr uint8_t kDiscProbe = 1;
constexpr uint8_t kDiscAnnounce = 2;
constexpr uint32_t kDiscMagic = 0x4444564E; // "NVDD"

uint64_t disc_now_us() {
    auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(now).count());
}
} // namespace

DiscoveryBeacon::~DiscoveryBeacon() {
    stop();
}

void DiscoveryBeacon::start(uint16_t tcp_port,
                            const std::string& os_name,
                            const std::string& encoder,
                            uint16_t width,
                            uint16_t height,
                            const std::string& host_id) {
    stop();
    {
        std::lock_guard<std::mutex> lk(mu_);
        tcp_port_ = tcp_port;
        hostname_ = get_local_hostname();
        os_name_ = os_name;
        encoder_ = encoder;
        host_id_ = host_id;
        mac_address_ = get_local_primary_mac();
        width_ = width;
        height_ = height;
    }
    if (!sock_.bind_any(kDiscoveryPort, true, true)) {
        // Fallback: ephemeral port still allows periodic broadcast
        sock_.bind_any(0, true, true);
    }
    running_ = true;
    thread_ = std::thread(&DiscoveryBeacon::run, this);
}

void DiscoveryBeacon::update_info(const std::string& encoder, uint16_t width, uint16_t height) {
    std::lock_guard<std::mutex> lk(mu_);
    encoder_ = encoder;
    width_ = width;
    height_ = height;
}

void DiscoveryBeacon::stop() {
    running_ = false;
    sock_.close();
    if (thread_.joinable()) thread_.join();
}

std::vector<uint8_t> DiscoveryBeacon::build_announce_packet(uint64_t echo_probe_ts_us) {
    std::lock_guard<std::mutex> lk(mu_);
    ByteWriter w;
    w.write_u32(kDiscMagic);
    w.write_u8(kDiscAnnounce);
    w.write_u16(tcp_port_);
    w.write_u16(width_);
    w.write_u16(height_);
    w.write_str16(hostname_);
    w.write_str16(os_name_);
    w.write_str16(encoder_);
    w.write_str16(host_id_);
    w.write_str16(mac_address_);
    w.write_u64(echo_probe_ts_us);
    return std::move(w.data());
}

void DiscoveryBeacon::run() {
    Endpoint bcast = UdpSocket::resolve("255.255.255.255", kDiscoveryPort);
    auto last_bcast = std::chrono::steady_clock::now() - std::chrono::seconds(5);
    uint8_t buf[1024];

    while (running_) {
        auto now = std::chrono::steady_clock::now();
        if (now - last_bcast >= std::chrono::seconds(2)) {
            auto pkt = build_announce_packet();
            sock_.send_to(pkt.data(), pkt.size(), bcast);
            std::unordered_set<std::string> sent_ips{"255.255.255.255"};
            for (const auto& ip : get_local_broadcast_ips()) {
                if (sent_ips.insert(ip).second) {
                    Endpoint ep = UdpSocket::resolve(ip, kDiscoveryPort);
                    sock_.send_to(pkt.data(), pkt.size(), ep);
                }
            }
            last_bcast = now;
        }

        Endpoint src;
        int n = sock_.recv_from(buf, sizeof(buf), src, 250);
        if (n >= 5) {
            ByteReader r(buf, static_cast<size_t>(n));
            uint32_t magic = r.read_u32();
            uint8_t kind = r.read_u8();
            if (r.ok() && magic == kDiscMagic && kind == kDiscProbe) {
                uint64_t probe_ts_us = (r.remaining() >= 8) ? r.read_u64() : 0;
                auto pkt = build_announce_packet(probe_ts_us);
                sock_.send_to(pkt.data(), pkt.size(), src);
            }
        }
    }
}

// ============================================================================
// DiscoveryScanner
// ============================================================================
DiscoveryScanner::~DiscoveryScanner() {
    stop();
}

void DiscoveryScanner::start(std::function<void(const std::vector<DiscoveredHost>&)> on_update) {
    stop();
    on_update_ = std::move(on_update);
    // Listen on ephemeral port + optionally bind discovery port if free
    sock_.bind_any(0, true, true);
    running_ = true;
    thread_ = std::thread(&DiscoveryScanner::run, this);
    send_probe();
}

void DiscoveryScanner::send_probe() {
    if (!sock_.valid()) return;
    uint64_t now_us = disc_now_us();
    last_probe_ts_us_.store(now_us, std::memory_order_relaxed);
    ByteWriter w;
    w.write_u32(kDiscMagic);
    w.write_u8(kDiscProbe);
    w.write_u64(now_us);
    Endpoint bcast = UdpSocket::resolve("255.255.255.255", kDiscoveryPort);
    sock_.send_to(w.data().data(), w.data().size(), bcast);
    std::unordered_set<std::string> sent_ips{"255.255.255.255"};
    for (const auto& ip : get_local_broadcast_ips()) {
        if (sent_ips.insert(ip).second) {
            Endpoint ep = UdpSocket::resolve(ip, kDiscoveryPort);
            sock_.send_to(w.data().data(), w.data().size(), ep);
        }
    }
    // Also probe localhost for single-machine testing
    Endpoint local = UdpSocket::resolve("127.0.0.1", kDiscoveryPort);
    sock_.send_to(w.data().data(), w.data().size(), local);
}

void DiscoveryScanner::stop() {
    running_ = false;
    sock_.close();
    if (thread_.joinable()) thread_.join();
}

std::vector<DiscoveredHost> DiscoveryScanner::hosts() {
    std::lock_guard<std::mutex> lk(mu_);
    std::vector<DiscoveredHost> out;
    out.reserve(hosts_.size());
    for (const auto& kv : hosts_) out.push_back(kv.second);
    return out;
}

void DiscoveryScanner::run() {
    // Also listen on a passive socket on kDiscoveryPort if available so broadcasts arrive directly
    UdpSocket passive;
    bool has_passive = passive.bind_any(kDiscoveryPort, true, true);
    uint8_t buf[1500];
    auto last_probe = std::chrono::steady_clock::now();

    auto parse_packet = [&](const uint8_t* data, int n, const Endpoint& src, bool from_probe_sock) {
        if (n < 11) return false;
        ByteReader r(data, static_cast<size_t>(n));
        uint32_t magic = r.read_u32();
        uint8_t kind = r.read_u8();
        if (!r.ok() || magic != kDiscMagic || kind != kDiscAnnounce) return false;
        DiscoveredHost h;
        h.ip = src.ip_string();
        h.tcp_port = r.read_u16();
        h.width = r.read_u16();
        h.height = r.read_u16();
        h.hostname = r.read_str16();
        h.os_name = r.read_str16();
        h.encoder = r.read_str16();
        if (r.remaining() >= 2) {
            h.host_id = r.read_str16();
        }
        if (r.remaining() >= 2) {
            h.mac_address = r.read_str16();
        }
        uint64_t echo_ts_us = (r.remaining() >= 8) ? r.read_u64() : 0;
        h.last_seen = std::chrono::steady_clock::now();
        if (!r.ok()) return false;

        uint64_t now_us = disc_now_us();
        double sample_ms = 0.0;
        if (echo_ts_us > 0 && now_us > echo_ts_us && (now_us - echo_ts_us) < 2000000ULL) {
            sample_ms = std::max(0.1, static_cast<double>(now_us - echo_ts_us) / 1000.0);
        } else if (from_probe_sock) {
            uint64_t probe_ts = last_probe_ts_us_.load(std::memory_order_relaxed);
            if (probe_ts > 0 && now_us > probe_ts && (now_us - probe_ts) < 500000ULL) {
                sample_ms = std::max(0.1, static_cast<double>(now_us - probe_ts) / 1000.0);
            }
        }

        std::string key = h.ip + ":" + std::to_string(h.tcp_port);
        std::lock_guard<std::mutex> lk(mu_);
        auto it = hosts_.find(key);
        if (it != hosts_.end()) {
            h.rtt_history = std::move(it->second.rtt_history);
            if (sample_ms <= 0.0) {
                h.rtt_ms = it->second.rtt_ms;
            }
        }
        if (sample_ms > 0.0) {
            h.rtt_ms = sample_ms;
            h.rtt_history.push_back(sample_ms);
            if (h.rtt_history.size() > 12) {
                h.rtt_history.erase(h.rtt_history.begin(),
                                    h.rtt_history.begin() + static_cast<std::ptrdiff_t>(h.rtt_history.size() - 12));
            }
        }
        hosts_[key] = std::move(h);
        return true;
    };

    while (running_) {
        auto now = std::chrono::steady_clock::now();
        if (now - last_probe >= std::chrono::seconds(3)) {
            send_probe();
            last_probe = now;
        }

        bool changed = false;
        Endpoint src;
        int n = sock_.recv_from(buf, sizeof(buf), src, 120);
        if (n > 0 && parse_packet(buf, n, src, true)) changed = true;

        if (has_passive) {
            int n2 = passive.recv_from(buf, sizeof(buf), src, 50);
            if (n2 > 0 && parse_packet(buf, n2, src, false)) changed = true;
        }

        {
            std::lock_guard<std::mutex> lk(mu_);
            for (auto it = hosts_.begin(); it != hosts_.end();) {
                if (now - it->second.last_seen > std::chrono::seconds(9)) {
                    it = hosts_.erase(it);
                    changed = true;
                } else {
                    ++it;
                }
            }
        }

        if (changed && on_update_) {
            on_update_(hosts());
        }
    }
    passive.close();
}

} // namespace novadesk
