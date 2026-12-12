#include "session.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>

namespace novadesk {

uint64_t steady_now_us() {
    auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(now).count());
}

std::string generate_random_pin() {
    uint8_t raw[4]{};
    csprng_bytes(raw, sizeof(raw));
    uint32_t v = static_cast<uint32_t>(raw[0]) |
                 (static_cast<uint32_t>(raw[1]) << 8) |
                 (static_cast<uint32_t>(raw[2]) << 16) |
                 (static_cast<uint32_t>(raw[3]) << 24);
    uint32_t pin = v % 1000000u;
    char buf[8];
    std::snprintf(buf, sizeof(buf), "%06u", pin);
    return std::string(buf);
}

std::string sanitize_filename(const std::string& raw_name) {
    std::string base = raw_name;
    size_t slash = base.find_last_of("/\\");
    if (slash != std::string::npos) {
        base = base.substr(slash + 1);
    }
    std::string clean;
    clean.reserve(base.size());
    for (unsigned char c : base) {
        if (c < 32 || c == '/' || c == '\\' || c == ':') {
            clean.push_back('_');
        } else {
            clean.push_back(static_cast<char>(c));
        }
    }
    if (clean.empty() || clean == "." || clean == "..") {
        clean = "received_file.bin";
    }
    return clean;
}

std::string default_downloads_dir() {
    std::error_code ec;
#ifdef _WIN32
    const char* userprofile = std::getenv("USERPROFILE");
    std::filesystem::path dir;
    if (userprofile && *userprofile) {
        dir = std::filesystem::path(userprofile) / "Downloads" / "RaguDesk";
    } else {
        dir = std::filesystem::temp_directory_path(ec) / "RaguDesk";
    }
#else
    const char* home = std::getenv("HOME");
    std::filesystem::path dir = home ? std::filesystem::path(home) : std::filesystem::path("/tmp");
    dir /= "Downloads";
    dir /= "RaguDesk";
#endif
    std::filesystem::create_directories(dir, ec);
    return dir.string();
}

namespace {

bool send_raw_tcp_frame(TcpSocket& sock, TcpMsgType type, uint8_t flags,
                        const uint8_t* payload, size_t len) {
    if (len > kMaxTcpPayload) return false;
    ByteWriter w(kTcpHeaderSize + len);
    w.write_u32(static_cast<uint32_t>(len));
    w.write_u8(static_cast<uint8_t>(type));
    w.write_u8(flags);
    w.write_u16(0);
    w.write_bytes(payload, len);
    return sock.send_all(w.data().data(), w.data().size());
}

bool recv_raw_tcp_frame(TcpSocket& sock, TcpMsgType& out_type, uint8_t& out_flags,
                        std::vector<uint8_t>& out_payload, int timeout_ms) {
    uint8_t hdr[kTcpHeaderSize];
    if (!sock.recv_all(hdr, sizeof(hdr), timeout_ms)) return false;
    ByteReader r(hdr, sizeof(hdr));
    uint32_t len = r.read_u32();
    out_type = static_cast<TcpMsgType>(r.read_u8());
    out_flags = r.read_u8();
    (void)r.read_u16();
    if (!r.ok() || len > kMaxTcpPayload) return false;
    out_payload.resize(len);
    if (len > 0 && !sock.recv_all(out_payload.data(), len, timeout_ms)) {
        return false;
    }
    return true;
}

Bytes32 compute_pin_proof(const Bytes32& auth_key,
                          const std::string& pin,
                          const Bytes32& client_pub,
                          const Bytes32& host_pub) {
    ByteWriter msg;
    msg.write_bytes(pin.data(), pin.size());
    msg.write_bytes(client_pub.data(), client_pub.size());
    msg.write_bytes(host_pub.data(), host_pub.size());
    return hmac_sha256(auth_key, msg.data().data(), msg.data().size());
}

} // namespace

void SecureTcpChannel::attach(TcpSocket sock, SessionCipher cipher, bool encrypt) {
    std::lock_guard<std::mutex> lk1(tx_mu_);
    std::lock_guard<std::mutex> lk2(rx_mu_);
    sock_ = std::move(sock);
    cipher_ = std::move(cipher);
    encrypt_ = encrypt;
}

