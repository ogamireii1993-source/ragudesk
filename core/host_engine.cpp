#include "host_engine.hpp"
#include "mouse_input.hpp"
#include "stun.hpp"
#include "trust_store.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace novadesk {

namespace {

#ifdef _WIN32
class WinHighResTimerGuard {
public:
    WinHighResTimerGuard() {
        winmm_ = ::LoadLibraryW(L"winmm.dll");
        if (winmm_) {
            using MmPeriodFn = unsigned int(__stdcall*)(unsigned int);
            auto begin_fn = reinterpret_cast<MmPeriodFn>(::GetProcAddress(winmm_, "timeBeginPeriod"));
            end_fn_ = reinterpret_cast<MmPeriodFn>(::GetProcAddress(winmm_, "timeEndPeriod"));
            if (begin_fn && begin_fn(1u) == 0u) {
                active_ = true;
            }
        }
    }
    ~WinHighResTimerGuard() {
        if (active_ && end_fn_) {
            end_fn_(1u);
        }
        if (winmm_) {
            ::FreeLibrary(winmm_);
        }
    }
    WinHighResTimerGuard(const WinHighResTimerGuard&) = delete;
    WinHighResTimerGuard& operator=(const WinHighResTimerGuard&) = delete;

private:
    HMODULE winmm_ = nullptr;
    unsigned int(__stdcall* end_fn_)(unsigned int) = nullptr;
    bool active_ = false;
};
#else
struct WinHighResTimerGuard {};
#endif

} // namespace

HostEngine::HostEngine(std::unique_ptr<IScreenCapture> capture,
                       std::unique_ptr<IVideoEncoder> encoder,
                       std::unique_ptr<IInputInjector> input,
                       std::unique_ptr<IAudioCapture> audio,
                       std::unique_ptr<IClipboard> clipboard)
    : capture_(std::move(capture)),
      encoder_(std::move(encoder)),
      input_(std::move(input)),
      audio_(std::move(audio)),
      clipboard_(std::move(clipboard)) {}

HostEngine::~HostEngine() {
    stop();
}

void HostEngine::log(const std::string& msg) {
    if (on_log) on_log(msg);
}

std::string HostEngine::pin() const {
    std::lock_guard<std::mutex> lk(pin_mu_);
    return pin_;
}

void HostEngine::set_pin(const std::string& new_pin) {
    std::lock_guard<std::mutex> lk(pin_mu_);
    pin_ = new_pin;
}

void HostEngine::set_client_permissions(uint32_t perm_mask) {
    client_perms_.store(perm_mask, std::memory_order_relaxed);
    if ((perm_mask & kPermInput) == 0 && input_) {
        input_->release_all();
    }
    if ((perm_mask & kPermGamepad) == 0 && gamepad_) {
        gamepad_->release_all();
    }
    if (session_active_.load()) {
        ByteWriter w(4);
        w.write_u32(perm_mask);
        tcp_ch_.send_msg(TcpMsgType::CLIENT_PERMISSIONS, w.data());
    }
}

HostStats HostEngine::stats() const {
    std::lock_guard<std::mutex> lk(stats_mu_);
    return stats_;
}

std::vector<RemoteDisplayInfo> HostEngine::displays() const {
    if (!capture_) return {};
    return capture_->list_displays();
}

std::vector<TrustedClient> HostEngine::trusted_clients() const {
    return list_trusted_clients();
}

bool HostEngine::revoke_trusted_client(const std::string& client_id) {
    bool removed = remove_trusted_client(client_id);
    if (removed) {
        log("Revoked trusted client: " + client_id);
    }
    return removed;
}

void HostEngine::revoke_trusted_clients() {
    clear_trusted_clients();
    log("Cleared all paired trusted devices");
}

void HostEngine::set_resolution_override(uint16_t width, uint16_t height) {
    sanitize_stream_resolution(width, height);
    {
        std::lock_guard<std::mutex> lk(cfg_mu_);
        override_width_ = width;
        override_height_ = height;
    }
    cfg_dirty_ = true;
    if (width > 0 && height > 0) {
        log("Host resolution override -> " + std::to_string(width) + "x" + std::to_string(height));
    } else {
        log("Host resolution override cleared (following client)");
    }
}

void HostEngine::disconnect_client() {
    if (!session_active_.exchange(false)) return;
    tcp_ch_.send_msg(TcpMsgType::DISCONNECT);
    tcp_ch_.close();
    log("Disconnected active client by host request");
}

bool HostEngine::send_file_to_client(const std::string& local_path) {
    if (!session_active_.load() || !running_.load()) return false;
    std::error_code ec;
    if (!std::filesystem::is_regular_file(local_path, ec)) return false;

    uint64_t total = std::filesystem::file_size(local_path, ec);
    if (ec) total = 0;

    uint32_t tid = host_file_tid_.fetch_add(1);
    std::string fname = std::filesystem::path(local_path).filename().string();

    if (on_file_transfer) {
        FileTransferEvent ev;
        ev.transfer_id = tid;
        ev.filename = fname;
        ev.full_path = local_path;
        ev.incoming = false;
        ev.bytes_done = 0;
        ev.total_bytes = total;
        on_file_transfer(ev);
    }

    active_transfers_.fetch_add(1);
    std::thread([this, tid, local_path, fname, total]() {
        uint64_t last_done = 0;
        bool ok = send_file_over_channel(
            tcp_ch_, tid, local_path, "",
            [this, tid, local_path, fname, &last_done](uint32_t, uint64_t done, uint64_t tot) {
                last_done = done;
                if (on_file_transfer) {
                    FileTransferEvent ev;
                    ev.transfer_id = tid;
                    ev.filename = fname;
                    ev.full_path = local_path;
                    ev.incoming = false;
                    ev.bytes_done = done;
                    ev.total_bytes = tot;
                    on_file_transfer(ev);
                }
            },
            &cancel_transfers_);
        if (on_file_transfer) {
            FileTransferEvent ev;
            ev.transfer_id = tid;
            ev.filename = fname;
            ev.full_path = local_path;
            ev.incoming = false;
            ev.bytes_done = ok ? total : last_done;
            ev.total_bytes = total;
            ev.completed = ok;
            ev.failed = !ok;
            on_file_transfer(ev);
        }
        active_transfers_.fetch_sub(1);
    }).detach();
    return true;
}

void HostEngine::set_audio_encoder(std::unique_ptr<IAudioPacketEncoder> enc) {
    audio_enc_ = std::move(enc);
}

void HostEngine::set_mic_sink(std::unique_ptr<IMicSink> sink) {
    std::lock_guard<std::mutex> mlk(mic_mu_);
    if (mic_sink_open_ && mic_sink_) mic_sink_->close();
    mic_sink_open_ = false;
    mic_sink_ = std::move(sink);
}

void HostEngine::set_mic_decoder(std::unique_ptr<IAudioPacketDecoder> dec) {
    std::lock_guard<std::mutex> mlk(mic_mu_);
    if (mic_dec_open_ && mic_dec_) mic_dec_->close();
    mic_dec_open_ = false;
    mic_dec_ = std::move(dec);
}

void HostEngine::set_gamepad_host(std::unique_ptr<IGamepadHost> gamepad) {
    if (gamepad_) {
        gamepad_->set_feedback_callback(nullptr);
        gamepad_->set_raw_hid_out_callback(nullptr);
        gamepad_->set_haptic_audio_callback(nullptr);
        gamepad_->release_all();
    }
    gamepad_ = std::move(gamepad);
    if (!gamepad_) return;

    gamepad_->set_feedback_callback([this](const GamepadFeedback& fb) {
        if (!session_active_.load()) return;
        ByteWriter w(64);
        serialize_gamepad_feedback(fb, w);
        tcp_ch_.send_msg(TcpMsgType::GAMEPAD_FEEDBACK, w.data());
    });

    gamepad_->set_raw_hid_out_callback([this](uint8_t slot, const uint8_t* report, size_t len) {
        if (!session_active_.load() || !report || len == 0) return;
        uint32_t seq = gamepad_hid_out_seq_.fetch_add(1, std::memory_order_relaxed);
        ByteWriter w(16 + len);
        serialize_gamepad_hid_out(slot, seq, report, len, w);
        send_udp_payload(w.data());
    });

    gamepad_->set_haptic_audio_callback([this](uint8_t slot, const int16_t* pcm_4ch, size_t frames) {
        if (!session_active_.load() || !pcm_4ch || frames == 0) return;
        constexpr size_t kMaxChunkFrames = 480;
        size_t offset = 0;
        while (offset < frames) {
            size_t chunk = std::min(kMaxChunkFrames, frames - offset);
            std::vector<uint8_t> encoded;
            {
                std::lock_guard<std::mutex> lk(haptic_enc_mu_);
                size_t sidx = (slot < kMaxGamepads) ? slot : 0;
                encoded = haptic_adpcm_[sidx].encode(pcm_4ch + offset * 4, chunk);
            }
            HapticAudioHeader hdr{};
            hdr.slot = slot;
            hdr.seq = haptic_audio_seq_.fetch_add(1, std::memory_order_relaxed);
            hdr.codec = AudioCodec::IMA_ADPCM;
            hdr.channels = 4;
            hdr.frames = static_cast<uint16_t>(chunk);
            hdr.timestamp_us = steady_now_us();

            ByteWriter w(24 + encoded.size());
            serialize_haptic_audio_packet(hdr, encoded.data(), encoded.size(), w);
            send_udp_payload(w.data());
            offset += chunk;
        }
    });
}

