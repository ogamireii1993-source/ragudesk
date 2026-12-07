#include "relay.hpp"

#include "crypto.hpp"
#include "stun.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <iostream>

namespace novadesk {

std::string normalize_remote_id(const std::string& raw) {
    std::string alnum;
    alnum.reserve(raw.size());
    for (unsigned char c : raw) {
        if (std::isalnum(c)) {
            alnum.push_back(static_cast<char>(std::toupper(c)));
        }
    }
    if (alnum.size() > 2 && alnum[0] == 'R' && alnum[1] == 'D') {
        alnum.erase(0, 2);
    }
    return alnum;
}

bool parse_host_port(const std::string& spec,
                     uint16_t default_port,
                     std::string& out_host,
                     uint16_t& out_port) {
    std::string s = spec;
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    if (s.empty()) {
        out_host.clear();
        out_port = default_port;
        return false;
    }

    size_t colon = s.rfind(':');
    if (colon != std::string::npos && s.find(':') == colon) {
        out_host = s.substr(0, colon);
        int p = std::atoi(s.substr(colon + 1).c_str());
        out_port = (p > 0 && p <= 65535) ? static_cast<uint16_t>(p) : default_port;
    } else {
        out_host = s;
        out_port = default_port;
    }
    return !out_host.empty();
}

bool send_relay_frame(TcpSocket& sock, RelayMsgType type, const std::vector<uint8_t>& payload) {
    if (!sock.valid() || payload.size() > 4096) return false;
    ByteWriter w(9 + payload.size());
    w.write_u32(kRelayTcpMagic);
    w.write_u32(static_cast<uint32_t>(payload.size()));
    w.write_u8(static_cast<uint8_t>(type));
    if (!payload.empty()) w.write_bytes(payload.data(), payload.size());
    return sock.send_all(w.data().data(), w.data().size());
}

bool recv_relay_frame(TcpSocket& sock,
                      RelayMsgType& out_type,
                      std::vector<uint8_t>& out_payload,
                      int timeout_ms) {
    uint8_t hdr[9]{};
    if (!sock.recv_all(hdr, sizeof(hdr), timeout_ms)) return false;
    ByteReader hr(hdr, sizeof(hdr));
    uint32_t magic = hr.read_u32();
    uint32_t len = hr.read_u32();
    out_type = static_cast<RelayMsgType>(hr.read_u8());
    if (magic != kRelayTcpMagic || len > 4096) return false;
    out_payload.resize(len);
    if (len > 0 && !sock.recv_all(out_payload.data(), len, timeout_ms)) {
        out_payload.clear();
        return false;
    }
    return true;
}

std::vector<uint8_t> pack_relay_udp(uint64_t bridge_token, const uint8_t* inner, size_t inner_len) {
    ByteWriter w(12 + inner_len);
    w.write_u32(kRelayUdpMagic);
    w.write_u64(bridge_token);
    if (inner && inner_len > 0) w.write_bytes(inner, inner_len);
    return w.data();
}

bool unpack_relay_udp(const uint8_t* datagram,
                      size_t len,
                      uint64_t& out_bridge_token,
                      const uint8_t*& out_inner,
                      size_t& out_inner_len) {
    if (!datagram || len < 12) return false;
    ByteReader r(datagram, 12);
    uint32_t magic = r.read_u32();
    uint64_t tok = r.read_u64();
    if (magic != kRelayUdpMagic || tok == 0) return false;
    out_bridge_token = tok;
    out_inner = datagram + 12;
    out_inner_len = len - 12;
    return true;
}

// ============================================================================
// RelayServer
// ============================================================================
RelayServer::~RelayServer() {
    stop();
}

bool RelayServer::start(const Options& opts) {
    stop();
    opts_ = opts;
    lookups_.store(0, std::memory_order_relaxed);
    tcp_bridges_.store(0, std::memory_order_relaxed);
    udp_packets_.store(0, std::memory_order_relaxed);
    stun_responses_.store(0, std::memory_order_relaxed);

    if (!listener_.listen_on(opts.tcp_port, opts.bind_ip)) {
        return false;
    }
    if (!udp_sock_.bind_any(opts.udp_port, true, false)) {
        listener_.close();
        return false;
    }
    udp_sock_.configure_buffers(4 * 1024 * 1024, 4 * 1024 * 1024);
    tcp_port_ = listener_.local_port();
    udp_port_ = udp_sock_.local_port();

    running_.store(true, std::memory_order_release);
    accept_thread_ = std::thread(&RelayServer::tcp_accept_loop, this);
    udp_thread_ = std::thread(&RelayServer::udp_relay_loop, this);
    return true;
}

void RelayServer::stop() {
    running_.store(false, std::memory_order_release);
    listener_.close();
    udp_sock_.close();

    {
        std::lock_guard<std::mutex> lk(socks_mu_);
        for (auto& sp : active_socks_) {
            if (sp) sp->close();
        }
    }
    {
        std::lock_guard<std::mutex> lk(hosts_mu_);
        for (auto& kv : hosts_) {
            if (kv.second.ctrl_sock) kv.second.ctrl_sock->close();
        }
        hosts_.clear();
    }
    {
        std::lock_guard<std::mutex> lk(bridges_mu_);
        for (auto& kv : pending_bridges_) {
            if (kv.second.host_sock) kv.second.host_sock->close();
            if (kv.second.client_sock) kv.second.client_sock->close();
        }
        pending_bridges_.clear();
    }

    if (accept_thread_.joinable()) accept_thread_.join();
    if (udp_thread_.joinable()) udp_thread_.join();

    std::vector<WorkerEntry> to_join;
    {
        std::lock_guard<std::mutex> lk(workers_mu_);
        to_join = std::move(workers_);
        workers_.clear();
    }
    for (auto& w : to_join) {
        if (w.th.joinable()) w.th.join();
    }
    {
        std::lock_guard<std::mutex> lk(socks_mu_);
        active_socks_.clear();
    }
    {
        std::lock_guard<std::mutex> lk(udp_peers_mu_);
        udp_peers_.clear();
    }
}

RelayServer::Stats RelayServer::stats() const {
    Stats s;
    {
        std::lock_guard<std::mutex> lk(hosts_mu_);
        s.registered_hosts = hosts_.size();
    }
    s.lookups = lookups_.load(std::memory_order_relaxed);
    s.tcp_bridges = tcp_bridges_.load(std::memory_order_relaxed);
    s.udp_packets_relayed = udp_packets_.load(std::memory_order_relaxed);
    s.stun_responses = stun_responses_.load(std::memory_order_relaxed);
    return s;
}

void RelayServer::track_socket(const std::shared_ptr<TcpSocket>& sock) {
    if (!sock) return;
    std::lock_guard<std::mutex> lk(socks_mu_);
    active_socks_.push_back(sock);
}

void RelayServer::untrack_socket(const std::shared_ptr<TcpSocket>& sock) {
    std::lock_guard<std::mutex> lk(socks_mu_);
    active_socks_.erase(
        std::remove_if(active_socks_.begin(), active_socks_.end(),
                       [&](const std::shared_ptr<TcpSocket>& p) { return !p || p == sock; }),
        active_socks_.end());
}

void RelayServer::reap_finished_workers() {
    std::vector<WorkerEntry> finished;
    {
        std::lock_guard<std::mutex> lk(workers_mu_);
        auto it = workers_.begin();
        while (it != workers_.end()) {
            if (it->done && it->done->load(std::memory_order_acquire)) {
                finished.push_back(std::move(*it));
                it = workers_.erase(it);
            } else {
                ++it;
            }
        }
    }
    for (auto& w : finished) {
        if (w.th.joinable()) w.th.join();
    }
}

void RelayServer::spawn_worker(std::function<void()> fn) {
    reap_finished_workers();
    if (!running_.load(std::memory_order_acquire)) return;
    auto done = std::make_shared<std::atomic<bool>>(false);
    std::lock_guard<std::mutex> lk(workers_mu_);
    WorkerEntry entry;
    entry.done = done;
    entry.th = std::thread([f = std::move(fn), done]() {
        f();
        done->store(true, std::memory_order_release);
    });
    workers_.push_back(std::move(entry));
}

void RelayServer::tcp_accept_loop() {
    while (running_.load(std::memory_order_acquire)) {
        TcpSocket cli = listener_.accept_one(100);
        if (!cli.valid()) {
            // Sweep stale unmatched pending bridges (> 15s)
            auto now = std::chrono::steady_clock::now();
            std::lock_guard<std::mutex> blk(bridges_mu_);
            for (auto it = pending_bridges_.begin(); it != pending_bridges_.end();) {
                if (now - it->second.created > std::chrono::seconds(15)) {
                    if (it->second.host_sock) it->second.host_sock->close();
                    if (it->second.client_sock) it->second.client_sock->close();
                    it = pending_bridges_.erase(it);
                } else {
                    ++it;
                }
            }
            continue;
        }
        auto sp = std::make_shared<TcpSocket>(std::move(cli));
        track_socket(sp);
        spawn_worker([this, sp]() { handle_tcp_connection(sp); });
    }
}

void RelayServer::handle_tcp_connection(std::shared_ptr<TcpSocket> sock) {
    RelayMsgType mtype{};
    std::vector<uint8_t> pl;
    if (!recv_relay_frame(*sock, mtype, pl, 4000)) {
        sock->close();
        untrack_socket(sock);
        return;
    }

    if (mtype == RelayMsgType::RELAY_INFO_REQ) {
        ByteWriter info;
        info.write_u16(udp_port_);
        info.write_str16(sock->peer_ip());
        if (!send_relay_frame(*sock, RelayMsgType::RELAY_INFO_RESP, info.data())) {
            sock->close();
            untrack_socket(sock);
            return;
        }
        pl.clear();
        if (!recv_relay_frame(*sock, mtype, pl, 4000)) {
            sock->close();
            untrack_socket(sock);
            return;
        }
    }

    ByteReader r(pl);
    if (mtype == RelayMsgType::HOST_REGISTER) {
        std::string token = r.read_str16();
        std::string raw_id = r.read_str16();
        std::string lan_ip = r.read_str16();
        uint16_t host_tcp = r.read_u16();
        uint16_t host_udp = r.read_u16();
        std::string norm_id = normalize_remote_id(raw_id);

        if (!opts_.auth_token.empty() && token != opts_.auth_token) {
            ByteWriter ack;
            ack.write_u8(0);
            ack.write_str16("unauthorized relay token");
            send_relay_frame(*sock, RelayMsgType::HOST_REGISTER_ACK, ack.data());
            sock->close();
            untrack_socket(sock);
            return;
        }
        if (!r.ok() || norm_id.empty()) {
            ByteWriter ack;
            ack.write_u8(0);
            ack.write_str16("invalid remote_id");
            send_relay_frame(*sock, RelayMsgType::HOST_REGISTER_ACK, ack.data());
            sock->close();
            untrack_socket(sock);
            return;
        }

        std::string pub_ip = sock->peer_ip();
        {
            std::lock_guard<std::mutex> hlk(hosts_mu_);
            if (hosts_.size() >= opts_.max_hosts && hosts_.find(norm_id) == hosts_.end()) {
                ByteWriter ack;
                ack.write_u8(0);
                ack.write_str16("relay capacity reached");
                send_relay_frame(*sock, RelayMsgType::HOST_REGISTER_ACK, ack.data());
                sock->close();
                untrack_socket(sock);
                return;
            }
            auto prev_it = hosts_.find(norm_id);
            if (prev_it != hosts_.end() && prev_it->second.ctrl_sock && prev_it->second.ctrl_sock != sock) {
                prev_it->second.ctrl_sock->close();
            }
            RegisteredHost rh;
            rh.norm_id = norm_id;
            rh.lan_ip = lan_ip;
            rh.pub_ip = pub_ip;
            rh.host_tcp_port = host_tcp;
            rh.host_udp_port = host_udp;
            rh.host_lan_udp_port = host_udp;
            rh.ctrl_sock = sock;
            rh.write_mu = std::make_shared<std::mutex>();
            rh.last_seen = std::chrono::steady_clock::now();
            hosts_[norm_id] = std::move(rh);
        }

        ByteWriter ack;
        ack.write_u8(1);
        ack.write_str16(pub_ip);
        ack.write_u16(udp_port_);
        send_relay_frame(*sock, RelayMsgType::HOST_REGISTER_ACK, ack.data());

        if (opts_.verbose) {
            std::cout << "[RaguDesk-Relay] Registered host ID=" << norm_id
                      << " pub=" << pub_ip << " lan=" << lan_ip << "\n";
        }
        run_host_control(norm_id, sock);
        return;
    }

    if (mtype == RelayMsgType::CLIENT_LOOKUP) {
        std::string token = r.read_str16();
        std::string raw_id = r.read_str16();
        uint16_t cli_udp_port = r.read_u16();
        std::string cli_lan_ip;
        uint16_t cli_lan_udp_port = cli_udp_port;
        if (r.remaining() > 0) {
            cli_lan_ip = r.read_str16();
            cli_lan_udp_port = (r.remaining() >= 2) ? r.read_u16() : cli_udp_port;
        }
        std::string norm_id = normalize_remote_id(raw_id);
        std::string cli_pub_ip = sock->peer_ip();
        lookups_.fetch_add(1, std::memory_order_relaxed);

        if (!opts_.auth_token.empty() && token != opts_.auth_token) {
            ByteWriter resp;
            resp.write_u8(0);
            resp.write_str16("unauthorized relay token");
            send_relay_frame(*sock, RelayMsgType::CLIENT_LOOKUP_RESP, resp.data());
            sock->close();
            untrack_socket(sock);
            return;
        }

        std::shared_ptr<TcpSocket> host_ctrl;
        std::shared_ptr<std::mutex> host_wmu;
        std::string host_pub_ip, host_lan_ip;
        uint16_t host_tcp_port = 0, host_udp_port = 0, host_lan_udp_port = 0;
        {
            std::lock_guard<std::mutex> hlk(hosts_mu_);
            auto it = hosts_.find(norm_id);
            if (it != hosts_.end() && it->second.ctrl_sock && it->second.ctrl_sock->valid()) {
                host_ctrl = it->second.ctrl_sock;
                host_wmu = it->second.write_mu;
                host_pub_ip = it->second.pub_ip;
                host_lan_ip = it->second.lan_ip;
                host_tcp_port = it->second.host_tcp_port;
                host_udp_port = it->second.host_udp_port;
                host_lan_udp_port = it->second.host_lan_udp_port;
            }
        }

        if (!host_ctrl) {
            ByteWriter resp;
            resp.write_u8(0);
            resp.write_str16("host offline or unknown Remote ID");
            send_relay_frame(*sock, RelayMsgType::CLIENT_LOOKUP_RESP, resp.data());
            sock->close();
            untrack_socket(sock);
            return;
        }

        uint64_t bridge_token = 0;
        do {
            uint8_t raw8[8]{};
            csprng_bytes(raw8, sizeof(raw8));
            std::memcpy(&bridge_token, raw8, 8);
        } while (bridge_token == 0);

        ByteWriter notify;
        notify.write_u64(bridge_token);
        notify.write_str16(cli_pub_ip);
        notify.write_u16(cli_udp_port);
        notify.write_u16(udp_port_);
        notify.write_str16(cli_lan_ip);
        notify.write_u16(cli_lan_udp_port);
        {
            std::lock_guard<std::mutex> wlk(*host_wmu);
            send_relay_frame(*host_ctrl, RelayMsgType::PUNCH_NOTIFY, notify.data());
        }

        ByteWriter resp;
        resp.write_u8(1);
        resp.write_str16(host_pub_ip);
        resp.write_str16(host_lan_ip);
        resp.write_u16(host_tcp_port);
        resp.write_u16(host_udp_port);
        resp.write_u64(bridge_token);
        resp.write_u16(udp_port_);
        resp.write_u16(host_lan_udp_port);
        send_relay_frame(*sock, RelayMsgType::CLIENT_LOOKUP_RESP, resp.data());

        sock->close();
        untrack_socket(sock);
        return;
    }

    if (mtype == RelayMsgType::TCP_BRIDGE_HOST || mtype == RelayMsgType::TCP_BRIDGE_CLIENT) {
        uint64_t btok = r.read_u64();
        if (!r.ok() || btok == 0) {
            sock->close();
            untrack_socket(sock);
            return;
        }
        handle_bridge_join(mtype, btok, sock);
        return;
    }

    sock->close();
    untrack_socket(sock);
}

void RelayServer::run_host_control(const std::string& norm_id, std::shared_ptr<TcpSocket> sock) {
    while (running_.load(std::memory_order_acquire) && sock->valid()) {
        if (!sock->poll_readable(250)) continue;
        RelayMsgType mtype{};
        std::vector<uint8_t> pl;
        if (!recv_relay_frame(*sock, mtype, pl, 2000)) {
            break;
        }
        if (mtype == RelayMsgType::HOST_HEARTBEAT) {
            std::string mapped_ip;
            uint16_t mapped_port = 0;
            if (!pl.empty()) {
                ByteReader hr(pl);
                mapped_ip = hr.read_str16();
                mapped_port = hr.read_u16();
                if (!hr.ok()) {
                    mapped_ip.clear();
                    mapped_port = 0;
                }
            }
            std::shared_ptr<std::mutex> wmu;
            {
                std::lock_guard<std::mutex> hlk(hosts_mu_);
                auto it = hosts_.find(norm_id);
                if (it != hosts_.end() && it->second.ctrl_sock == sock) {
                    it->second.last_seen = std::chrono::steady_clock::now();
                    if (!mapped_ip.empty()) it->second.pub_ip = mapped_ip;
                    if (mapped_port > 0) it->second.host_udp_port = mapped_port;
                    wmu = it->second.write_mu;
                }
            }
            if (wmu) {
                std::lock_guard<std::mutex> wlk(*wmu);
                send_relay_frame(*sock, RelayMsgType::HOST_HEARTBEAT_ACK, {});
            }
        }
    }

    {
        std::lock_guard<std::mutex> hlk(hosts_mu_);
        auto it = hosts_.find(norm_id);
        if (it != hosts_.end() && it->second.ctrl_sock == sock) {
            hosts_.erase(it);
        }
    }
    sock->close();
    untrack_socket(sock);
}

void RelayServer::handle_bridge_join(RelayMsgType role, uint64_t token, std::shared_ptr<TcpSocket> sock) {
    std::shared_ptr<TcpSocket> host_s;
    std::shared_ptr<TcpSocket> cli_s;
    bool paired = false;
    {
        std::lock_guard<std::mutex> lk(bridges_mu_);
        auto& pb = pending_bridges_[token];
        if (pb.created.time_since_epoch().count() == 0) {
            pb.created = std::chrono::steady_clock::now();
        }
        if (role == RelayMsgType::TCP_BRIDGE_HOST) {
            pb.host_sock = sock;
        } else {
            pb.client_sock = sock;
        }
        if (pb.host_sock && pb.client_sock) {
            host_s = pb.host_sock;
            cli_s = pb.client_sock;
            pending_bridges_.erase(token);
            paired = true;
        }
    }

    if (paired) {
        if (!send_relay_frame(*host_s, RelayMsgType::TCP_BRIDGE_READY, {}) ||
            !send_relay_frame(*cli_s, RelayMsgType::TCP_BRIDGE_READY, {})) {
            host_s->close();
            cli_s->close();
            untrack_socket(host_s);
            untrack_socket(cli_s);
            return;
        }
        tcp_bridges_.fetch_add(1, std::memory_order_relaxed);
        run_tcp_bridge(host_s, cli_s);
    }
}

void RelayServer::run_tcp_bridge(std::shared_ptr<TcpSocket> host_sock,
                                 std::shared_ptr<TcpSocket> client_sock) {
    host_sock->configure_low_latency();
    client_sock->configure_low_latency();

    std::atomic<bool> alive{true};
    auto forward_dir = [&](std::shared_ptr<TcpSocket> src, std::shared_ptr<TcpSocket> dst) {
        uint8_t buf[16384];
        while (running_.load(std::memory_order_acquire) && alive.load(std::memory_order_acquire)) {
            int n = src->recv_some(buf, sizeof(buf), 100);
            if (n == 0) continue;
            if (n < 0) break;
            if (!dst->send_all(buf, static_cast<size_t>(n))) break;
        }
        alive.store(false, std::memory_order_release);
        src->close();
        dst->close();
    };

    std::thread rev([&]() { forward_dir(client_sock, host_sock); });
    forward_dir(host_sock, client_sock);
    if (rev.joinable()) rev.join();

    untrack_socket(host_sock);
    untrack_socket(client_sock);
}

void RelayServer::udp_relay_loop() {
    uint8_t buf[2048];
    auto last_gc = std::chrono::steady_clock::now();

    while (running_.load(std::memory_order_acquire)) {
        Endpoint src;
        int n = udp_sock_.recv_from(buf, sizeof(buf), src, 50);
        auto now = std::chrono::steady_clock::now();

        if (n >= 20) {
            std::array<uint8_t, 12> stun_txid{};
            if (parse_stun_binding_request(buf, static_cast<size_t>(n), stun_txid)) {
                auto sresp = build_stun_binding_response(stun_txid, src.ip_string(), src.port());
                udp_sock_.send_to(sresp.data(), sresp.size(), src);
                stun_responses_.fetch_add(1, std::memory_order_relaxed);
                continue;
            }
        }

        if (n >= 12) {
            uint64_t btok = 0;
            const uint8_t* inner = nullptr;
            size_t inner_len = 0;
            if (unpack_relay_udp(buf, static_cast<size_t>(n), btok, inner, inner_len)) {
                Endpoint peer_dst{};
                {
                    std::lock_guard<std::mutex> lk(udp_peers_mu_);
                    auto& pair = udp_peers_[btok];
                    pair.last_seen = now;
                    if (!pair.a.valid) {
                        pair.a = src;
                    } else if (pair.a.equals(src)) {
                        peer_dst = pair.b;
                    } else if (!pair.b.valid) {
                        pair.b = src;
                        peer_dst = pair.a;
                    } else if (pair.b.equals(src)) {
                        peer_dst = pair.a;
                    } else {
                        // Peer IP:port roamed; update slot b and forward to a
                        pair.b = src;
                        peer_dst = pair.a;
                    }
                }
                if (peer_dst.valid && inner_len > 0) {
                    udp_sock_.send_to(buf, static_cast<size_t>(n), peer_dst);
                    udp_packets_.fetch_add(1, std::memory_order_relaxed);
                }
            }
        }

        if (now - last_gc > std::chrono::seconds(10)) {
            last_gc = now;
            std::lock_guard<std::mutex> lk(udp_peers_mu_);
            for (auto it = udp_peers_.begin(); it != udp_peers_.end();) {
                if (now - it->second.last_seen > std::chrono::seconds(60)) {
                    it = udp_peers_.erase(it);
                } else {
                    ++it;
                }
            }
        }
    }
}

// ============================================================================
// Client WAN Relay Helper
// ============================================================================
RelayConnectResult relay_connect_client(const std::string& relay_host,
                                        uint16_t relay_tcp_port,
                                        const std::string& remote_id,
                                        const std::string& auth_token,
                                        UdpSocket& client_udp_sock,
                                        int timeout_ms,
                                        bool force_relay) {
    RelayConnectResult res;
    if (relay_host.empty() || remote_id.empty()) {
        res.error = "missing relay host or remote ID";
        return res;
    }

    TcpSocket lookup_sock = TcpSocket::connect_to(relay_host, relay_tcp_port, timeout_ms);
    if (!lookup_sock.valid()) {
        res.error = "failed to connect to relay server";
        return res;
    }

    uint16_t info_udp_port = 0;
    std::string cli_seen_ip;
    if (send_relay_frame(lookup_sock, RelayMsgType::RELAY_INFO_REQ, {})) {
        RelayMsgType itype{};
        std::vector<uint8_t> ipl;
        if (!recv_relay_frame(lookup_sock, itype, ipl, timeout_ms) ||
            itype != RelayMsgType::RELAY_INFO_RESP) {
            res.error = "relay info handshake timed out";
            return res;
        }
        ByteReader ir(ipl);
        info_udp_port = ir.read_u16();
        cli_seen_ip = ir.read_str16();
    }

    std::string cli_pub_ip;
    uint16_t cli_pub_port = 0;
    if (!force_relay && info_udp_port > 0) {
        stun_discover_public_endpoint(client_udp_sock, relay_host, info_udp_port,
                                      cli_pub_ip, cli_pub_port, 350);
    }

    auto lans = get_local_lan_ips();
    std::string local_lan_ip = lans.empty() ? std::string("127.0.0.1") : lans[0];
    uint16_t local_udp_port = client_udp_sock.local_port();

    ByteWriter lw;
    lw.write_str16(auth_token);
    lw.write_str16(normalize_remote_id(remote_id));
    lw.write_u16(cli_pub_port ? cli_pub_port : local_udp_port);
    lw.write_str16(local_lan_ip);
    lw.write_u16(local_udp_port);
    if (!send_relay_frame(lookup_sock, RelayMsgType::CLIENT_LOOKUP, lw.data())) {
        res.error = "failed to send relay lookup";
        return res;
    }

    RelayMsgType rtype{};
    std::vector<uint8_t> rpl;
    if (!recv_relay_frame(lookup_sock, rtype, rpl, timeout_ms) ||
        rtype != RelayMsgType::CLIENT_LOOKUP_RESP) {
        res.error = "relay lookup timed out";
        return res;
    }

    ByteReader rr(rpl);
    uint8_t found = rr.read_u8();
    if (found == 0) {
        res.error = rr.read_str16();
        if (res.error.empty()) res.error = "host not registered on relay";
        return res;
    }

    std::string host_pub_ip = rr.read_str16();
    std::string host_lan_ip = rr.read_str16();
    uint16_t host_tcp_port = rr.read_u16();
    uint16_t host_udp_port = rr.read_u16();
    uint64_t btok = rr.read_u64();
    uint16_t relay_udp_port = rr.read_u16();
    uint16_t host_lan_udp_port = (rr.remaining() >= 2) ? rr.read_u16() : host_udp_port;
    if (!rr.ok() || btok == 0) {
        res.error = "malformed relay lookup response";
        return res;
    }
    lookup_sock.close();
    (void)host_tcp_port;

    TcpSocket bridge_sock = TcpSocket::connect_to(relay_host, relay_tcp_port, timeout_ms);
    if (!bridge_sock.valid()) {
        res.error = "failed to open TCP bridge on relay";
        return res;
    }

    ByteWriter bw;
    bw.write_u64(btok);
    if (!send_relay_frame(bridge_sock, RelayMsgType::TCP_BRIDGE_CLIENT, bw.data())) {
        res.error = "failed to join TCP bridge";
        return res;
    }

    RelayMsgType btype{};
    std::vector<uint8_t> bpl;
    if (!recv_relay_frame(bridge_sock, btype, bpl, timeout_ms) ||
        btype != RelayMsgType::TCP_BRIDGE_READY) {
        res.error = "timed out waiting for host TCP bridge";
        return res;
    }

    Endpoint relay_udp_ep = UdpSocket::resolve(relay_host, relay_udp_port);
    if (!relay_udp_ep.valid) {
        res.error = "failed to resolve relay UDP endpoint";
        return res;
    }

    // Seed relay UDP mapping from client side + attempt bidirectional P2P hole-punch
    auto reg_pkt = pack_relay_udp(btok, nullptr, 0);
    client_udp_sock.send_to(reg_pkt.data(), reg_pkt.size(), relay_udp_ep);

    bool direct_ok = false;
    if (!force_relay) {
        std::vector<Endpoint> punch_targets;
        if (!host_pub_ip.empty() && host_udp_port > 0) {
            Endpoint ep = UdpSocket::resolve(host_pub_ip, host_udp_port);
            if (ep.valid) punch_targets.push_back(ep);
        }
        if (!host_lan_ip.empty() && host_lan_ip != host_pub_ip &&
            !cli_seen_ip.empty() && host_pub_ip == cli_seen_ip && host_lan_udp_port > 0) {
            Endpoint lan_ep = UdpSocket::resolve(host_lan_ip, host_lan_udp_port);
            if (lan_ep.valid) punch_targets.push_back(lan_ep);
        }

        if (!punch_targets.empty()) {
            ByteWriter pw(12);
            pw.write_u32(kPunchMagic);
            pw.write_u64(btok);

            for (int round = 0; round < 6 && !direct_ok; ++round) {
                for (const auto& dep : punch_targets) {
                    client_udp_sock.send_to(pw.data().data(), pw.data().size(), dep);
                }
                auto round_deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(50);
                while (std::chrono::steady_clock::now() < round_deadline) {
                    uint8_t pbuf[64]{};
                    Endpoint psrc;
                    int pn = client_udp_sock.recv_from(pbuf, sizeof(pbuf), psrc, 15);
                    if (pn < 0) break;
                    if (pn == 0) continue;
                    if (pn >= 12) {
                        ByteReader pr(pbuf, 12);
                        uint32_t pm = pr.read_u32();
                        uint64_t pt = pr.read_u64();
                        if (pm == kPunchMagic && pt == btok) {
                            direct_ok = true;
                            res.udp_ep = psrc;
                            break;
                        }
                    }
                }
            }
        }
    }

    res.ok = true;
    res.tcp_sock = std::move(bridge_sock);
    res.bridge_token = btok;
    if (!direct_ok) {
        res.udp_ep = relay_udp_ep;
        res.udp_is_relayed = true;
    } else {
        res.udp_is_relayed = false;
    }
    return res;
}

} // namespace novadesk