void SecureTcpChannel::close() {
    sock_.close();
}

bool SecureTcpChannel::send_msg(TcpMsgType type, const std::vector<uint8_t>& payload, uint8_t flags) {
    std::lock_guard<std::mutex> lk(tx_mu_);
    if (!sock_.valid()) return false;

    if (encrypt_ && cipher_.enabled()) {
        uint8_t aad[4] = {
            static_cast<uint8_t>(type),
            static_cast<uint8_t>(flags | kTcpFlagEncrypted),
            0, 0
        };
        auto enc = cipher_.encrypt_tcp(aad, sizeof(aad), payload.data(), payload.size());
        return send_raw_tcp_frame(sock_, type, static_cast<uint8_t>(flags | kTcpFlagEncrypted),
                                  enc.data(), enc.size());
    }
    return send_raw_tcp_frame(sock_, type, flags, payload.data(), payload.size());
}

bool SecureTcpChannel::recv_msg(TcpMsgType& out_type, std::vector<uint8_t>& out_payload,
                                uint8_t& out_flags, int timeout_ms) {
    std::lock_guard<std::mutex> lk(rx_mu_);
    if (!sock_.valid()) return false;
    std::vector<uint8_t> raw;
    if (!recv_raw_tcp_frame(sock_, out_type, out_flags, raw, timeout_ms)) return false;

    if (encrypt_ && cipher_.enabled()) {
        if ((out_flags & kTcpFlagEncrypted) == 0) return false;
        uint8_t aad[4] = {
            static_cast<uint8_t>(out_type),
            out_flags,
            0, 0
        };
        return cipher_.decrypt_tcp(aad, sizeof(aad), raw.data(), raw.size(), out_payload);
    }
    out_payload = std::move(raw);
    return true;
}

