#pragma once

#include "crypto.hpp"
#include "net_socket.hpp"
#include "protocol.hpp"

#include <atomic>
#include <cstdint>
#include <fstream>
#include <functional>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace novadesk {

uint64_t steady_now_us();
std::string generate_random_pin();
std::string sanitize_filename(const std::string& raw_name);
std::string default_downloads_dir();

struct HandshakeResult {
    bool ok = false;
    std::string error;
    uint32_t session_id = 0;
    uint16_t udp_port = kMediaPort;
    StreamConfig config{};
    std::string peer_name;
    std::string host_id;
    std::string client_id;
    bool used_trusted_token = false;
    bool pair_requested = false;
    uint32_t peer_caps = 0;
    std::vector<RemoteDisplayInfo> displays;
};

// Encrypted + framed TCP channel
class SecureTcpChannel {
public:
    void attach(TcpSocket sock, SessionCipher cipher, bool encrypt);
    void close();
    bool valid() const { return sock_.valid(); }
    std::string peer_ip() const { return sock_.peer_ip(); }
    bool poll_readable(int timeout_ms) { return sock_.poll_readable(timeout_ms); }

    bool send_msg(TcpMsgType type, const std::vector<uint8_t>& payload = {}, uint8_t flags = 0);
    bool recv_msg(TcpMsgType& out_type, std::vector<uint8_t>& out_payload, uint8_t& out_flags,
                  int timeout_ms = 5000);

private:
    TcpSocket sock_;
    SessionCipher cipher_;
    bool encrypt_ = true;
    std::mutex tx_mu_;
    std::mutex rx_mu_;
};

// Called only after authentication, before the client starts sending media.
// This lets the host restore the display layout before enumerating screens.
using AuthenticatedDisplays = std::function<std::vector<RemoteDisplayInfo>()>;

// Host-side E2EE X25519 + PIN/Token HMAC handshake
HandshakeResult perform_host_handshake(TcpSocket& sock,
                                       const std::string& expected_pin,
                                       uint16_t host_udp_port,
                                       const std::string& host_name,
                                       const AuthenticatedDisplays& on_authenticated,
                                       SessionCipher& out_cipher,
                                       bool require_encryption = true,
                                       const std::string& host_id = "",
                                       std::function<std::string(const std::string&)> lookup_trusted_token = nullptr,
                                       uint32_t local_caps = 0);

// Client-side E2EE X25519 + PIN/Token HMAC handshake
HandshakeResult perform_client_handshake(TcpSocket& sock,
                                         const std::string& pin,
                                         const StreamConfig& desired_config,
                                         const std::string& client_name,
                                         SessionCipher& out_cipher,
                                         bool enable_encryption = true,
                                         const std::string& client_id = "",
                                         const std::string& trusted_token = "",
                                         bool request_pair = true,
                                         uint32_t local_caps = 0);

// Helper to pack & encrypt a UDP datagram
std::vector<uint8_t> build_udp_packet(uint32_t session_id,
                                      uint64_t packet_seq,
                                      SessionCipher& cipher,
                                      bool encrypt,
                                      const uint8_t* payload,
                                      size_t payload_len);

// Helper to decrypt & parse a UDP datagram
bool parse_udp_packet(const uint8_t* pkt, size_t pkt_len,
                      uint32_t expected_session_id,
                      SessionCipher& cipher,
                      bool encrypted,
                      std::vector<uint8_t>& out_payload);

using TransferProgressCb = std::function<void(uint32_t transfer_id, uint64_t bytes_done, uint64_t total_bytes)>;

// Safe receiver for incoming FILE_OFFER / FILE_CHUNK / FILE_DONE
class FileReceiver {
public:
    bool on_offer(uint32_t transfer_id, const std::string& filename, uint64_t total_size,
                  const std::string& dest_dir = "", TransferProgressCb on_progress = nullptr);
    bool on_chunk(uint32_t transfer_id, uint64_t offset, const uint8_t* data, size_t len);
    bool on_done(uint32_t transfer_id, const uint8_t expected_sha256[32], std::string& out_saved_path);
    void clear();

private:
    struct ActiveFile {
        std::string path;
        uint64_t expected_size = 0;
        uint64_t received = 0;
        std::ofstream ofs;
        TransferProgressCb on_progress;
    };
    std::mutex mu_;
    std::unordered_map<uint32_t, ActiveFile> files_;
};

// Helper to send a local file over SecureTcpChannel (streaming SHA-256, unlimited file size)
bool send_file_over_channel(SecureTcpChannel& ch, uint32_t transfer_id, const std::string& filepath,
                            const std::string& dest_dir = "", TransferProgressCb on_progress = nullptr,
                            std::atomic<bool>* cancel_flag = nullptr);

// Portable directory listing helper for Remote File Manager
bool list_directory_entries(const std::string& req_path,
                            std::string& out_resolved,
                            std::vector<FsEntry>& out_entries,
                            std::string& out_error);

} // namespace novadesk
