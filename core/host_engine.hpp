#pragma once

#include "../platform/interfaces.hpp"
#include "audio_codec.hpp"
#include "congestion.hpp"
#include "discovery.hpp"
#include "net_socket.hpp"
#include "protocol.hpp"
#include "relay.hpp"
#include "session.hpp"
#include "trust_store.hpp"
#include "usbip_tunnel.hpp"
#include "video_transport.hpp"

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>

namespace novadesk {

struct FileTransferEvent {
    uint32_t transfer_id = 0;
    std::string filename;
    std::string full_path;
    bool incoming = true;
    uint64_t bytes_done = 0;
    uint64_t total_bytes = 0;
    bool completed = false;
    bool failed = false;
};

struct HostOptions {
    uint16_t tcp_port = kControlPort;
    uint16_t udp_port = kMediaPort;
    uint16_t display_index = 0;
    uint16_t default_fps = 60;
    uint32_t default_bitrate_kbps = 15000;
    VideoCodec default_codec = VideoCodec::H264;
    bool enable_audio = true;
    bool encrypt = true;
    bool prefer_hw = true;
    uint8_t virtual_display_mode = 2; // 0 = physical/legacy, 1 = virtual extend, 2 = virtual solo
    uint16_t override_width = 0;      // 0 = follow client
    uint16_t override_height = 0;
    ChromaFormat chroma = ChromaFormat::YUV420;
    ColorDepth color_depth = ColorDepth::BIT8_SDR;
    EncoderBackendPref encoder_pref = EncoderBackendPref::AUTO;
    RateControlMode rc_mode = RateControlMode::CBR;
    bool intra_refresh = false;
    bool abr_enabled = true;
    FecMode fec_mode = FecMode::AUTO;
    uint32_t default_permissions = kPermAll;
    bool mute_host_audio = false;
    AudioCodec default_audio_codec = AudioCodec::OPUS;
    std::string relay_server;
    uint16_t relay_port = kRelayTcpPort;
    std::string relay_token;
    std::string pin;
    std::string os_name = "linux";
};

class HostEngine {
public:
    HostEngine(std::unique_ptr<IScreenCapture> capture,
               std::unique_ptr<IVideoEncoder> encoder,
               std::unique_ptr<IInputInjector> input,
               std::unique_ptr<IAudioCapture> audio,
               std::unique_ptr<IClipboard> clipboard);
    ~HostEngine();

    bool start(const HostOptions& opts);
    void stop();
    bool is_running() const { return running_; }

    std::string pin() const;
    void set_pin(const std::string& new_pin);
    void set_client_permissions(uint32_t perm_mask);
    uint32_t client_permissions() const { return client_perms_.load(std::memory_order_relaxed); }
    HostStats stats() const;
    std::vector<RemoteDisplayInfo> displays() const;
    std::vector<TrustedClient> trusted_clients() const;
    bool revoke_trusted_client(const std::string& client_id);
    void revoke_trusted_clients();
    void set_resolution_override(uint16_t width, uint16_t height);
    void disconnect_client();
    bool send_file_to_client(const std::string& local_path);
    void set_gamepad_host(std::unique_ptr<IGamepadHost> gamepad);
    void set_audio_encoder(std::unique_ptr<IAudioPacketEncoder> enc);
    void set_mic_sink(std::unique_ptr<IMicSink> sink);
    void set_mic_decoder(std::unique_ptr<IAudioPacketDecoder> dec);
    UsbIpTunnelBridge& usbip_tunnel() { return usbip_tunnel_; }

    std::function<void(const std::string&)> on_log;
    std::function<void(const std::string&)> on_file_received;
    std::function<void(const FileTransferEvent&)> on_file_transfer;

private:
    void accept_loop();
    void relay_loop();
    void stop_active_session();
    void run_session(TcpSocket client_sock, uint64_t relay_token = 0, Endpoint relay_endpoint = {});

    void video_loop();
    void audio_loop();
    void udp_rx_loop();
    void tcp_rx_loop();

    void send_udp_payload(const std::vector<uint8_t>& payload);
    void send_display_list(uint16_t active_idx);
    void log(const std::string& msg);

    std::unique_ptr<IScreenCapture> capture_;
    std::unique_ptr<IVideoEncoder> encoder_;
    std::unique_ptr<IInputInjector> input_;
    std::unique_ptr<IAudioCapture> audio_;
    std::unique_ptr<IClipboard> clipboard_;

    HostOptions opts_{};
    std::string host_id_;
    mutable std::mutex pin_mu_;
    std::string pin_;
    std::atomic<bool> custom_res_applied_{false};
    std::atomic<bool> virtual_display_active_{false};
    std::atomic<bool> privacy_override_solo_{false};

    std::atomic<bool> running_{false};
    TcpListener listener_;
    UdpSocket udp_sock_;
    DiscoveryBeacon beacon_;
    std::thread accept_thread_;
    std::thread relay_thread_;
    std::mutex session_ctrl_mu_;
    std::mutex relay_mu_;
    std::shared_ptr<TcpSocket> relay_ctrl_sock_;
    std::atomic<uint64_t> active_relay_token_{0};
    std::mutex relay_ep_mu_;
    Endpoint relay_udp_ep_{};

    // Active session state
    std::atomic<bool> session_active_{false};
    uint32_t session_id_ = 0;
    StreamConfig active_cfg_{};
    uint16_t override_width_ = 0;
    uint16_t override_height_ = 0;
    std::atomic<bool> cfg_dirty_{false};
    std::mutex cfg_mu_;

    SecureTcpChannel tcp_ch_;
    SessionCipher udp_tx_cipher_;
    SessionCipher udp_rx_cipher_;
    std::mutex udp_tx_mu_;
    std::atomic<uint64_t> udp_tx_seq_{1};
    std::atomic<bool> cancel_transfers_{false};
    std::atomic<int> active_transfers_{0};

    std::mutex client_ep_mu_;
    Endpoint client_udp_ep_{};

    VideoFragmenter fragmenter_;
    // Only the video thread updates ABR. TCP publishes the latest RTT here.
    std::atomic<uint32_t> pending_rtt_us_{0};
    AdaptiveBitrateController abr_;
    std::atomic<uint32_t> client_perms_{kPermAll};
    std::atomic<uint64_t> fec_recovered_{0};
    FileReceiver file_rx_;
    std::atomic<uint32_t> host_file_tid_{50000};
    std::mutex rx_meta_mu_;
    std::unordered_map<uint32_t, FileTransferEvent> rx_meta_;

    std::thread video_thread_;
    std::thread audio_thread_;
    std::thread udp_rx_thread_;
    std::thread tcp_rx_thread_;

    mutable std::mutex stats_mu_;
    HostStats stats_{};

    std::mutex haptic_enc_mu_;
    ImaAdpcm4chEncoder haptic_adpcm_[kMaxGamepads];
    std::atomic<uint32_t> gamepad_hid_out_seq_{1};
    std::atomic<uint32_t> haptic_audio_seq_{1};
    UsbIpTunnelBridge usbip_tunnel_;
    std::unique_ptr<IGamepadHost> gamepad_;

    std::unique_ptr<IAudioPacketEncoder> audio_enc_;
    std::mutex mic_mu_;
    std::unique_ptr<IMicSink> mic_sink_;
    std::unique_ptr<IAudioPacketDecoder> mic_dec_;
    bool mic_sink_open_ = false;
    bool mic_dec_open_ = false;
};

} // namespace novadesk