HandshakeResult perform_host_handshake(TcpSocket& sock,
                                       const std::string& expected_pin,
                                       uint16_t host_udp_port,
                                       const std::string& host_name,
                                       const AuthenticatedDisplays& on_authenticated,
                                       SessionCipher& out_cipher,
                                       bool require_encryption,
                                       const std::string& host_id,
                                       std::function<std::string(const std::string&)> lookup_trusted_token,
                                       uint32_t local_caps) {
    HandshakeResult res;
    TcpMsgType type{};
    uint8_t flags = 0;
    std::vector<uint8_t> payload;

    // 1. Expect HELLO from client
    if (!recv_raw_tcp_frame(sock, type, flags, payload, 5000) || type != TcpMsgType::HELLO) {
        res.error = "Expected HELLO";
        return res;
    }

    ByteReader r(payload);
    uint8_t ver = r.read_u8();
    uint8_t client_enc = r.read_u8();
    Bytes32 client_pub{}, client_nonce{};
    r.read_bytes(client_pub.data(), 32);
    r.read_bytes(client_nonce.data(), 32);
    std::string client_name = r.read_str16();
    uint32_t peer_caps = 0;
    if (r.ok() && r.remaining() >= 6) {
        if (r.read_u16() == kCapsMagic) {
            peer_caps = r.read_u32();
        }
    }
    if (!r.ok() || ver != kProtocolVersion) {
        res.error = "Unsupported protocol version";
        return res;
    }
    if (require_encryption && client_enc == 0) {
        res.error = "Encryption required";
        return res;
    }

    Bytes32 host_pub{}, host_priv{}, host_nonce{}, shared{};
    if (!x25519_keypair(host_pub, host_priv) ||
        !csprng_bytes(host_nonce.data(), host_nonce.size()) ||
        !x25519_shared_secret(shared, host_priv, client_pub)) {
        res.error = "Key exchange failure";
        return res;
    }

    uint8_t sid_bytes[4]{};
    csprng_bytes(sid_bytes, 4);
    uint32_t session_id = static_cast<uint32_t>(sid_bytes[0]) |
                          (static_cast<uint32_t>(sid_bytes[1]) << 8) |
                          (static_cast<uint32_t>(sid_bytes[2]) << 16) |
                          (static_cast<uint32_t>(sid_bytes[3]) << 24);
    if (session_id == 0) session_id = 1;

    out_cipher.init(shared, client_nonce, host_nonce, true);

    // 2. Send HELLO_ACK
    {
        ByteWriter w;
        w.write_u8(kProtocolVersion);
        w.write_u8(client_enc ? 1 : 0);
        w.write_u32(session_id);
        w.write_u16(host_udp_port);
        w.write_bytes(host_pub.data(), 32);
        w.write_bytes(host_nonce.data(), 32);
        w.write_str16(host_name);
        w.write_str16(host_id);
        if (local_caps != 0) {
            w.write_u16(kCapsMagic);
            w.write_u32(local_caps);
        }
        if (!send_raw_tcp_frame(sock, TcpMsgType::HELLO_ACK, 0, w.data().data(), w.data().size())) {
            res.error = "Failed to send HELLO_ACK";
            return res;
        }
    }

    // 3. Expect AUTH
    if (!recv_raw_tcp_frame(sock, type, flags, payload, 5000) || type != TcpMsgType::AUTH) {
        res.error = "Expected AUTH";
        return res;
    }
    ByteReader ar(payload);
    Bytes32 client_proof{};
    ar.read_bytes(client_proof.data(), 32);
    StreamConfig cfg;
    cfg.display_index = ar.read_u16();
    cfg.target_fps = ar.read_u16();
    cfg.bitrate_kbps = ar.read_u32();
    cfg.video_codec = static_cast<VideoCodec>(ar.read_u8());
    cfg.audio_codec = static_cast<AudioCodec>(ar.read_u8());
    cfg.audio_enabled = ar.read_u8();
    cfg.low_latency_mode = ar.read_u8();
    uint8_t auth_mode = 0; // 0 = PIN, 1 = trusted token
    bool pair_requested = false;
    std::string client_id;
    if (ar.remaining() >= 4) {
        cfg.desired_width = ar.read_u16();
        cfg.desired_height = ar.read_u16();
    }
    if (ar.remaining() >= 4) {
        auth_mode = ar.read_u8();
        pair_requested = ar.read_u8() != 0;
        client_id = ar.read_str16();
    }
    if (ar.remaining() >= 1) {
        cfg.virtual_display_mode = ar.read_u8();
    }
    read_stream_config_v2_ext(ar, cfg);
    if (!ar.ok()) {
        res.error = "Malformed AUTH";
        return res;
    }

    bool used_token = false;
    if (auth_mode == 1) {
        std::string stored_tok = lookup_trusted_token ? lookup_trusted_token(client_id) : "";
        if (stored_tok.empty()) {
            ByteWriter fw;
            fw.write_str16("Device not paired — enter PIN");
            send_raw_tcp_frame(sock, TcpMsgType::AUTH_FAIL, 0, fw.data().data(), fw.data().size());
            res.error = "Device not paired — enter PIN";
            return res;
        }
        Bytes32 expected_proof = compute_pin_proof(out_cipher.auth_key(), stored_tok, client_pub, host_pub);
        if (!constant_time_eq(client_proof.data(), expected_proof.data(), 32)) {
            ByteWriter fw;
            fw.write_str16("Device token expired — enter PIN");
            send_raw_tcp_frame(sock, TcpMsgType::AUTH_FAIL, 0, fw.data().data(), fw.data().size());
            res.error = "Device token expired — enter PIN";
            return res;
        }
        used_token = true;
    } else {
        Bytes32 expected_proof = compute_pin_proof(out_cipher.auth_key(), expected_pin, client_pub, host_pub);
        if (!constant_time_eq(client_proof.data(), expected_proof.data(), 32)) {
            ByteWriter fw;
            fw.write_str16("Invalid PIN");
            send_raw_tcp_frame(sock, TcpMsgType::AUTH_FAIL, 0, fw.data().data(), fw.data().size());
            res.error = "Invalid PIN";
            return res;
        }
    }

    // 4. Send AUTH_OK with display list
    {
        res.displays = on_authenticated();
        ByteWriter w;
        w.write_u16(static_cast<uint16_t>(res.displays.size()));
        for (const auto& d : res.displays) {
            w.write_u16(d.index);
            w.write_u16(d.width);
            w.write_u16(d.height);
            w.write_u16(d.refresh_hz);
            w.write_u8(d.is_primary);
            w.write_str16(d.name);
        }
        if (!send_raw_tcp_frame(sock, TcpMsgType::AUTH_OK, 0, w.data().data(), w.data().size())) {
            res.error = "Failed to send AUTH_OK";
            return res;
        }
    }

    res.ok = true;
    res.session_id = session_id;
    res.udp_port = host_udp_port;
    res.config = cfg;
    res.peer_name = client_name;
    res.host_id = host_id;
    res.client_id = client_id;
    res.used_trusted_token = used_token;
    res.pair_requested = pair_requested;
    res.peer_caps = peer_caps;
    return res;
}