bool HostEngine::start(const HostOptions& opts) {
    stop();
    opts_ = opts;
    {
        std::lock_guard<std::mutex> lk(cfg_mu_);
        override_width_ = opts.override_width;
        override_height_ = opts.override_height;
        sanitize_stream_resolution(override_width_, override_height_);
    }
    host_id_ = load_or_create_host_id();
    {
        std::lock_guard<std::mutex> lk(pin_mu_);
        pin_ = opts.pin.empty() ? load_or_create_host_pin() : opts.pin;
    }

    if (!listener_.listen_on(opts.tcp_port)) {
        log("Failed to listen on TCP port " + std::to_string(opts.tcp_port));
        return false;
    }
    if (!udp_sock_.bind_any(opts.udp_port)) {
        log("Failed to bind UDP port " + std::to_string(opts.udp_port));
        listener_.close();
        return false;
    }
    udp_sock_.configure_buffers(4 * 1024 * 1024, 4 * 1024 * 1024);

    auto disps = capture_ ? capture_->list_displays() : std::vector<RemoteDisplayInfo>{};
    uint16_t w = disps.empty() ? 1920 : disps[0].width;
    uint16_t h = disps.empty() ? 1080 : disps[0].height;
    std::string enc_name = encoder_ ? encoder_->name() : "hw";
    beacon_.start(opts.tcp_port, opts.os_name, enc_name, w, h, host_id_);

    if (clipboard_) {
        clipboard_->start([this](const std::string& text) {
            if (!session_active_) return;
            ByteWriter w;
            w.write_str32(text);
            tcp_ch_.send_msg(TcpMsgType::CLIPBOARD_TEXT, w.data());
        });
    }

    running_ = true;
    accept_thread_ = std::thread(&HostEngine::accept_loop, this);
    if (!opts.relay_server.empty()) {
        relay_thread_ = std::thread(&HostEngine::relay_loop, this);
    }
    return true;
}

void HostEngine::stop() {
    running_ = false;
    listener_.close();
    beacon_.stop();
    {
        std::shared_ptr<TcpSocket> ctrl;
        {
            std::lock_guard<std::mutex> rlk(relay_mu_);
            ctrl = std::move(relay_ctrl_sock_);
        }
        if (ctrl) ctrl->close();
    }
    if (accept_thread_.joinable()) accept_thread_.join();
    if (relay_thread_.joinable()) relay_thread_.join();
    stop_active_session();
    if (clipboard_) clipboard_->stop();
    udp_sock_.close();
}

void HostEngine::accept_loop() {
    while (running_) {
        if (!session_active_) {
            std::lock_guard<std::mutex> slk(session_ctrl_mu_);
            if (!session_active_ && tcp_rx_thread_.joinable()) {
                stop_active_session();
                log("Session ended");
            }
        }
        TcpSocket client = listener_.accept_one(200);
        if (!client.valid()) continue;

        std::string ip = client.peer_ip();
        log("Incoming connection from " + ip);
        run_session(std::move(client));
    }
}

