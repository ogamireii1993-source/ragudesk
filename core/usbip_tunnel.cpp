#include "usbip_tunnel.hpp"

namespace novadesk {

namespace {

constexpr size_t kTunnelChunkBytes = 32768;

} // namespace

UsbIpTunnelBridge::~UsbIpTunnelBridge() {
    stop_all();
}

void UsbIpTunnelBridge::set_sender(SendFn send_fn) {
    std::lock_guard<std::mutex> lk(send_mu_);
    send_fn_ = std::move(send_fn);
}

void UsbIpTunnelBridge::attach_channel(SecureTcpChannel* channel) {
    if (!channel) {
        set_sender(nullptr);
        return;
    }
    set_sender([channel](TcpMsgType type, const std::vector<uint8_t>& payload) -> bool {
        return channel->send_msg(type, payload);
    });
}

void UsbIpTunnelBridge::set_forward_target(const std::string& host, uint16_t default_port) {
    std::lock_guard<std::mutex> lk(cfg_mu_);
    forward_host_ = host.empty() ? "127.0.0.1" : host;
    default_target_port_ = (default_port == 0) ? kDefaultUsbIpPort : default_port;
}

bool UsbIpTunnelBridge::send_frame(TcpMsgType type, const std::vector<uint8_t>& payload) {
    SendFn fn;
    {
        std::lock_guard<std::mutex> lk(send_mu_);
        fn = send_fn_;
    }
    if (!fn) return false;
    return fn(type, payload);
}

void UsbIpTunnelBridge::send_close_frame(uint32_t channel_id, uint8_t reason) {
    ByteWriter w(8);
    w.write_u32(channel_id);
    w.write_u8(reason);
    send_frame(TcpMsgType::USBIP_TUNNEL_CLOSE, w.data());
}

bool UsbIpTunnelBridge::start_local_listener(uint16_t local_listen_port,
                                             uint16_t remote_target_port,
                                             const std::string& bind_ip) {
    stop_local_listener();

    const std::string effective_bind = bind_ip.empty() ? "127.0.0.1" : bind_ip;
    if (!listener_.listen_on(local_listen_port, effective_bind)) {
        return false;
    }

    uint16_t bound_port = listener_.local_port();
    if (bound_port == 0) {
        listener_.close();
        return false;
    }

    bound_listen_port_.store(bound_port);
    remote_target_port_ = (remote_target_port == 0) ? kDefaultUsbIpPort : remote_target_port;
    listen_running_.store(true);
    accept_thread_ = std::thread(&UsbIpTunnelBridge::accept_loop, this);
    return true;
}

void UsbIpTunnelBridge::stop_local_listener() {
    listen_running_.store(false);
    listener_.close();
    bound_listen_port_.store(0);
    if (accept_thread_.joinable()) {
        accept_thread_.join();
    }
}

uint16_t UsbIpTunnelBridge::local_listen_port() const {
    return bound_listen_port_.load();
}

void UsbIpTunnelBridge::accept_loop() {
    while (listen_running_.load() && listener_.valid()) {
        TcpSocket sock = listener_.accept_one(100);
        if (!sock.valid()) continue;

        reap_finished_channels();

        uint32_t cid = next_channel_id_.fetch_add(1, std::memory_order_relaxed);
        auto ch = std::make_shared<Channel>();
        ch->id = cid;
        ch->sock = std::move(sock);

        ByteWriter ow(8);
        ow.write_u32(cid);
        ow.write_u16(remote_target_port_);
        if (!send_frame(TcpMsgType::USBIP_TUNNEL_OPEN, ow.data())) {
            ch->sock.close();
            continue;
        }

        {
            std::lock_guard<std::mutex> lk(channels_mu_);
            channels_[cid] = ch;
            ch->rx_thread = std::thread(&UsbIpTunnelBridge::channel_rx_loop, this, ch);
        }
    }
}

void UsbIpTunnelBridge::on_tunnel_open(const uint8_t* payload, size_t len) {
    if (!payload || len < 6) return;
    ByteReader r(payload, len);
    uint32_t cid = r.read_u32();
    uint16_t target_port = r.read_u16();
    if (!r.ok()) return;

    reap_finished_channels();

    std::string host;
    uint16_t def_port = kDefaultUsbIpPort;
    {
        std::lock_guard<std::mutex> lk(cfg_mu_);
        host = forward_host_;
        def_port = default_target_port_;
    }
    if (target_port == 0) target_port = def_port;

    TcpSocket sock = TcpSocket::connect_to(host, target_port, 500);
    if (!sock.valid()) {
        send_close_frame(cid, 1);
        return;
    }

    auto ch = std::make_shared<Channel>();
    ch->id = cid;
    ch->sock = std::move(sock);

    std::shared_ptr<Channel> existing;
    {
        std::lock_guard<std::mutex> lk(channels_mu_);
        auto it = channels_.find(cid);
        if (it != channels_.end()) {
            existing = it->second;
            existing->closed.store(true);
            existing->sock.close();
            retired_.push_back(existing);
            channels_.erase(it);
        }
        channels_[cid] = ch;
        ch->rx_thread = std::thread(&UsbIpTunnelBridge::channel_rx_loop, this, ch);
    }
}

void UsbIpTunnelBridge::on_tunnel_data(const uint8_t* payload, size_t len) {
    if (!payload || len < 4) return;
    ByteReader r(payload, len);
    uint32_t cid = r.read_u32();
    if (!r.ok()) return;

    std::shared_ptr<Channel> ch;
    {
        std::lock_guard<std::mutex> lk(channels_mu_);
        auto it = channels_.find(cid);
        if (it != channels_.end()) {
            ch = it->second;
        }
    }
    if (!ch || ch->closed.load()) return;

    size_t data_len = r.remaining();
    if (data_len == 0) return;

    if (!ch->sock.send_all(r.ptr(), data_len)) {
        close_and_remove_channel(cid, true, 2);
    }
}

void UsbIpTunnelBridge::on_tunnel_close(const uint8_t* payload, size_t len) {
    if (!payload || len < 4) return;
    ByteReader r(payload, len);
    uint32_t cid = r.read_u32();
    if (!r.ok()) return;
    close_and_remove_channel(cid, false, 0);
}

void UsbIpTunnelBridge::channel_rx_loop(std::shared_ptr<Channel> ch) {
    std::vector<uint8_t> buf(kTunnelChunkBytes);
    bool notify_peer = false;
    uint8_t close_reason = 0;

    while (!ch->closed.load() && ch->sock.valid()) {
        int n = ch->sock.recv_some(buf.data(), buf.size(), 100);
        if (n == 0) continue;
        if (n < 0) {
            notify_peer = true;
            close_reason = 0;
            break;
        }

        ByteWriter dw(4 + static_cast<size_t>(n));
        dw.write_u32(ch->id);
        dw.write_bytes(buf.data(), static_cast<size_t>(n));
        if (!send_frame(TcpMsgType::USBIP_TUNNEL_DATA, dw.data())) {
            break;
        }
    }

    bool was_closed = ch->closed.exchange(true);
    ch->sock.close();
    if (!was_closed) {
        {
            std::lock_guard<std::mutex> lk(channels_mu_);
            auto it = channels_.find(ch->id);
            if (it != channels_.end() && it->second == ch) {
                retired_.push_back(ch);
                channels_.erase(it);
            }
        }
        if (notify_peer) {
            send_close_frame(ch->id, close_reason);
        }
    }
}

void UsbIpTunnelBridge::close_and_remove_channel(uint32_t channel_id, bool notify_peer, uint8_t reason) {
    std::shared_ptr<Channel> ch;
    {
        std::lock_guard<std::mutex> lk(channels_mu_);
        auto it = channels_.find(channel_id);
        if (it != channels_.end()) {
            ch = it->second;
            channels_.erase(it);
            retired_.push_back(ch);
        }
    }
    if (ch) {
        bool was_closed = ch->closed.exchange(true);
        ch->sock.close();
        if (!was_closed && notify_peer) {
            send_close_frame(channel_id, reason);
        }
    }
}

void UsbIpTunnelBridge::reap_finished_channels() {
    std::vector<std::shared_ptr<Channel>> to_join;
    {
        std::lock_guard<std::mutex> lk(channels_mu_);
        for (auto it = retired_.begin(); it != retired_.end();) {
            if ((*it)->closed.load() &&
                (*it)->rx_thread.get_id() != std::this_thread::get_id()) {
                to_join.push_back(*it);
                it = retired_.erase(it);
            } else {
                ++it;
            }
        }
    }
    for (auto& ch : to_join) {
        if (ch->rx_thread.joinable()) {
            ch->rx_thread.join();
        }
    }
}

void UsbIpTunnelBridge::stop_all() {
    stop_local_listener();

    std::vector<std::shared_ptr<Channel>> all;
    {
        std::lock_guard<std::mutex> lk(channels_mu_);
        for (auto& kv : channels_) {
            kv.second->closed.store(true);
            kv.second->sock.close();
            all.push_back(kv.second);
        }
        channels_.clear();
        for (auto& ch : retired_) {
            ch->closed.store(true);
            ch->sock.close();
            all.push_back(ch);
        }
        retired_.clear();
    }

    for (auto& ch : all) {
        if (ch->rx_thread.joinable() &&
            ch->rx_thread.get_id() != std::this_thread::get_id()) {
            ch->rx_thread.join();
        }
    }
}

size_t UsbIpTunnelBridge::active_channel_count() const {
    std::lock_guard<std::mutex> lk(channels_mu_);
    return channels_.size();
}

} // namespace novadesk