HandshakeResult perform_client_handshake(TcpSocket& sock,
                                         const std::string& pin,
                                         const StreamConfig& desired_config,
                                         const std::string& client_name,
                                         SessionCipher& out_cipher,
                                         bool enable_encryption,
                                         const std::string& client_id,
                                         const std::string& trusted_token,
                                         bool request_pair,
                                         uint32_t local_caps) {
    HandshakeResult res;

    Bytes32 client_pub{}, client_priv{}, client_nonce{};
    if (!x25519_keypair(client_pub, client_priv) ||
        !csprng_bytes(client_nonce.data(), client_nonce.size())) {
        res.error = "RNG/Keypair failure";
        return res;
    }

    // 1. Send HELLO
    {
        ByteWriter w;
        w.write_u8(kProtocolVersion);
        w.write_u8(enable_encryption ? 1 : 0);
        w.write_bytes(client_pub.data(), 32);
        w.write_bytes(client_nonce.data(), 32);
        w.write_str16(client_name);
        if (local_caps != 0) {
            w.write_u16(kCapsMagic);
            w.write_u32(local_caps);
        }
        if (!send_raw_tcp_frame(sock, TcpMsgType::HELLO, 0, w.data().data(), w.data().size())) {
            res.error = "Failed to send HELLO";
            return res;
        }
    }

    // 2. Receive HELLO_ACK
    TcpMsgType type{};
    uint8_t flags = 0;
    std::vector<uint8_t> payload;
    if (!recv_raw_tcp_frame(sock, type, flags, payload, 5000) || type != TcpMsgType::HELLO_ACK) {
        res.error = "Expected HELLO_ACK";
        return res;
    }

    ByteReader r(payload);
    uint8_t ver = r.read_u8();
    (void)r.read_u8();
    uint32_t session_id = r.read_u32();
    uint16_t host_udp_port = r.read_u16();
    Bytes32 host_pub{}, host_nonce{}, shared{};
    r.read_bytes(host_pub.data(), 32);
    r.read_bytes(host_nonce.data(), 32);
    std::string host_name = r.read_str16();
    std::string host_id = (r.remaining() >= 2) ? r.read_str16() : "";
    uint32_t peer_caps = 0;
    if (r.ok() && r.remaining() >= 6) {
        if (r.read_u16() == kCapsMagic) {
            peer_caps = r.read_u32();
        }
    }
    if (!r.ok() || ver != kProtocolVersion) {
        res.error = "Invalid HELLO_ACK";
        return res;
    }
    if (!x25519_shared_secret(shared, client_priv, host_pub)) {
        res.error = "Invalid host public key";
        return res;
    }

    out_cipher.init(shared, client_nonce, host_nonce, false);

    // 3. Send AUTH (prefer trusted token if PIN is empty and token is available)
    bool use_token = pin.empty() && !trusted_token.empty() && !client_id.empty();
    const std::string& secret = use_token ? trusted_token : pin;
    Bytes32 proof = compute_pin_proof(out_cipher.auth_key(), secret, client_pub, host_pub);
    {
        ByteWriter w;
        w.write_bytes(proof.data(), 32);
        w.write_u16(desired_config.display_index);
        w.write_u16(desired_config.target_fps);
        w.write_u32(desired_config.bitrate_kbps);
        w.write_u8(static_cast<uint8_t>(desired_config.video_codec));
        w.write_u8(static_cast<uint8_t>(desired_config.audio_codec));
        w.write_u8(desired_config.audio_enabled);
        w.write_u8(desired_config.low_latency_mode);
        w.write_u16(desired_config.desired_width);
        w.write_u16(desired_config.desired_height);
        w.write_u8(use_token ? 1 : 0);
        w.write_u8((request_pair && !use_token) ? 1 : 0);
        w.write_str16(client_id);
        w.write_u8(desired_config.virtual_display_mode);
        write_stream_config_v2_ext(w, desired_config);
        if (!send_raw_tcp_frame(sock, TcpMsgType::AUTH, 0, w.data().data(), w.data().size())) {
            res.error = "Failed to send AUTH";
            return res;
        }
    }

    // 4. Receive AUTH_OK or AUTH_FAIL
    if (!recv_raw_tcp_frame(sock, type, flags, payload, 5000)) {
        res.error = "Timeout waiting for AUTH_OK";
        return res;
    }
    if (type == TcpMsgType::AUTH_FAIL) {
        ByteReader fr(payload);
        res.error = fr.read_str16();
        if (res.error.empty()) res.error = "Authentication failed";
        return res;
    }
    if (type != TcpMsgType::AUTH_OK) {
        res.error = "Unexpected AUTH response";
        return res;
    }

    ByteReader okr(payload);
    uint16_t dcount = okr.read_u16();
    for (uint16_t i = 0; i < dcount && okr.ok(); ++i) {
        RemoteDisplayInfo d;
        d.index = okr.read_u16();
        d.width = okr.read_u16();
        d.height = okr.read_u16();
        d.refresh_hz = okr.read_u16();
        d.is_primary = okr.read_u8();
        d.name = okr.read_str16();
        res.displays.push_back(std::move(d));
    }

    res.ok = true;
    res.session_id = session_id;
    res.udp_port = host_udp_port;
    res.config = desired_config;
    res.peer_name = host_name;
    res.host_id = host_id;
    res.client_id = client_id;
    res.used_trusted_token = use_token;
    res.peer_caps = peer_caps;
    return res;
}