void HostEngine::relay_loop() {
    while (running_) {
        TcpSocket ctrl = TcpSocket::connect_to(opts_.relay_server, opts_.relay_port, 3000);
        if (!ctrl.valid()) {
            for (int i = 0; i < 20 && running_; ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
            continue;
        }

        auto lans = get_local_lan_ips();
        std::string lan_ip = lans.empty() ? std::string("127.0.0.1") : lans[0];
        ByteWriter rw;
        rw.write_str16(opts_.relay_token);
        rw.write_str16(format_remote_id(host_id_));
        rw.write_str16(lan_ip);
        rw.write_u16(opts_.tcp_port);
        rw.write_u16(udp_sock_.local_port());
        if (!send_relay_frame(ctrl, RelayMsgType::HOST_REGISTER, rw.data())) {
            ctrl.close();
            continue;
        }

        RelayMsgType rtype{};
        std::vector<uint8_t> ack_pl;
        if (!recv_relay_frame(ctrl, rtype, ack_pl, 4000) ||
            rtype != RelayMsgType::HOST_REGISTER_ACK) {
            ctrl.close();
            continue;
        }
        ByteReader ar(ack_pl);
        if (ar.read_u8() == 0) {
            log("Relay registration rejected: " + ar.read_str16());
            ctrl.close();
            for (int i = 0; i < 30 && running_; ++i) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
            continue;
        }
        std::string pub_ip = ar.read_str16();
        uint16_t rel_udp_port = ar.read_u16();
        log("Registered on WAN relay " + opts_.relay_server + ":" + std::to_string(opts_.relay_port) +
            " (public=" + pub_ip + ")");

        auto ctrl_ptr = std::make_shared<TcpSocket>(std::move(ctrl));
        {
            std::lock_guard<std::mutex> rlk(relay_mu_);
            relay_ctrl_sock_ = ctrl_ptr;
        }

        std::string last_pub_ip = pub_ip;
        auto send_stun_heartbeat = [&]() {
            if (rel_udp_port == 0 || session_active_.load(std::memory_order_acquire)) return;
            std::string mapped_ip;
            uint16_t mapped_port = 0;
            if (stun_discover_public_endpoint(udp_sock_, opts_.relay_server, rel_udp_port,
                                              mapped_ip, mapped_port, 400)) {
                last_pub_ip = mapped_ip;
                ByteWriter hbw;
                hbw.write_str16(mapped_ip);
                hbw.write_u16(mapped_port);
                send_relay_frame(*ctrl_ptr, RelayMsgType::HOST_HEARTBEAT, hbw.data());
            }
        };
        send_stun_heartbeat();

        auto last_hb = std::chrono::steady_clock::now();
        while (running_) {
            if (!ctrl_ptr->valid()) break;
            bool readable = ctrl_ptr->poll_readable(150);
            auto now = std::chrono::steady_clock::now();
            if (readable) {
                RelayMsgType mt{};
                std::vector<uint8_t> mpl;
                if (!ctrl_ptr->valid() || !recv_relay_frame(*ctrl_ptr, mt, mpl, 2000)) {
                    break;
                }
                if (mt == RelayMsgType::PUNCH_NOTIFY) {
                    ByteReader pr(mpl);
                    uint64_t btok = pr.read_u64();
                    std::string cli_pub_ip = pr.read_str16();
                    uint16_t cli_udp_port = pr.read_u16();
                    uint16_t notify_udp_port = pr.read_u16();
                    std::string cli_lan_ip;
                    uint16_t cli_lan_udp_port = cli_udp_port;
                    if (pr.remaining() > 0) {
                        cli_lan_ip = pr.read_str16();
                        cli_lan_udp_port = (pr.remaining() >= 2) ? pr.read_u16() : cli_udp_port;
                    }
                    if (notify_udp_port == 0) notify_udp_port = rel_udp_port;
                    if (pr.ok() && btok != 0) {
                        Endpoint r_udp = UdpSocket::resolve(opts_.relay_server, notify_udp_port);
                        if (r_udp.valid) {
                            auto seed = pack_relay_udp(btok, nullptr, 0);
                            udp_sock_.send_to(seed.data(), seed.size(), r_udp);
                        }

                        std::vector<Endpoint> punch_targets;
                        if (!cli_pub_ip.empty() && cli_udp_port > 0) {
                            Endpoint direct_cli = UdpSocket::resolve(cli_pub_ip, cli_udp_port);
                            if (direct_cli.valid) punch_targets.push_back(direct_cli);
                        }
                        if (!cli_lan_ip.empty() && cli_lan_ip != cli_pub_ip &&
                            cli_pub_ip == last_pub_ip && cli_lan_udp_port > 0) {
                            Endpoint lan_cli = UdpSocket::resolve(cli_lan_ip, cli_lan_udp_port);
                            if (lan_cli.valid) punch_targets.push_back(lan_cli);
                        }

                        auto fire_punch_burst = [&](int count) {
                            if (punch_targets.empty()) return;
                            ByteWriter pw(12);
                            pw.write_u32(kPunchMagic);
                            pw.write_u64(btok);
                            for (int c = 0; c < count; ++c) {
                                for (const auto& tgt : punch_targets) {
                                    udp_sock_.send_to(pw.data().data(), pw.data().size(), tgt);
                                }
                            }
                        };
                        fire_punch_burst(3);

                        TcpSocket bridge = TcpSocket::connect_to(opts_.relay_server, opts_.relay_port, 4000);
                        if (bridge.valid()) {
                            ByteWriter bw;
                            bw.write_u64(btok);
                            if (send_relay_frame(bridge, RelayMsgType::TCP_BRIDGE_HOST, bw.data())) {
                                RelayMsgType bt{};
                                std::vector<uint8_t> bpl;
                                if (recv_relay_frame(bridge, bt, bpl, 5000) &&
                                    bt == RelayMsgType::TCP_BRIDGE_READY) {
                                    log("Relay TCP bridge ready");
                                    fire_punch_burst(2);
                                    run_session(std::move(bridge), btok, r_udp);
                                }
                            }
                        }
                    }
                }
            } else if (now - last_hb >= std::chrono::seconds(15)) {
                last_hb = now;
                ByteWriter hbw;
                if (rel_udp_port > 0 && !session_active_.load(std::memory_order_acquire)) {
                    std::string mapped_ip;
                    uint16_t mapped_port = 0;
                    if (stun_discover_public_endpoint(udp_sock_, opts_.relay_server, rel_udp_port,
                                                      mapped_ip, mapped_port, 400)) {
                        last_pub_ip = mapped_ip;
                        hbw.write_str16(mapped_ip);
                        hbw.write_u16(mapped_port);
                    }
                }
                if (!ctrl_ptr->valid() ||
                    !send_relay_frame(*ctrl_ptr, RelayMsgType::HOST_HEARTBEAT, hbw.data())) {
                    break;
                }
            }
        }

        {
            std::lock_guard<std::mutex> rlk(relay_mu_);
            if (relay_ctrl_sock_ == ctrl_ptr) {
                relay_ctrl_sock_.reset();
            }
        }
        ctrl_ptr->close();
        for (int i = 0; i < 10 && running_; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    }
}

void HostEngine::stop_active_session() {
    session_active_ = false;
    cancel_transfers_ = true;
    tcp_ch_.close();
    if (video_thread_.joinable()) video_thread_.join();
    if (audio_thread_.joinable()) audio_thread_.join();
    if (udp_rx_thread_.joinable()) udp_rx_thread_.join();
    if (tcp_rx_thread_.joinable()) tcp_rx_thread_.join();
    while (active_transfers_.load() > 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    cancel_transfers_ = false;
    usbip_tunnel_.stop_all();
    usbip_tunnel_.attach_channel(nullptr);
    {
        std::lock_guard<std::mutex> mlk(mic_mu_);
        if (mic_sink_open_ && mic_sink_) mic_sink_->close();
        mic_sink_open_ = false;
        if (mic_dec_open_ && mic_dec_) mic_dec_->close();
        mic_dec_open_ = false;
    }
    if (input_) input_->release_all();
    if (gamepad_) gamepad_->release_all();
    {
        std::lock_guard<std::mutex> lk(haptic_enc_mu_);
        for (uint8_t i = 0; i < kMaxGamepads; ++i) {
            haptic_adpcm_[i].reset();
        }
    }
    privacy_override_solo_ = false;
    if (capture_) {
        capture_->set_privacy_mode(false);
        if (virtual_display_active_.exchange(false)) {
            capture_->destroy_virtual_display();
            log("Destroyed virtual monitor and restored physical layout");
        }
        if (custom_res_applied_.exchange(false)) {
            capture_->restore_resolution();
            log("Restored native host display resolution");
        }
        capture_->end_session();
    }
    file_rx_.clear();
    active_relay_token_.store(0, std::memory_order_release);
    {
        std::lock_guard<std::mutex> rlk(relay_ep_mu_);
        relay_udp_ep_ = Endpoint{};
    }
    {
        std::lock_guard<std::mutex> lk(client_ep_mu_);
        client_udp_ep_ = Endpoint{};
    }
    {
        std::lock_guard<std::mutex> lk(stats_mu_);
        stats_ = {};
    }
}

void HostEngine::run_session(TcpSocket client_sock, uint64_t relay_token, Endpoint relay_endpoint) {
    std::lock_guard<std::mutex> slk(session_ctrl_mu_);
    if (!running_) return;
    SessionCipher tcp_cipher;
    std::string expected_pin = pin();
    uint32_t host_caps = kCapHevc | kCapChroma444 | kCapHdr10 | kCapFec;
    if (audio_enc_) host_caps |= kCapOpus;
    if (mic_sink_) host_caps |= kCapMicPassthrough;
    if (opts_.default_codec == VideoCodec::AV1 || encoder_) host_caps |= kCapAv1;
    if (encoder_) host_caps |= kCapVulkanZeroCopy;

    // A candidate must not disturb the live stream or enumerate a display
    // while the current capture thread is switching modes.
    auto on_authenticated = [this] {
        if (tcp_rx_thread_.joinable()) stop_active_session();
        return displays();
    };
    HandshakeResult hs = perform_host_handshake(
        client_sock, expected_pin, udp_sock_.local_port(),
        get_local_hostname(), on_authenticated, tcp_cipher, opts_.encrypt,
        host_id_, [](const std::string& cid) { return find_trusted_token(cid); }, host_caps);

    if (!hs.ok) {
        log("Handshake rejected (" + client_sock.peer_ip() + "): " + hs.error);
        return;
    }

    if (!running_) return;
    if (relay_token != 0) {
        std::lock_guard<std::mutex> rlk(relay_ep_mu_);
        relay_udp_ep_ = relay_endpoint;
        active_relay_token_.store(relay_token, std::memory_order_release);
    }
    session_id_ = hs.session_id;
    udp_tx_cipher_ = tcp_cipher;
    udp_rx_cipher_ = tcp_cipher;
    udp_tx_seq_ = 1;

    {
        std::lock_guard<std::mutex> lk(cfg_mu_);
        active_cfg_ = hs.config;
        if (active_cfg_.target_fps == 0) active_cfg_.target_fps = opts_.default_fps;
        if (active_cfg_.bitrate_kbps == 0) active_cfg_.bitrate_kbps = opts_.default_bitrate_kbps;
        if (opts_.mute_host_audio) active_cfg_.mute_host_audio = 1;
        abr_.configure(2000, 150000, active_cfg_.bitrate_kbps);
        abr_.reset(active_cfg_.bitrate_kbps);
        cfg_dirty_ = true;
    }
    {
        std::lock_guard<std::mutex> mlk(mic_mu_);
        mic_sink_open_ = false;
        mic_dec_open_ = false;
    }
    client_perms_.store(opts_.default_permissions, std::memory_order_relaxed);
    fec_recovered_.store(0, std::memory_order_relaxed);

    std::string peer_ip = client_sock.peer_ip();
    tcp_ch_.attach(std::move(client_sock), tcp_cipher, opts_.encrypt);
    usbip_tunnel_.attach_channel(&tcp_ch_);
    {
        std::lock_guard<std::mutex> lk(haptic_enc_mu_);
        for (uint8_t i = 0; i < kMaxGamepads; ++i) {
            haptic_adpcm_[i].reset();
        }
    }
    gamepad_hid_out_seq_.store(1, std::memory_order_relaxed);
    haptic_audio_seq_.store(1, std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lk(stats_mu_);
        stats_.client_connected = true;
        stats_.client_addr = peer_ip + " (" + hs.peer_name + ")";
    }

    log("Authenticated client " + hs.peer_name + " (" + peer_ip + ") session=" +
        std::to_string(session_id_) + (hs.used_trusted_token ? " [Trusted Device]" : " [PIN]"));

    if (hs.pair_requested && !hs.used_trusted_token && !hs.client_id.empty()) {
        uint8_t tok_raw[32]{};
        csprng_bytes(tok_raw, sizeof(tok_raw));
        static constexpr char kHex[] = "0123456789abcdef";
        std::string tok;
        tok.reserve(64);
        for (uint8_t b : tok_raw) {
            tok.push_back(kHex[(b >> 4) & 0xF]);
            tok.push_back(kHex[b & 0xF]);
        }
        add_trusted_client(TrustedClient{hs.client_id, hs.peer_name, tok});

        ByteWriter pw;
        pw.write_str16(host_id_);
        pw.write_str16(get_local_hostname());
        pw.write_str16(opts_.os_name);
        pw.write_str16(tok);
        tcp_ch_.send_msg(TcpMsgType::PAIR_GRANT, pw.data());
        log("Paired trusted client: " + hs.peer_name + " (" + hs.client_id.substr(0, 8) + "...)");
    }

    // Frame IDs restart at one, so retransmissions must never cross sessions.
    fragmenter_.reset();
    pending_rtt_us_.store(0, std::memory_order_relaxed);
    if (input_) input_->begin_session();
    session_active_ = true;
    udp_rx_thread_ = std::thread(&HostEngine::udp_rx_loop, this);
    tcp_rx_thread_ = std::thread(&HostEngine::tcp_rx_loop, this);
    video_thread_ = std::thread(&HostEngine::video_loop, this);
    if (opts_.enable_audio && audio_) {
        audio_thread_ = std::thread(&HostEngine::audio_loop, this);
    }
}

void HostEngine::send_udp_payload(const std::vector<uint8_t>& payload) {
    Endpoint ep;
    {
        std::lock_guard<std::mutex> lk(client_ep_mu_);
        ep = client_udp_ep_;
    }
    if (!ep.valid) return;

    std::vector<uint8_t> pkt;
    {
        std::lock_guard<std::mutex> lk(udp_tx_mu_);
        uint64_t seq = udp_tx_seq_.fetch_add(1, std::memory_order_relaxed);
        pkt = build_udp_packet(session_id_, seq, udp_tx_cipher_, opts_.encrypt,
                               payload.data(), payload.size());
    }
    uint64_t rtok = active_relay_token_.load(std::memory_order_acquire);
    if (rtok != 0) {
        Endpoint rel_ep{};
        {
            std::lock_guard<std::mutex> rlk(relay_ep_mu_);
            rel_ep = relay_udp_ep_;
        }
        if (rel_ep.valid && ep.equals(rel_ep)) {
            pkt = pack_relay_udp(rtok, pkt.data(), pkt.size());
        }
    }
    udp_sock_.send_to(pkt.data(), pkt.size(), ep);
    std::lock_guard<std::mutex> lk(stats_mu_);
    ++stats_.packets_sent;
}

void HostEngine::send_display_list(uint16_t active_idx) {
    if (!capture_) return;
    auto disps = capture_->list_displays();
    ByteWriter w;
    w.write_u16(active_idx);
    w.write_u16(static_cast<uint16_t>(disps.size()));
    for (const auto& d : disps) {
        w.write_u16(d.index);
        w.write_i32(d.x);
        w.write_i32(d.y);
        w.write_u16(d.width);
        w.write_u16(d.height);
        w.write_u16(d.refresh_hz);
        w.write_u8(d.is_primary);
        w.write_str16(d.name);
    }
    tcp_ch_.send_msg(TcpMsgType::DISPLAY_LIST, w.data());
}

void HostEngine::video_loop() {
    WinHighResTimerGuard win_timer_guard;
    (void)win_timer_guard;
#ifdef __linux__
    // Reserve only the final fraction of the frame for precise scheduling.
    // A 1.5 ms yield loop consumes nearly 18% of a core at 120 FPS.
    constexpr auto wake_margin = std::chrono::microseconds(200);
    constexpr auto sleep_threshold = wake_margin;
#else
    constexpr auto wake_margin = std::chrono::microseconds(1500);
    constexpr auto sleep_threshold = std::chrono::microseconds(2000);
#endif

    uint32_t cur_w = 0, cur_h = 0, cur_fps = 0, cur_kbps = 0;
    uint16_t cur_disp = 0xFFFF;
    uint16_t applied_req_w = 0, applied_req_h = 0;
    uint16_t applied_v_w = 0, applied_v_h = 0, applied_v_fps = 0;
    uint16_t virtual_disp_idx = 0xFFFF;
    bool applied_v_solo = false;
    bool vdisp_failed_once = false;
    VideoCodec cur_codec = VideoCodec::H264;
    ChromaFormat cur_chroma = ChromaFormat::YUV420;
    ColorDepth cur_depth = ColorDepth::BIT8_SDR;
    EncoderBackendPref cur_backend = EncoderBackendPref::AUTO;
    RateControlMode cur_rc = RateControlMode::CBR;
    uint8_t cur_intra = 0;
    bool encoder_ready = false;

    uint32_t frame_id = 1;
    uint32_t last_cursor_serial = 0;
    auto last_cursor_check = std::chrono::steady_clock::now();

    auto fps_window_start = std::chrono::steady_clock::now();
    auto next_frame_due = fps_window_start;
    uint32_t paced_fps = 0;
    uint32_t fps_counter = 0;
    uint64_t bytes_window = 0;
    uint32_t consecutive_enc_fails = 0;

    while (session_active_ && running_) {
        abr_.on_rtt_sample(pending_rtt_us_.exchange(0, std::memory_order_relaxed));
        StreamConfig cfg;
        uint16_t ov_w = 0, ov_h = 0;
        bool reconfigure = cfg_dirty_.exchange(false);
        {
            std::lock_guard<std::mutex> lk(cfg_mu_);
            cfg = active_cfg_;
            ov_w = override_width_;
            ov_h = override_height_;
        }

        // Apply local policy to both the handshake and live reconfiguration.
        // A peer that disabled FEC must not receive unsolicited parity.
        if (opts_.rc_mode != RateControlMode::CBR) cfg.rc_mode = opts_.rc_mode;
        if (opts_.intra_refresh) cfg.intra_refresh = 1;
        cfg.abr_enabled = opts_.abr_enabled && cfg.abr_enabled && cfg.rc_mode != RateControlMode::CQP;
        if (cfg.fec_mode != FecMode::OFF && opts_.fec_mode != FecMode::AUTO)
            cfg.fec_mode = opts_.fec_mode;

        uint16_t eff_req_w = (ov_w > 0 && ov_h > 0) ? ov_w : cfg.desired_width;
        uint16_t eff_req_h = (ov_w > 0 && ov_h > 0) ? ov_h : cfg.desired_height;
        sanitize_stream_resolution(eff_req_w, eff_req_h);

        uint32_t target_fps = std::clamp<uint32_t>(cfg.target_fps, 15, 144);
        uint8_t eff_mode = (opts_.virtual_display_mode == 0)
                               ? 0
                               : ((cfg.virtual_display_mode <= 2) ? cfg.virtual_display_mode
                                                                  : opts_.virtual_display_mode);
        bool solo = (eff_mode == 2) || (opts_.virtual_display_mode == 2 && eff_mode == 1) ||
                    privacy_override_solo_.load();

        if ((eff_mode == 1 || eff_mode == 2) && capture_ && !vdisp_failed_once) {
            uint16_t req_w = (eff_req_w > 0 && eff_req_h > 0) ? eff_req_w : 1920;
            uint16_t req_h = (eff_req_w > 0 && eff_req_h > 0) ? eff_req_h : 1080;
            if (!virtual_display_active_.load() ||
                req_w != applied_v_w || req_h != applied_v_h ||
                static_cast<uint16_t>(target_fps) != applied_v_fps || solo != applied_v_solo) {
                RemoteDisplayInfo vd_info{};
                if (capture_->ensure_virtual_display(req_w, req_h, static_cast<uint16_t>(target_fps), solo, &vd_info)) {
                    bool was_active = virtual_display_active_.exchange(true);
                    uint16_t prev_vidx = virtual_disp_idx;
                    virtual_disp_idx = vd_info.index;
                    bool select_virt = !was_active || (cur_disp == prev_vidx) || solo;
                    if (select_virt) {
                        capture_->select_display(vd_info.index);
                        cur_disp = vd_info.index;
                        {
                            std::lock_guard<std::mutex> lk(cfg_mu_);
                            active_cfg_.display_index = vd_info.index;
                            cfg.display_index = vd_info.index;
                        }
                        if (input_) {
                            input_->set_display_bounds(vd_info.x, vd_info.y, vd_info.width, vd_info.height);
                        }
                    }
                    applied_v_w = req_w;
                    applied_v_h = req_h;
                    applied_v_fps = static_cast<uint16_t>(target_fps);
                    applied_v_solo = solo;
                    reconfigure = true;
                    send_display_list(cur_disp);
                    log("Virtual monitor active: " + vd_info.name + " " +
                        std::to_string(vd_info.width) + "x" + std::to_string(vd_info.height) + "@" +
                        std::to_string(vd_info.refresh_hz) + "Hz [" + capture_->virtual_display_backend_name() +
                        (solo ? ", Solo]" : ", Extend]"));
                } else if (!virtual_display_active_.load()) {
                    vdisp_failed_once = true;
                    log("Virtual monitor unavailable (" + capture_->virtual_display_backend_name() +
                        ") — falling back to physical display");
                } else {
                    applied_v_w = req_w;
                    applied_v_h = req_h;
                    applied_v_fps = static_cast<uint16_t>(target_fps);
                    applied_v_solo = solo;
                    log("Virtual monitor resize to " + std::to_string(req_w) + "x" +
                        std::to_string(req_h) + " failed; keeping active virtual display");
                }
            }
        } else if (eff_mode == 0 && virtual_display_active_.exchange(false) && capture_) {
            capture_->destroy_virtual_display();
            applied_v_w = 0;
            applied_v_h = 0;
            virtual_disp_idx = 0xFFFF;
            vdisp_failed_once = false;
            cur_disp = 0xFFFF;
            cfg.display_index = 0;
            {
                std::lock_guard<std::mutex> lk(cfg_mu_);
                active_cfg_.display_index = 0;
            }
            send_display_list(0);
            reconfigure = true;
            log("Switched off virtual monitor — using physical display");
        }

        if (cfg.display_index != cur_disp && capture_) {
            if (!capture_->select_display(cfg.display_index)) {
                // A display can disappear during a mode change. Avoid sending
                // stale pictures or applying input bounds to the wrong screen.
                cur_disp = 0xFFFF;
                std::this_thread::sleep_for(std::chrono::milliseconds(250));
                next_frame_due = std::chrono::steady_clock::now();
                continue;
            }
            auto disps = capture_->list_displays();
            for (const auto& d : disps) {
                if (d.index == cfg.display_index && input_) {
                    input_->set_display_bounds(d.x, d.y, d.width, d.height);
                }
            }
            cur_disp = cfg.display_index;
            reconfigure = true;
        }

        if (!virtual_display_active_.load() &&
            (eff_req_w != applied_req_w || eff_req_h != applied_req_h) && capture_) {
            if (eff_req_w > 0 && eff_req_h > 0) {
                if (capture_->set_resolution(eff_req_w, eff_req_h)) {
                    custom_res_applied_ = true;
                    log("Matched host display resolution -> " +
                        std::to_string(eff_req_w) + "x" + std::to_string(eff_req_h));
                }
            } else if (custom_res_applied_.exchange(false)) {
                capture_->restore_resolution();
                log("Restored native host display resolution");
            }
            auto disps = capture_->list_displays();
            for (const auto& d : disps) {
                if (d.index == cur_disp && input_) {
                    input_->set_display_bounds(d.x, d.y, d.width, d.height);
                }
            }
            send_display_list(cur_disp);
            applied_req_w = eff_req_w;
            applied_req_h = eff_req_h;
            reconfigure = true;
        }

        auto frame_interval = std::chrono::microseconds(1000000 / target_fps);
        if (target_fps != paced_fps) {
            paced_fps = target_fps;
            next_frame_due = std::chrono::steady_clock::now();
        }

        CapturedFrame cf;
        uint64_t t_cap0 = steady_now_us();
        if (!capture_ || !capture_->capture_frame(cf)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(4));
            next_frame_due = std::chrono::steady_clock::now();
            continue;
        }
        uint64_t t_cap1 = steady_now_us();

        EncoderBackendPref eff_backend = (opts_.encoder_pref != EncoderBackendPref::AUTO)
                                             ? opts_.encoder_pref
                                             : cfg.encoder_pref;
        uint32_t eff_kbps = std::clamp<uint32_t>(cfg.bitrate_kbps, 2000, 150000);
        if (cfg.abr_enabled && !reconfigure && eff_kbps == cur_kbps && abr_.target_kbps() > 0) {
            eff_kbps = std::min(eff_kbps, abr_.target_kbps());
        } else if (reconfigure || eff_kbps != cur_kbps) {
            abr_.configure(2000, eff_kbps, eff_kbps);
        }

        if (cf.width != cur_w || cf.height != cur_h ||
            target_fps != cur_fps || cfg.bitrate_kbps != cur_kbps ||
            cfg.video_codec != cur_codec || cfg.chroma != cur_chroma ||
            cfg.color_depth != cur_depth || eff_backend != cur_backend ||
            cfg.rc_mode != cur_rc || cfg.intra_refresh != cur_intra ||
            !encoder_ready || reconfigure) {
            if ((cf.width != cur_w || cf.height != cur_h) && capture_) {
                auto disps = capture_->list_displays();
                for (const auto& d : disps) {
                    if (d.index == cur_disp && input_) {
                        input_->set_display_bounds(d.x, d.y, d.width, d.height);
                    }
                }
                send_display_list(cur_disp);
            }
            if (encoder_) {
                VideoEncodeConfig ecfg;
                ecfg.width = cf.width;
                ecfg.height = cf.height;
                ecfg.fps = target_fps;
                ecfg.bitrate_kbps = eff_kbps;
                ecfg.codec = cfg.video_codec;
                ecfg.prefer_hw = opts_.prefer_hw;
                ecfg.chroma = cfg.chroma;
                ecfg.color_depth = cfg.color_depth;
                ecfg.backend_pref = eff_backend;
                ecfg.rc_mode = cfg.rc_mode;
                ecfg.intra_refresh = (cfg.intra_refresh != 0);
                ecfg.preset = cfg.preset;

                encoder_ready = encoder_->init(ecfg);
                if (encoder_ready) {
                    cur_w = cf.width;
                    cur_h = cf.height;
                    cur_fps = target_fps;
                    cur_kbps = cfg.bitrate_kbps;
                    cur_codec = cfg.video_codec;
                    cur_chroma = cfg.chroma;
                    cur_depth = cfg.color_depth;
                    cur_backend = eff_backend;
                    cur_rc = cfg.rc_mode;
                    cur_intra = cfg.intra_refresh;
                    encoder_->force_keyframe();
                    beacon_.update_info(encoder_->name(), static_cast<uint16_t>(cur_w), static_cast<uint16_t>(cur_h));
                    log("Encoder active: " + encoder_->name() + " " +
                        std::to_string(cur_w) + "x" + std::to_string(cur_h) + "@" +
                        std::to_string(cur_fps) + "fps " + std::to_string(eff_kbps) + "kbps");
                }
            }
        }

        if (encoder_ready) {
            // Check UDP client bound before flooding fragments
            bool has_udp = false;
            {
                std::lock_guard<std::mutex> lk(client_ep_mu_);
                has_udp = client_udp_ep_.valid;
            }

            if (has_udp) {
                EncodedPacket epkt;
                uint64_t t_enc0 = steady_now_us();
                bool ok = encoder_->encode(cf, epkt);
                uint64_t t_enc1 = steady_now_us();
                if (capture_) {
                    if (ok) {
                        capture_->set_zero_copy_consumer(encoder_->is_zero_copy());
                    } else if (!cf.bgra_data && cf.dmabuf_fd >= 0) {
                        capture_->set_zero_copy_consumer(false);
                    }
                }

                if (ok && !epkt.data.empty()) {
                    consecutive_enc_fails = 0;
                    uint8_t vflags = video_flags_from_codec(epkt.codec);
                    if (epkt.is_keyframe) vflags |= kVideoFlagKeyframe;
                    if (epkt.color_depth == ColorDepth::BIT10_HDR) vflags |= kVideoFlagHdr10;
                    if (epkt.chroma == ChromaFormat::YUV444) vflags |= kVideoFlag444;
                    if (epkt.intra_refresh) vflags |= kVideoFlagIntraRefresh;

                    uint32_t this_fid = frame_id++;
                    auto frags = fragmenter_.fragment_frame(this_fid, vflags,
                                                            cf.capture_ts_us,
                                                            epkt.data.data(), epkt.data.size());
                    // Micro-pace large keyframes over Wi-Fi without OS sleep_for (Windows default 15.6ms timer)
                    size_t sent_in_burst = 0;
                    bool pace = frags.size() > 16;
                    for (const auto& f : frags) {
                        send_udp_payload(f);
                        if (pace && ++sent_in_burst >= 12) {
                            sent_in_burst = 0;
                            uint64_t spin_until = steady_now_us() + 60;
                            while (steady_now_us() < spin_until) {
                                std::this_thread::yield();
                            }
                        }
                    }

                    const uint8_t fec_parity = abr_.recommended_fec_parity(frags.size(), cfg.fec_mode);
                    if (fec_parity > 0) {
                        auto fec_pkts = fragmenter_.generate_fec_packets(
                            this_fid, vflags, cf.capture_ts_us, frags, fec_parity);
                        for (const auto& fp : fec_pkts) {
                            send_udp_payload(fp);
                        }
                    }

                    bytes_window += epkt.data.size();
                    ++fps_counter;

                    uint64_t tot_pkts = 0;
                    uint64_t tot_retr = 0;
                    {
                        std::lock_guard<std::mutex> lk(stats_mu_);
                        ++stats_.frames_captured;
                        ++stats_.frames_encoded;
                        stats_.capture_us = static_cast<uint32_t>(t_cap1 - t_cap0);
                        stats_.encode_us = static_cast<uint32_t>(t_enc1 - t_enc0);
                        stats_.width = static_cast<uint16_t>(cur_w);
                        stats_.height = static_cast<uint16_t>(cur_h);
                        stats_.encoder_name = encoder_->name();
                        stats_.active_chroma = epkt.chroma;
                        stats_.active_color_depth = epkt.color_depth;
                        stats_.zero_copy_active = encoder_->is_zero_copy();
                        stats_.jitter_us = abr_.jitter_us();
                        stats_.packet_loss_permille = abr_.loss_permille();
                        stats_.abr_target_kbps = cfg.abr_enabled ? abr_.target_kbps() : 0;
                        tot_pkts = stats_.packets_sent;
                        tot_retr = stats_.packet_retransmits;
                    }
                    const bool abr_changed = abr_.on_tx_stats(tot_pkts, tot_retr, steady_now_us());
                    if (cfg.abr_enabled && abr_changed && encoder_) {
                        encoder_->set_bitrate(abr_.target_kbps());
                    }
                } else if (!ok) {
                    if (++consecutive_enc_fails >= 5) {
                        log("Encoder failed 5 consecutive frames — reinitializing");
                        encoder_ready = false;
                        consecutive_enc_fails = 0;
                        std::this_thread::sleep_for(std::chrono::milliseconds(50));
                    }
                }
            }
        }

        // Query cursor shape at ~30Hz and send over reliable TCP if changed
        auto now = std::chrono::steady_clock::now();
        if (now - last_cursor_check >= std::chrono::milliseconds(33)) {
            last_cursor_check = now;
            CursorImage cur;
            if (capture_->query_cursor(cur, last_cursor_serial)) {
                ByteWriter cw(16 + cur.rgba.size());
                cw.write_u16(cur.width);
                cw.write_u16(cur.height);
                cw.write_u16(cur.hot_x);
                cw.write_u16(cur.hot_y);
                cw.write_u8(cur.visible ? 1 : 0);
                cw.write_bytes(cur.rgba.data(), cur.rgba.size());
                tcp_ch_.send_msg(TcpMsgType::CURSOR_SHAPE, cw.data());
            }
        }

        if (now - fps_window_start >= std::chrono::seconds(1)) {
            double secs = std::chrono::duration<double>(now - fps_window_start).count();
            std::lock_guard<std::mutex> lk(stats_mu_);
            stats_.current_fps = static_cast<uint32_t>(fps_counter / secs + 0.5);
            stats_.bitrate_kbps = static_cast<uint32_t>((bytes_window * 8.0) / (secs * 1000.0));
            fps_counter = 0;
            bytes_window = 0;
            fps_window_start = now;
        }

        next_frame_due += frame_interval;
        auto after_frame = std::chrono::steady_clock::now();
        if (next_frame_due > after_frame) {
            auto rem = next_frame_due - after_frame;
            if (rem > sleep_threshold) {
                std::this_thread::sleep_until(next_frame_due - wake_margin);
            }
            while (std::chrono::steady_clock::now() < next_frame_due) {
                std::this_thread::yield();
            }
        } else if (after_frame - next_frame_due > frame_interval * 2) {
            next_frame_due = after_frame;
        }
    }
}

void HostEngine::audio_loop() {
    if (!audio_->init(48000, 2)) {
        log("Audio capture init failed; continuing without audio");
        return;
    }

    constexpr size_t kFrames = 480; // 10ms @ 48kHz
    std::vector<int16_t> pcm(kFrames * 2);
    std::vector<uint8_t> opus_pkt;
    ImaAdpcmEncoder adpcm;
    uint32_t audio_seq = 1;
    bool host_muted = false;
    bool opus_ready = false;
    uint16_t opus_kbps = 0;

    while (session_active_ && running_) {
        StreamConfig cfg;
        {
            std::lock_guard<std::mutex> lk(cfg_mu_);
            cfg = active_cfg_;
        }

        const bool want_mute = (cfg.mute_host_audio != 0);
        if (want_mute != host_muted) {
            audio_->set_host_speakers_muted(want_mute);
            host_muted = want_mute;
            log(std::string("Host speakers ") + (want_mute ? "muted cleanly" : "unmuted"));
        }

        if (!audio_->read_frames(pcm.data(), kFrames)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continue;
        }

        if ((client_perms_.load(std::memory_order_relaxed) & kPermAudio) == 0) continue;
        if (!cfg.audio_enabled || cfg.audio_codec == AudioCodec::NONE) continue;

        bool has_udp = false;
        {
            std::lock_guard<std::mutex> lk(client_ep_mu_);
            has_udp = client_udp_ep_.valid;
        }
        if (!has_udp) continue;

        AudioCodec wire_codec = cfg.audio_codec;
        bool encoded_opus = false;
        if (wire_codec == AudioCodec::OPUS) {
            uint16_t target_kbps = cfg.audio_bitrate_kbps ? cfg.audio_bitrate_kbps : 128;
            if (!opus_ready && audio_enc_) {
                opus_ready = audio_enc_->init(48000, 2, target_kbps, false);
                opus_kbps = target_kbps;
            } else if (opus_ready && audio_enc_ && target_kbps != opus_kbps) {
                audio_enc_->set_bitrate(target_kbps);
                opus_kbps = target_kbps;
            }
            if (opus_ready && audio_enc_ && audio_enc_->encode(pcm.data(), kFrames, opus_pkt) &&
                !opus_pkt.empty()) {
                encoded_opus = true;
            } else {
                // Honest wire header fallback if Opus is unavailable or fails on this build
                wire_codec = AudioCodec::IMA_ADPCM;
            }
        }

        ByteWriter w;
        w.write_u8(static_cast<uint8_t>(UdpMsgType::UDP_AUDIO));
        w.write_u32(audio_seq++);
        w.write_u8(static_cast<uint8_t>(wire_codec));
        w.write_u16(static_cast<uint16_t>(kFrames));
        w.write_u64(steady_now_us());
        if (encoded_opus) {
            w.write_bytes(opus_pkt.data(), opus_pkt.size());
        } else if (wire_codec == AudioCodec::IMA_ADPCM) {
            auto enc = adpcm.encode(pcm.data(), kFrames);
            w.write_bytes(enc.data(), enc.size());
        } else {
            w.write_bytes(pcm.data(), pcm.size() * sizeof(int16_t));
        }
        send_udp_payload(w.data());
    }
    if (host_muted) {
        audio_->set_host_speakers_muted(false);
    }
    if (audio_enc_) audio_enc_->close();
    audio_->close();
}

void HostEngine::udp_rx_loop() {
    uint8_t buf[2048];
    std::vector<uint8_t> payload;
    MouseMotionOrder motion;
    auto last_pli = std::chrono::steady_clock::time_point{};

    while (session_active_ && running_) {
        Endpoint src;
        int n = udp_sock_.recv_from(buf, sizeof(buf), src, 20);
        if (n <= 0) continue;

        bool has_abs_move = false;
        float abs_x = 0.0f, abs_y = 0.0f;
        bool has_rel_move = false;
        float rel_dx = 0.0f, rel_dy = 0.0f;

        do {
            const uint8_t* raw_ptr = buf;
            size_t raw_len = static_cast<size_t>(n);
            uint64_t relay_token = 0;

            // Handle hole-punch probes or blind relay envelopes transparently
            if (raw_len >= 12) {
                uint32_t magic = static_cast<uint32_t>(raw_ptr[0]) |
                                 (static_cast<uint32_t>(raw_ptr[1]) << 8) |
                                 (static_cast<uint32_t>(raw_ptr[2]) << 16) |
                                 (static_cast<uint32_t>(raw_ptr[3]) << 24);
                if (magic == kPunchMagic) {
                    udp_sock_.send_to(raw_ptr, 12, src);
                    continue;
                }
                const uint8_t* inner = nullptr;
                size_t inner_len = 0;
                if (unpack_relay_udp(raw_ptr, raw_len, relay_token, inner, inner_len)) {
                    if (inner_len == 0 || relay_token != active_relay_token_.load(std::memory_order_acquire)) continue;
                    raw_ptr = inner;
                    raw_len = inner_len;
                }
            }

            if (!parse_udp_packet(raw_ptr, raw_len, session_id_,
                                  udp_rx_cipher_, opts_.encrypt, payload)) {
                continue;
            }
            if (payload.empty()) continue;

            ByteReader r(payload);
            auto mtype = static_cast<UdpMsgType>(r.read_u8());

            switch (mtype) {
                case UdpMsgType::UDP_BIND: {
                    // Delayed packets from an old bridge cannot change the
                    // current route. Update it only on a valid session bind.
                    if (relay_token != 0) {
                        std::lock_guard<std::mutex> rlk(relay_ep_mu_);
                        relay_udp_ep_ = src;
                    }
                    bool first = false;
                    {
                        std::lock_guard<std::mutex> lk(client_ep_mu_);
                        if (!client_udp_ep_.equals(src)) {
                            first = true;
                            client_udp_ep_ = src;
                        }
                    }
                    if (first && encoder_) {
                        encoder_->force_keyframe();
                        log("UDP media bound to " + src.ip_string() + ":" + std::to_string(src.port()));
                    }
                    break;
                }
                case UdpMsgType::UDP_MOUSE_MOVE: {
                    const uint32_t seq = r.read_u32();
                    const bool relative = (r.read_u8() & kMouseFlagRelative) != 0;
                    float x = r.read_f32();
                    float y = r.read_f32();
                    if (r.ok() && input_ && std::isfinite(x) && std::isfinite(y) &&
                        (client_perms_.load(std::memory_order_relaxed) & kPermInput) != 0 &&
                        motion.accept(seq, relative)) {
                        if (relative) {
                            if (has_abs_move) {
                                input_->inject_mouse_move(abs_x, abs_y, false);
                                has_abs_move = false;
                            }
                            rel_dx += x;
                            rel_dy += y;
                            has_rel_move = true;
                        } else {
                            if (has_rel_move) {
                                input_->inject_mouse_move(rel_dx, rel_dy, true);
                                rel_dx = 0.0f;
                                rel_dy = 0.0f;
                                has_rel_move = false;
                            }
                            has_abs_move = true;
                            abs_x = x;
                            abs_y = y;
                        }
                    }
                    break;
                }
                case UdpMsgType::UDP_VIDEO_NACK: {
                    uint32_t fid = r.read_u32();
                    uint16_t base = r.read_u16();
                    uint64_t mask = r.read_u64();
                    if (r.ok()) {
                        auto retr = fragmenter_.get_nack_retransmits(fid, base, mask);
                        for (const auto& f : retr) {
                            send_udp_payload(f);
                            std::lock_guard<std::mutex> lk(stats_mu_);
                            ++stats_.packet_retransmits;
                        }
                    }
                    break;
                }
                case UdpMsgType::UDP_PLI: {
                    auto now = std::chrono::steady_clock::now();
                    if (encoder_ && now - last_pli >= std::chrono::milliseconds(150)) {
                        last_pli = now;
                        encoder_->force_keyframe();
                    }
                    break;
                }
                case UdpMsgType::UDP_GAMEPAD_STATE: {
                    GamepadState gs;
                    if (parse_gamepad_state(r, gs) && gamepad_ &&
                        (client_perms_.load(std::memory_order_relaxed) & kPermGamepad) != 0) {
                        if ((gs.flags & GP_STATE_HAS_RAW_HID) != 0 && !gs.raw_hid_report.empty()) {
                            gamepad_->on_gamepad_raw_hid_in(gs.slot, gs.raw_hid_report.data(),
                                                            gs.raw_hid_report.size());
                        } else {
                            gamepad_->on_gamepad_state(gs);
                        }
                    }
                    break;
                }
                case UdpMsgType::UDP_MIC_AUDIO: {
                    (void)r.read_u32(); // seq
                    auto mcodec = static_cast<AudioCodec>(r.read_u8());
                    uint16_t frames = r.read_u16();
                    (void)r.read_u64(); // ts_us
                    uint8_t mic_on = 0;
                    {
                        std::lock_guard<std::mutex> lk(cfg_mu_);
                        mic_on = active_cfg_.mic_enabled;
                    }
                    if (r.ok() && mic_on && frames > 0 && frames <= 2880 &&
                        (client_perms_.load(std::memory_order_relaxed) & kPermMic) != 0) {
                        std::lock_guard<std::mutex> mlk(mic_mu_);
                        if (mic_sink_) {
                            if (!mic_sink_open_) {
                                mic_sink_open_ = mic_sink_->init(48000, 1);
                            }
                            if (mic_sink_open_) {
                                if (mcodec == AudioCodec::OPUS && mic_dec_) {
                                    if (!mic_dec_open_) {
                                        mic_dec_open_ = mic_dec_->init(48000, 1);
                                    }
                                    std::vector<int16_t> mpcm;
                                    if (mic_dec_open_ &&
                                        mic_dec_->decode(r.ptr(), r.remaining(), frames, mpcm) &&
                                        !mpcm.empty()) {
                                        mic_sink_->write_frames(mpcm.data(), mpcm.size());
                                    }
                                } else if (mcodec == AudioCodec::PCM16 &&
                                           r.remaining() >= static_cast<size_t>(frames) * sizeof(int16_t)) {
                                    mic_sink_->write_frames(
                                        reinterpret_cast<const int16_t*>(r.ptr()), frames);
                                }
                            }
                        }
                    }
                    break;
                }
                default:
                    break;
            }
        } while ((n = udp_sock_.recv_from_nowait(buf, sizeof(buf), src)) > 0);

        if (has_rel_move && input_) {
            input_->inject_mouse_move(rel_dx, rel_dy, true);
        }
        if (has_abs_move && input_) {
            input_->inject_mouse_move(abs_x, abs_y, false);
        }
    }
}

void HostEngine::tcp_rx_loop() {
    while (session_active_ && running_) {
        if (!tcp_ch_.poll_readable(50)) continue;

        TcpMsgType type{};
        uint8_t flags = 0;
        std::vector<uint8_t> payload;
        if (!tcp_ch_.recv_msg(type, payload, flags, 2000)) {
            log("Control channel closed by client");
            session_active_ = false;
            break;
        }

        ByteReader r(payload);
        switch (type) {
            case TcpMsgType::INPUT_KEY: {
                uint16_t hid = r.read_u16();
                uint8_t down = r.read_u8();
                uint16_t mods = r.read_u16();
                if (r.ok() && input_ &&
                    (client_perms_.load(std::memory_order_relaxed) & kPermInput) != 0) {
                    input_->inject_key(hid, down != 0, mods);
                }
                break;
            }
            case TcpMsgType::INPUT_MOUSE_BUTTON: {
                uint8_t btn = r.read_u8();
                uint8_t down = r.read_u8();
                float nx = r.read_f32();
                float ny = r.read_f32();
                if (r.ok() && input_ &&
                    (client_perms_.load(std::memory_order_relaxed) & kPermInput) != 0) {
                    input_->inject_mouse_button(btn, down != 0, nx, ny);
                }
                break;
            }
            case TcpMsgType::INPUT_MOUSE_WHEEL: {
                float dx = r.read_f32();
                float dy = r.read_f32();
                if (r.ok() && input_ &&
                    (client_perms_.load(std::memory_order_relaxed) & kPermInput) != 0) {
                    input_->inject_mouse_wheel(dx, dy);
                }
                break;
            }
            case TcpMsgType::GAMEPAD_CONNECT: {
                GamepadInfo info;
                if (parse_gamepad_info(r, info) &&
                    (client_perms_.load(std::memory_order_relaxed) & kPermGamepad) != 0) {
                    log("Gamepad connected (slot=" + std::to_string(info.slot) +
                        ", name=" + info.name + ")");
                    if (gamepad_) gamepad_->on_gamepad_connect(info);
                }
                break;
            }
            case TcpMsgType::GAMEPAD_DISCONNECT: {
                uint8_t slot = r.read_u8();
                if (r.ok() && (client_perms_.load(std::memory_order_relaxed) & kPermGamepad) != 0) {
                    log("Gamepad disconnected (slot=" + std::to_string(slot) + ")");
                    if (gamepad_) gamepad_->on_gamepad_disconnect(slot);
                }
                break;
            }
            case TcpMsgType::USBIP_TUNNEL_OPEN: {
                usbip_tunnel_.on_tunnel_open(payload.data(), payload.size());
                break;
            }
            case TcpMsgType::USBIP_TUNNEL_DATA: {
                usbip_tunnel_.on_tunnel_data(payload.data(), payload.size());
                break;
            }
            case TcpMsgType::USBIP_TUNNEL_CLOSE: {
                usbip_tunnel_.on_tunnel_close(payload.data(), payload.size());
                break;
            }
            case TcpMsgType::STREAM_CONFIG: {
                std::lock_guard<std::mutex> lk(cfg_mu_);
                active_cfg_.display_index = r.read_u16();
                active_cfg_.target_fps = r.read_u16();
                active_cfg_.bitrate_kbps = r.read_u32();
                active_cfg_.video_codec = static_cast<VideoCodec>(r.read_u8());
                active_cfg_.audio_codec = static_cast<AudioCodec>(r.read_u8());
                active_cfg_.audio_enabled = r.read_u8();
                active_cfg_.low_latency_mode = r.read_u8();
                if (r.remaining() >= 4) {
                    active_cfg_.desired_width = r.read_u16();
                    active_cfg_.desired_height = r.read_u16();
                }
                if (r.remaining() >= 1) {
                    active_cfg_.virtual_display_mode = r.read_u8();
                }
                read_stream_config_v2_ext(r, active_cfg_);
                cfg_dirty_ = true;
                break;
            }
            case TcpMsgType::REQUEST_IDR: {
                if (encoder_) encoder_->force_keyframe();
                break;
            }
            case TcpMsgType::PING: {
                uint64_t client_ts = r.read_u64();
                if (r.remaining() >= 4) {
                    uint32_t reported_rtt = r.read_u32();
                    if (reported_rtt > 0) pending_rtt_us_.store(reported_rtt, std::memory_order_relaxed);
                }
                HostStats st = stats();
                ByteWriter pw;
                pw.write_u64(client_ts);
                pw.write_u32(st.current_fps);
                pw.write_u32(st.encode_us);
                pw.write_u32(st.bitrate_kbps);
                pw.write_u16(0x5632); // "V2" telemetry marker
                pw.write_u32(st.capture_us);
                pw.write_u32(st.jitter_us);
                pw.write_u32(st.packet_loss_permille);
                pw.write_u32(st.abr_target_kbps);
                pw.write_u8(st.zero_copy_active ? 1 : 0);
                pw.write_str16(st.encoder_name);
                tcp_ch_.send_msg(TcpMsgType::PONG, pw.data());
                break;
            }
            case TcpMsgType::PRIVACY_MODE: {
                uint8_t on = r.read_u8();
                if (r.ok() && capture_) {
                    if (virtual_display_active_.load()) {
                        privacy_override_solo_ = (on != 0);
                        cfg_dirty_ = true;
                    } else {
                        capture_->set_privacy_mode(on != 0);
                    }
                }
                break;
            }
            case TcpMsgType::CLIPBOARD_TEXT: {
                std::string text = r.read_str32();
                if (r.ok() && clipboard_ &&
                    (client_perms_.load(std::memory_order_relaxed) & kPermClipboard) != 0) {
                    clipboard_->set_text(text);
                }
                break;
            }
            case TcpMsgType::FILE_OFFER: {
                if ((client_perms_.load(std::memory_order_relaxed) & kPermFiles) == 0) break;
                uint32_t tid = r.read_u32();
                uint64_t sz = r.read_u64();
                std::string fname = r.read_str16();
                std::string dest_dir = (r.remaining() >= 2) ? r.read_str16() : "";
                if (r.ok()) {
                    std::string base_name = std::filesystem::path(fname).filename().string();
                    if (base_name.empty()) base_name = "incoming_file";
                    {
                        std::lock_guard<std::mutex> lk(rx_meta_mu_);
                        FileTransferEvent meta;
                        meta.transfer_id = tid;
                        meta.filename = base_name;
                        meta.full_path = dest_dir.empty() ? default_downloads_dir() : dest_dir;
                        meta.incoming = true;
                        meta.total_bytes = sz;
                        rx_meta_[tid] = meta;
                    }
                    if (on_file_transfer) {
                        FileTransferEvent ev;
                        ev.transfer_id = tid;
                        ev.filename = base_name;
                        ev.full_path = dest_dir.empty() ? default_downloads_dir() : dest_dir;
                        ev.incoming = true;
                        ev.bytes_done = 0;
                        ev.total_bytes = sz;
                        on_file_transfer(ev);
                    }
                    file_rx_.on_offer(
                        tid, fname, sz, dest_dir,
                        [this, tid, base_name](uint32_t, uint64_t done, uint64_t tot) {
                            if (on_file_transfer) {
                                FileTransferEvent ev;
                                ev.transfer_id = tid;
                                ev.filename = base_name;
                                ev.incoming = true;
                                ev.bytes_done = done;
                                ev.total_bytes = tot;
                                on_file_transfer(ev);
                            }
                        });
                }
                break;
            }
            case TcpMsgType::FILE_CHUNK: {
                uint32_t tid = r.read_u32();
                uint64_t off = r.read_u64();
                if (r.ok()) file_rx_.on_chunk(tid, off, r.ptr(), r.remaining());
                break;
            }
            case TcpMsgType::FILE_DONE: {
                uint32_t tid = r.read_u32();
                uint8_t digest[32]{};
                r.read_bytes(digest, 32);
                std::string saved;
                if (r.ok()) {
                    bool ok = file_rx_.on_done(tid, digest, saved);
                    FileTransferEvent meta;
                    {
                        std::lock_guard<std::mutex> lk(rx_meta_mu_);
                        auto it = rx_meta_.find(tid);
                        if (it != rx_meta_.end()) {
                            meta = it->second;
                            rx_meta_.erase(it);
                        }
                    }
                    if (ok) {
                        log("File received: " + saved);
                        if (on_file_received) on_file_received(saved);
                        ByteWriter aw;
                        aw.write_u32(tid);
                        aw.write_u8(1);
                        aw.write_str16(saved);
                        tcp_ch_.send_msg(TcpMsgType::FILE_ACK, aw.data());
                    }
                    if (on_file_transfer) {
                        meta.transfer_id = tid;
                        meta.incoming = true;
                        if (!saved.empty()) {
                            meta.full_path = saved;
                            meta.filename = std::filesystem::path(saved).filename().string();
                        }
                        meta.bytes_done = ok ? meta.total_bytes : meta.bytes_done;
                        meta.completed = ok;
                        meta.failed = !ok;
                        on_file_transfer(meta);
                    }
                }
                break;
            }
            case TcpMsgType::FS_LIST_REQ: {
                std::string req_path = r.read_str16();
                if (!r.ok()) break;
                std::string resolved, err;
                std::vector<FsEntry> entries;
                bool ok = list_directory_entries(req_path, resolved, entries, err);
                ByteWriter lw;
                lw.write_u8(ok ? 1 : 0);
                lw.write_str16(ok ? resolved : err);
                lw.write_u32(static_cast<uint32_t>(entries.size()));
                for (const auto& e : entries) {
                    lw.write_str16(e.name);
                    lw.write_u8(e.is_dir ? 1 : 0);
                    lw.write_u64(e.size);
                    lw.write_u64(e.mtime);
                }
                tcp_ch_.send_msg(TcpMsgType::FS_LIST_RESP, lw.data());
                break;
            }
            case TcpMsgType::FS_MKDIR_REQ: {
                std::string dir_path = r.read_str16();
                if (!r.ok()) break;
                std::error_code ec;
                bool ok = !dir_path.empty() && std::filesystem::create_directories(dir_path, ec);
                ByteWriter rw;
                rw.write_u8(ok ? 1 : 0);
                rw.write_str16(ok ? "Folder created" : ec.message());
                tcp_ch_.send_msg(TcpMsgType::FS_OP_RESP, rw.data());
                break;
            }
            case TcpMsgType::FS_DELETE_REQ: {
                std::string target_path = r.read_str16();
                if (!r.ok()) break;
                std::error_code ec;
                bool ok = !target_path.empty() && target_path != "/" &&
                          (std::filesystem::remove_all(target_path, ec) > 0) && !ec;
                ByteWriter rw;
                rw.write_u8(ok ? 1 : 0);
                rw.write_str16(ok ? "Deleted" : (ec ? ec.message() : "Not found"));
                tcp_ch_.send_msg(TcpMsgType::FS_OP_RESP, rw.data());
                break;
            }
            case TcpMsgType::FS_DOWNLOAD_REQ: {
                uint32_t tid = r.read_u32();
                std::string remote_path = r.read_str16();
                if (!r.ok() || remote_path.empty()) break;
                std::error_code ec;
                uint64_t fsz = std::filesystem::file_size(remote_path, ec);
                if (ec) fsz = 0;
                std::string bname = std::filesystem::path(remote_path).filename().string();
                if (on_file_transfer) {
                    FileTransferEvent ev;
                    ev.transfer_id = tid;
                    ev.filename = bname;
                    ev.full_path = remote_path;
                    ev.incoming = false;
                    ev.bytes_done = 0;
                    ev.total_bytes = fsz;
                    on_file_transfer(ev);
                }
                active_transfers_.fetch_add(1);
                std::thread([this, tid, remote_path, bname, fsz]() {
                    uint64_t last_done = 0;
                    bool ok = send_file_over_channel(
                        tcp_ch_, tid, remote_path, "",
                        [this, tid, remote_path, bname, &last_done](uint32_t, uint64_t done, uint64_t tot) {
                            last_done = done;
                            if (on_file_transfer) {
                                FileTransferEvent ev;
                                ev.transfer_id = tid;
                                ev.filename = bname;
                                ev.full_path = remote_path;
                                ev.incoming = false;
                                ev.bytes_done = done;
                                ev.total_bytes = tot;
                                on_file_transfer(ev);
                            }
                        },
                        &cancel_transfers_);
                    if (!ok && session_active_) {
                        ByteWriter aw;
                        aw.write_u32(tid);
                        aw.write_u8(0);
                        aw.write_str16("Failed to read " + remote_path);
                        tcp_ch_.send_msg(TcpMsgType::FILE_ACK, aw.data());
                    }
                    if (on_file_transfer) {
                        FileTransferEvent ev;
                        ev.transfer_id = tid;
                        ev.filename = bname;
                        ev.full_path = remote_path;
                        ev.incoming = false;
                        ev.bytes_done = ok ? fsz : last_done;
                        ev.total_bytes = fsz;
                        ev.completed = ok;
                        ev.failed = !ok;
                        on_file_transfer(ev);
                    }
                    active_transfers_.fetch_sub(1);
                }).detach();
                break;
            }
            case TcpMsgType::DIAGNOSTICS_REQ: {
                HostStats st = stats();
                char jbuf[512];
                std::snprintf(
                    jbuf, sizeof(jbuf),
                    "{\"version\":\"2.0.0\",\"encoder\":\"%s\",\"fps\":%u,"
                    "\"capture_us\":%u,\"encode_us\":%u,\"bitrate_kbps\":%u,"
                    "\"abr_kbps\":%u,\"loss_permille\":%u,\"fec_recovered\":%llu,"
                    "\"zero_copy\":%s,\"permissions\":%u}",
                    st.encoder_name.c_str(), st.current_fps, st.capture_us, st.encode_us,
                    st.bitrate_kbps, st.abr_target_kbps, st.packet_loss_permille,
                    static_cast<unsigned long long>(st.fec_recovered),
                    st.zero_copy_active ? "true" : "false",
                    client_perms_.load(std::memory_order_relaxed));
                ByteWriter dw;
                dw.write_str32(std::string(jbuf));
                tcp_ch_.send_msg(TcpMsgType::DIAGNOSTICS_RESP, dw.data());
                break;
            }
            case TcpMsgType::DISCONNECT: {
                session_active_ = false;
                break;
            }
            default:
                break;
        }
    }
}

} // namespace novadesk