std::vector<uint8_t> build_udp_packet(uint32_t session_id,
                                      uint64_t packet_seq,
                                      SessionCipher& cipher,
                                      bool encrypt,
                                      const uint8_t* payload,
                                      size_t payload_len) {
    ByteWriter hdr(kUdpHeaderSize);
    hdr.write_u32(kMagic);
    hdr.write_u32(session_id);
    hdr.write_u64(packet_seq);

    std::vector<uint8_t> pkt;
    if (encrypt && cipher.enabled()) {
        auto enc = cipher.encrypt_udp(packet_seq, hdr.data().data(), kUdpHeaderSize, payload, payload_len);
        pkt.reserve(kUdpHeaderSize + enc.size());
        pkt.insert(pkt.end(), hdr.data().begin(), hdr.data().end());
        pkt.insert(pkt.end(), enc.begin(), enc.end());
    } else {
        pkt.reserve(kUdpHeaderSize + payload_len);
        pkt.insert(pkt.end(), hdr.data().begin(), hdr.data().end());
        pkt.insert(pkt.end(), payload, payload + payload_len);
    }
    return pkt;
}

bool parse_udp_packet(const uint8_t* pkt, size_t pkt_len,
                      uint32_t expected_session_id,
                      SessionCipher& cipher,
                      bool encrypted,
                      std::vector<uint8_t>& out_payload) {
    if (pkt_len <= kUdpHeaderSize) return false;
    ByteReader r(pkt, kUdpHeaderSize);
    uint32_t magic = r.read_u32();
    uint32_t sid = r.read_u32();
    uint64_t seq = r.read_u64();
    if (!r.ok() || magic != kMagic || sid != expected_session_id) return false;

    if (encrypted && cipher.enabled()) {
        return cipher.decrypt_udp(seq, pkt, kUdpHeaderSize,
                                  pkt + kUdpHeaderSize, pkt_len - kUdpHeaderSize, out_payload);
    }
    out_payload.assign(pkt + kUdpHeaderSize, pkt + pkt_len);
    return true;
}

// ============================================================================
// FileReceiver & FileSender
// ============================================================================
bool FileReceiver::on_offer(uint32_t transfer_id, const std::string& filename, uint64_t total_size,
                            const std::string& dest_dir, TransferProgressCb on_progress) {
    std::lock_guard<std::mutex> lk(mu_);
    std::string clean = sanitize_filename(filename);
    std::filesystem::path dir = default_downloads_dir();
    if (!dest_dir.empty()) {
        std::error_code ec;
        std::filesystem::path candidate(dest_dir);
        if (std::filesystem::is_directory(candidate, ec)) {
            dir = candidate;
        }
    }
    std::filesystem::path dest = dir / clean;

    // Avoid silent overwrite by appending counter if file exists
    int suffix = 1;
    std::string stem = dest.stem().string();
    std::string ext = dest.extension().string();
    while (std::filesystem::exists(dest) && suffix < 1000) {
        dest = dir / (stem + "_" + std::to_string(suffix++) + ext);
    }

    ActiveFile af;
    af.path = dest.string();
    af.expected_size = total_size;
    af.on_progress = std::move(on_progress);
    af.ofs.open(af.path, std::ios::binary | std::ios::trunc);
    if (!af.ofs.is_open()) return false;
    files_[transfer_id] = std::move(af);
    return true;
}

bool FileReceiver::on_chunk(uint32_t transfer_id, uint64_t offset, const uint8_t* data, size_t len) {
    TransferProgressCb cb;
    uint64_t rec = 0, tot = 0;
    {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = files_.find(transfer_id);
        if (it == files_.end() || !it->second.ofs.is_open()) return false;
        it->second.ofs.seekp(static_cast<std::streamoff>(offset));
        it->second.ofs.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(len));
        it->second.received += len;
        if (!it->second.ofs.good()) return false;
        cb = it->second.on_progress;
        rec = it->second.received;
        tot = it->second.expected_size;
    }
    if (cb) cb(transfer_id, rec, tot);
    return true;
}

bool FileReceiver::on_done(uint32_t transfer_id, const uint8_t expected_sha256[32],
                           std::string& out_saved_path) {
    std::string path;
    {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = files_.find(transfer_id);
        if (it == files_.end()) return false;
        path = it->second.path;
        it->second.ofs.close();
        files_.erase(it);
    }

    // Stream-verify SHA-256 of written file (handles multi-GB files with low RAM)
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs.is_open()) return false;
    Sha256Hasher hasher;
    std::vector<uint8_t> buf(256 * 1024);
    while (ifs) {
        ifs.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
        std::streamsize n = ifs.gcount();
        if (n > 0) hasher.update(buf.data(), static_cast<size_t>(n));
    }
    Bytes32 actual = hasher.finish();
    if (!constant_time_eq(actual.data(), expected_sha256, 32)) {
        std::error_code ec;
        std::filesystem::remove(path, ec);
        return false;
    }
    out_saved_path = path;
    return true;
}

void FileReceiver::clear() {
    std::lock_guard<std::mutex> lk(mu_);
    for (auto& kv : files_) {
        if (kv.second.ofs.is_open()) kv.second.ofs.close();
    }
    files_.clear();
}

bool send_file_over_channel(SecureTcpChannel& ch, uint32_t transfer_id, const std::string& filepath,
                            const std::string& dest_dir, TransferProgressCb on_progress,
                            std::atomic<bool>* cancel_flag) {
    std::error_code ec;
    uint64_t total_size = std::filesystem::file_size(filepath, ec);
    if (ec) return false;

    // Pass 1: streaming SHA-256
    Sha256Hasher hasher;
    {
        std::ifstream ifs(filepath, std::ios::binary);
        if (!ifs.is_open()) return false;
        std::vector<uint8_t> hbuf(256 * 1024);
        while (ifs) {
            if (cancel_flag && *cancel_flag) return false;
            ifs.read(reinterpret_cast<char*>(hbuf.data()), static_cast<std::streamsize>(hbuf.size()));
            std::streamsize n = ifs.gcount();
            if (n > 0) hasher.update(hbuf.data(), static_cast<size_t>(n));
        }
    }
    Bytes32 digest = hasher.finish();
    std::string name = std::filesystem::path(filepath).filename().string();

    // Send FILE_OFFER
    {
        ByteWriter w;
        w.write_u32(transfer_id);
        w.write_u64(total_size);
        w.write_str16(name);
        w.write_str16(dest_dir);
        if (!ch.send_msg(TcpMsgType::FILE_OFFER, w.data())) return false;
    }

    // Pass 2: stream FILE_CHUNK in 64KB blocks
    std::ifstream ifs(filepath, std::ios::binary);
    if (!ifs.is_open()) return false;
    constexpr size_t kChunkSize = 64 * 1024;
    std::vector<uint8_t> chunk_buf(kChunkSize);
    uint64_t off = 0;

    while (off < total_size) {
        if (cancel_flag && *cancel_flag) return false;
        size_t want = static_cast<size_t>(std::min<uint64_t>(kChunkSize, total_size - off));
        ifs.read(reinterpret_cast<char*>(chunk_buf.data()), static_cast<std::streamsize>(want));
        std::streamsize got = ifs.gcount();
        if (got <= 0) return false;

        ByteWriter w(16 + static_cast<size_t>(got));
        w.write_u32(transfer_id);
        w.write_u64(off);
        w.write_bytes(chunk_buf.data(), static_cast<size_t>(got));
        if (!ch.send_msg(TcpMsgType::FILE_CHUNK, w.data())) return false;
        off += static_cast<uint64_t>(got);
        if (on_progress) on_progress(transfer_id, off, total_size);
    }

    // Send FILE_DONE
    {
        ByteWriter w;
        w.write_u32(transfer_id);
        w.write_bytes(digest.data(), 32);
        if (!ch.send_msg(TcpMsgType::FILE_DONE, w.data())) return false;
    }
    if (on_progress) on_progress(transfer_id, total_size, total_size);
    return true;
}

bool list_directory_entries(const std::string& req_path,
                            std::string& out_resolved,
                            std::vector<FsEntry>& out_entries,
                            std::string& out_error) {
    out_entries.clear();
    std::error_code ec;
    std::filesystem::path target;
    if (req_path.empty()) {
#ifdef _WIN32
        const char* userprofile = std::getenv("USERPROFILE");
        target = (userprofile && *userprofile) ? std::filesystem::path(userprofile) : std::filesystem::path("C:\\");
#else
        const char* home = std::getenv("HOME");
        target = home ? std::filesystem::path(home) : std::filesystem::path("/");
#endif
    } else {
        target = std::filesystem::path(req_path);
    }
    target = std::filesystem::weakly_canonical(target, ec);
    if (ec || !std::filesystem::exists(target, ec) || !std::filesystem::is_directory(target, ec)) {
        out_error = "Directory not accessible";
        return false;
    }
    out_resolved = target.string();

    for (const auto& entry : std::filesystem::directory_iterator(
             target, std::filesystem::directory_options::skip_permission_denied, ec)) {
        FsEntry fe;
        fe.name = entry.path().filename().string();
        std::error_code e2;
        fe.is_dir = entry.is_directory(e2);
        fe.size = fe.is_dir ? 0 : entry.file_size(e2);
        auto ftime = entry.last_write_time(e2);
        if (!e2) {
            fe.mtime = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::seconds>(ftime.time_since_epoch()).count());
        }
        out_entries.push_back(std::move(fe));
    }

    std::sort(out_entries.begin(), out_entries.end(), [](const FsEntry& a, const FsEntry& b) {
        if (a.is_dir != b.is_dir) return a.is_dir > b.is_dir;
        return a.name < b.name;
    });
    return true;
}

} // namespace novadesk
