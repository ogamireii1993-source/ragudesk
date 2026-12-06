#include "sdl3_client.hpp"

#include "../../core/audio_codec.hpp"
#include "../../core/gamepad_protocol.hpp"
#include "../../core/net_socket.hpp"
#include "../../core/session.hpp"
#include "../../core/trust_store.hpp"
#include "../../core/video_transport.hpp"
#include "ffmpeg_decoder.hpp"
#include "linux_gamepad_client.hpp"
#include "pulse_audio.hpp"

#include <SDL3/SDL.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <iostream>
#include <mutex>
#include <thread>
#include <vector>

namespace novadesk {

namespace {

struct SharedClientState {
    std::mutex frame_mu;
    DecodedFrame latest_frame;
    bool has_new_frame = false;
    uint64_t decoded_frames = 0;
    uint64_t latest_capture_ts_us = 0;

    std::mutex cursor_mu;
    CursorImage pending_cursor;
    bool has_new_cursor = false;

    std::mutex stats_mu;
    uint32_t rtt_us = 0;
    uint32_t host_fps = 0;
    uint32_t host_encode_us = 0;
    uint32_t host_bitrate_kbps = 0;
    uint32_t client_fps = 0;
    std::string last_status;
};

} // namespace

int run_sdl3_client(const ClientConnectOptions& opts) {
    TcpSocket sock = TcpSocket::connect_to(opts.host, opts.port, 5000);
    if (!sock.valid()) {
        std::cerr << "Failed to connect to " << opts.host << ":" << opts.port << "\n";
        return 1;
    }

    SessionCipher cipher;
    std::string cid = load_or_create_client_id();
    HandshakeResult hs = perform_client_handshake(
        sock, opts.pin, opts.stream, get_local_hostname(), cipher, opts.encrypt,
        cid, opts.trusted_token, opts.request_pair);
    if (!hs.ok) {
        std::cerr << "Handshake failed: " << hs.error << "\n";
        return 1;
    }

    std::cout << "[RaguDesk-Client] Connected to " << hs.peer_name
              << " (" << opts.host << ":" << opts.port << ") session=" << hs.session_id
              << " displays=" << hs.displays.size() << std::endl;

    SecureTcpChannel tcp_ch;
    tcp_ch.attach(std::move(sock), cipher, opts.encrypt);

    UdpSocket udp_sock;
    if (!udp_sock.bind_any(0)) {
        std::cerr << "Failed to bind client UDP socket\n";
        return 1;
    }
    udp_sock.configure_buffers(4 * 1024 * 1024, 4 * 1024 * 1024);
    Endpoint host_udp_ep = UdpSocket::resolve(opts.host, hs.udp_port);

    SessionCipher udp_tx_cipher = cipher;
    SessionCipher udp_rx_cipher = cipher;
    std::mutex udp_tx_mu;
    uint64_t udp_tx_seq = 1;

    auto send_udp = [&](const std::vector<uint8_t>& payload) {
        std::lock_guard<std::mutex> lk(udp_tx_mu);
        auto pkt = build_udp_packet(hs.session_id, udp_tx_seq++, udp_tx_cipher, opts.encrypt,
                                    payload.data(), payload.size());
        udp_sock.send_to(pkt.data(), pkt.size(), host_udp_ep);
    };

    // Bind UDP endpoint on host
    for (int i = 0; i < 3; ++i) {
        std::vector<uint8_t> bind_payload = {static_cast<uint8_t>(UdpMsgType::UDP_BIND)};
        send_udp(bind_payload);
    }

    if (!opts.send_file_path.empty()) {
        if (send_file_over_channel(tcp_ch, 1, opts.send_file_path)) {
            std::cout << "[RaguDesk-Client] Sent file: " << opts.send_file_path << std::endl;
        } else {
            std::cerr << "[RaguDesk-Client] Failed to send file: " << opts.send_file_path << "\n";
        }
    }

    std::atomic<bool> running{true};
    std::atomic<bool> audio_muted{opts.stream.audio_enabled == 0};
    SharedClientState state;

    FFmpegVideoDecoder decoder;
    if (!decoder.init(opts.stream.video_codec)) {
        std::cerr << "Failed to initialize FFmpeg video decoder\n";
        return 1;
    }

    PulseAudioPlayback audio_out;
    bool audio_ok = (!opts.headless && opts.stream.audio_enabled) ? audio_out.init(48000, 2) : false;
    ImaAdpcmDecoder adpcm;
    ImaAdpcm4chDecoder haptic_adpcm[kMaxGamepads];
    std::atomic<uint32_t> raw_hid_seq{1};

    LinuxGamepadClient gamepad_client;
    gamepad_client.on_connect = [&](const GamepadInfo& info) {
        if (!running.load()) return;
        tcp_ch.send_msg(TcpMsgType::GAMEPAD_CONNECT, serialize_gamepad_info(info));
        std::lock_guard<std::mutex> lk(state.stats_mu);
        state.last_status = "Gamepad: " + info.name +
                            (info.transport == GamepadTransport::RAW_HID_BT
                                 ? " (Raw HID BT)"
                                 : (info.transport == GamepadTransport::RAW_HID_USB
                                        ? " (Raw HID USB)"
                                        : " (SDL3)"));
    };
    gamepad_client.on_disconnect = [&](uint8_t slot) {
        if (!running.load()) return;
        ByteWriter dw(4);
        dw.write_u8(slot);
        tcp_ch.send_msg(TcpMsgType::GAMEPAD_DISCONNECT, dw.data());
    };
    gamepad_client.on_state = [&](const GamepadState& gs) {
        if (!running.load()) return;
        ByteWriter sw(128);
        sw.write_u8(static_cast<uint8_t>(UdpMsgType::UDP_GAMEPAD_STATE));
        serialize_gamepad_state(gs, sw);
        send_udp(sw.data());
    };
    gamepad_client.on_raw_hid_in = [&](uint8_t slot, const uint8_t* usb64, size_t len) {
        if (!running.load() || !usb64 || len == 0) return;
        GamepadState gs{};
        gs.slot = slot;
        gs.flags = GP_STATE_HAS_RAW_HID;
        gs.seq = raw_hid_seq.fetch_add(1, std::memory_order_relaxed);
        gs.raw_hid_report.assign(usb64, usb64 + len);
        ByteWriter sw(128 + len);
        sw.write_u8(static_cast<uint8_t>(UdpMsgType::UDP_GAMEPAD_STATE));
        serialize_gamepad_state(gs, sw);
        send_udp(sw.data());
    };

    // UDP media receiver thread
    std::thread udp_thread([&]() {
        VideoReassembler reassembler;
        uint8_t buf[2048];
        std::vector<uint8_t> payload;
        std::vector<ReassembledFrame> completed;
        auto last_maint = std::chrono::steady_clock::now();
        auto last_bind = std::chrono::steady_clock::now();
        auto fps_start = std::chrono::steady_clock::now();
        auto connect_ts = std::chrono::steady_clock::now();
        auto last_thumb = connect_ts;
        bool saved_first_thumb = false;
        uint32_t fps_cnt = 0;
        VideoCodec active_codec = opts.stream.video_codec;

        auto process_udp = [&](int n) {
            if (!parse_udp_packet(buf, static_cast<size_t>(n), hs.session_id,
                                  udp_rx_cipher, opts.encrypt, payload) || payload.empty()) {
                return;
            }
            auto mtype = static_cast<UdpMsgType>(payload[0]);
            if (mtype == UdpMsgType::UDP_VIDEO_FRAG) {
                completed.clear();
                reassembler.push_fragment(payload.data(), payload.size(), completed);
                for (auto& rf : completed) {
                    bool is_key = (rf.video_flags & kVideoFlagKeyframe) != 0;
                    if (reassembler.waiting_for_idr() && !is_key) {
                        continue;
                    }
                    VideoCodec fcodec = (rf.video_flags & kVideoFlagHevc) ? VideoCodec::HEVC : VideoCodec::H264;
                    if (fcodec != active_codec) {
                        decoder.init(fcodec);
                        active_codec = fcodec;
                    }
                    DecodedFrame df;
                    if (decoder.decode(rf.data.data(), rf.data.size(), df)) {
                        auto t_now = std::chrono::steady_clock::now();
                        bool want_thumb = (!saved_first_thumb && t_now - connect_ts >= std::chrono::milliseconds(1500)) ||
                                          (saved_first_thumb && t_now - last_thumb >= std::chrono::seconds(15));
                        if (want_thumb && !opts.headless && !df.y.empty() && !df.u.empty() &&
                            df.width > 0 && df.height > 0 && df.y_stride >= df.width) {
                            saved_first_thumb = true;
                            last_thumb = t_now;
                            constexpr uint32_t kTW = 320;
                            constexpr uint32_t kTH = 180;
                            std::vector<uint8_t> bgra(static_cast<size_t>(kTW) * kTH * 4u);
                            uint32_t uv_h = std::max<uint32_t>(1, df.height / 2);
                            for (uint32_t dy = 0; dy < kTH; ++dy) {
                                uint32_t sy = (dy * df.height) / kTH;
                                if (sy >= df.height) sy = df.height - 1;
                                uint32_t uvy = std::min<uint32_t>(sy / 2, uv_h - 1);
                                const size_t y_off = static_cast<size_t>(sy) * df.y_stride;
                                if (y_off + df.width > df.y.size()) break;
                                uint8_t* dst_row = bgra.data() + static_cast<size_t>(dy) * kTW * 4u;
                                for (uint32_t dx = 0; dx < kTW; ++dx) {
                                    uint32_t sx = (dx * df.width) / kTW;
                                    if (sx >= df.width) sx = df.width - 1;
                                    int c = static_cast<int>(df.y[y_off + sx]) - 16;
                                    int d = 0, e = 0;
                                    if (df.is_nv12) {
                                        size_t uv_off = static_cast<size_t>(uvy) * df.u_stride + (sx & ~1u);
                                        if (uv_off + 1 < df.u.size()) {
                                            d = static_cast<int>(df.u[uv_off]) - 128;
                                            e = static_cast<int>(df.u[uv_off + 1]) - 128;
                                        }
                                    } else {
                                        size_t u_off = static_cast<size_t>(uvy) * df.u_stride + (sx / 2);
                                        size_t v_off = static_cast<size_t>(uvy) * df.v_stride + (sx / 2);
                                        if (u_off < df.u.size() && v_off < df.v.size()) {
                                            d = static_cast<int>(df.u[u_off]) - 128;
                                            e = static_cast<int>(df.v[v_off]) - 128;
                                        }
                                    }
                                    int r = (298 * c + 459 * e + 128) >> 8;
                                    int g = (298 * c - 55 * d - 136 * e + 128) >> 8;
                                    int b = (298 * c + 541 * d + 128) >> 8;
                                    dst_row[dx * 4 + 0] = static_cast<uint8_t>(std::clamp(b, 0, 255));
                                    dst_row[dx * 4 + 1] = static_cast<uint8_t>(std::clamp(g, 0, 255));
                                    dst_row[dx * 4 + 2] = static_cast<uint8_t>(std::clamp(r, 0, 255));
                                    dst_row[dx * 4 + 3] = 255;
                                }
                            }
                            if (!hs.host_id.empty()) {
                                save_device_thumbnail_bmp(hs.host_id, bgra.data(), kTW, kTH, kTW * 4u);
                            }
                            if (!opts.host.empty() && opts.host != hs.host_id) {
                                save_device_thumbnail_bmp(opts.host, bgra.data(), kTW, kTH, kTW * 4u);
                            }
                        }
                        std::lock_guard<std::mutex> lk(state.frame_mu);
                        state.latest_frame = std::move(df);
                        state.has_new_frame = true;
                        state.latest_capture_ts_us = rf.capture_ts_us;
                        ++state.decoded_frames;
                        ++fps_cnt;
                    } else {
                        std::vector<uint8_t> pli = {static_cast<uint8_t>(UdpMsgType::UDP_PLI)};
                        send_udp(pli);
                    }
                }
            } else if (mtype == UdpMsgType::UDP_AUDIO && audio_ok && !audio_muted) {
                ByteReader ar(payload);
                (void)ar.read_u8();
                (void)ar.read_u32();
                auto acodec = static_cast<AudioCodec>(ar.read_u8());
                uint16_t samples = ar.read_u16();
                (void)ar.read_u64();
                if (ar.ok() && samples > 0) {
                    if (acodec == AudioCodec::IMA_ADPCM) {
                        auto pcm = adpcm.decode(ar.ptr(), ar.remaining(), samples);
                        if (!pcm.empty()) audio_out.write_frames(pcm.data(), pcm.size() / 2);
                    } else if (acodec == AudioCodec::PCM16 && ar.remaining() >= samples * 4) {
                        audio_out.write_frames(reinterpret_cast<const int16_t*>(ar.ptr()), samples);
                    }
                }
            } else if (mtype == UdpMsgType::UDP_GAMEPAD_HID_OUT) {
                ByteReader hr(payload.data() + 1, payload.size() - 1);
                uint8_t slot = 0;
                uint32_t seq = 0;
                std::vector<uint8_t> report;
                if (parse_gamepad_hid_out(hr, slot, seq, report) && !report.empty()) {
                    gamepad_client.handle_raw_hid_out(slot, report.data(), report.size());
                }
            } else if (mtype == UdpMsgType::UDP_HAPTIC_AUDIO && !opts.headless && !audio_muted) {
                ByteReader hr(payload.data() + 1, payload.size() - 1);
                HapticAudioHeader hdr{};
                const uint8_t* hdata = nullptr;
                size_t hlen = 0;
                if (parse_haptic_audio_packet(hr, hdr, hdata, hlen) &&
                    hdr.channels == 4 && hdr.frames > 0 && hdr.slot < kMaxGamepads) {
                    if (hdr.codec == AudioCodec::IMA_ADPCM) {
                        auto pcm = haptic_adpcm[hdr.slot].decode(hdata, hlen, hdr.frames);
                        if (pcm.size() >= static_cast<size_t>(hdr.frames) * 4u) {
                            gamepad_client.push_haptic_audio_4ch(hdr.slot, pcm.data(), hdr.frames);
                        }
                    } else if (hdr.codec == AudioCodec::PCM16 &&
                               hlen >= static_cast<size_t>(hdr.frames) * 4u * sizeof(int16_t)) {
                        gamepad_client.push_haptic_audio_4ch(
                            hdr.slot, reinterpret_cast<const int16_t*>(hdata), hdr.frames);
                    }
                }
            }
        };

        while (running) {
            Endpoint src;
            int n = udp_sock.recv_from(buf, sizeof(buf), src, 3);
            if (n > 0) {
                process_udp(n);
                while (running && (n = udp_sock.recv_from_nowait(buf, sizeof(buf), src)) > 0) {
                    process_udp(n);
                }
            }

            auto now = std::chrono::steady_clock::now();
            if (now - last_maint >= std::chrono::milliseconds(3)) {
                last_maint = now;
                std::vector<NackRequest> nacks;
                bool pli = false;
                reassembler.poll_maintenance(nacks, pli);
                for (const auto& nk : nacks) {
                    ByteWriter w;
                    w.write_u8(static_cast<uint8_t>(UdpMsgType::UDP_VIDEO_NACK));
                    w.write_u32(nk.frame_id);
                    w.write_u16(nk.base_idx);
                    w.write_u64(nk.missing_mask);
                    send_udp(w.data());
                }
                if (pli) {
                    std::vector<uint8_t> p = {static_cast<uint8_t>(UdpMsgType::UDP_PLI)};
                    send_udp(p);
                }
            }
            if (now - last_bind >= std::chrono::seconds(2)) {
                last_bind = now;
                std::vector<uint8_t> b = {static_cast<uint8_t>(UdpMsgType::UDP_BIND)};
                send_udp(b);
            }
            if (now - fps_start >= std::chrono::seconds(1)) {
                double secs = std::chrono::duration<double>(now - fps_start).count();
                std::lock_guard<std::mutex> lk(state.stats_mu);
                state.client_fps = static_cast<uint32_t>(fps_cnt / secs + 0.5);
                fps_cnt = 0;
                fps_start = now;
            }
        }
    });

    // TCP control receiver thread
    std::string remote_clip_text;
    std::mutex clip_mu;
    bool pending_local_clip_apply = false;

    std::thread tcp_thread([&]() {
        FileReceiver file_rx;
        auto last_ping = std::chrono::steady_clock::now();
        while (running) {
            auto now = std::chrono::steady_clock::now();
            if (now - last_ping >= std::chrono::seconds(1)) {
                last_ping = now;
                ByteWriter pw;
                pw.write_u64(steady_now_us());
                tcp_ch.send_msg(TcpMsgType::PING, pw.data());
            }
            if (!tcp_ch.poll_readable(50)) continue;

            TcpMsgType type{};
            uint8_t flags = 0;
            std::vector<uint8_t> payload;
            if (!tcp_ch.recv_msg(type, payload, flags, 2000)) {
                running = false;
                break;
            }
            ByteReader r(payload);
            switch (type) {
                case TcpMsgType::PONG: {
                    uint64_t ts = r.read_u64();
                    uint32_t hfps = r.read_u32();
                    uint32_t henc = r.read_u32();
                    uint32_t hkbps = r.read_u32();
                    if (r.ok()) {
                        uint64_t now_us = steady_now_us();
                        std::lock_guard<std::mutex> lk(state.stats_mu);
                        state.rtt_us = (now_us > ts) ? static_cast<uint32_t>(now_us - ts) : 0;
                        state.host_fps = hfps;
                        state.host_encode_us = henc;
                        state.host_bitrate_kbps = hkbps;
                    }
                    break;
                }
                case TcpMsgType::CURSOR_SHAPE: {
                    CursorImage ci;
                    ci.width = r.read_u16();
                    ci.height = r.read_u16();
                    ci.hot_x = r.read_u16();
                    ci.hot_y = r.read_u16();
                    ci.visible = r.read_u8() != 0;
                    size_t bytes = static_cast<size_t>(ci.width) * ci.height * 4;
                    ci.rgba.resize(bytes);
                    if (bytes > 0) r.read_bytes(ci.rgba.data(), bytes);
                    if (r.ok()) {
                        std::lock_guard<std::mutex> lk(state.cursor_mu);
                        state.pending_cursor = std::move(ci);
                        state.has_new_cursor = true;
                    }
                    break;
                }
                case TcpMsgType::CLIPBOARD_TEXT: {
                    std::string txt = r.read_str32();
                    if (r.ok()) {
                        std::lock_guard<std::mutex> lk(clip_mu);
                        remote_clip_text = std::move(txt);
                        pending_local_clip_apply = true;
                    }
                    break;
                }
                case TcpMsgType::FILE_OFFER: {
                    uint32_t tid = r.read_u32();
                    uint64_t sz = r.read_u64();
                    std::string fname = r.read_str16();
                    std::string dest_dir = (r.remaining() >= 2) ? r.read_str16() : "";
                    if (r.ok()) file_rx.on_offer(tid, fname, sz, dest_dir);
                    break;
                }
                case TcpMsgType::FILE_CHUNK: {
                    uint32_t tid = r.read_u32();
                    uint64_t off = r.read_u64();
                    if (r.ok()) file_rx.on_chunk(tid, off, r.ptr(), r.remaining());
                    break;
                }
                case TcpMsgType::FILE_DONE: {
                    uint32_t tid = r.read_u32();
                    uint8_t digest[32]{};
                    r.read_bytes(digest, 32);
                    std::string saved;
                    if (r.ok() && file_rx.on_done(tid, digest, saved)) {
                        std::lock_guard<std::mutex> lk(state.stats_mu);
                        state.last_status = "Saved: " + saved;
                    }
                    break;
                }
                case TcpMsgType::FILE_ACK: {
                    (void)r.read_u32();
                    uint8_t ok = r.read_u8();
                    std::string p = r.read_str16();
                    if (r.ok() && ok) {
                        std::lock_guard<std::mutex> lk(state.stats_mu);
                        state.last_status = "Uploaded -> " + p;
                    }
                    break;
                }
                case TcpMsgType::DISCONNECT:
                    running = false;
                    break;
                case TcpMsgType::DISPLAY_LIST: {
                    uint16_t active_idx = r.read_u16();
                    uint16_t cnt = r.read_u16();
                    std::string summary = "Display -> idx=" + std::to_string(active_idx);
                    for (uint16_t i = 0; i < cnt && r.ok(); ++i) {
                        uint16_t idx = r.read_u16();
                        (void)r.read_i32();
                        (void)r.read_i32();
                        uint16_t dw = r.read_u16();
                        uint16_t dh = r.read_u16();
                        (void)r.read_u16();
                        (void)r.read_u8();
                        std::string nm = r.read_str16();
                        if (idx == active_idx) {
                            summary = "Monitor: " + nm + " (" + std::to_string(dw) + "x" + std::to_string(dh) + ")";
                        }
                    }
                    if (r.ok()) {
                        std::lock_guard<std::mutex> lk(state.stats_mu);
                        state.last_status = summary;
                    }
                    break;
                }
                case TcpMsgType::PAIR_GRANT: {
                    std::string hid = r.read_str16();
                    std::string hname = r.read_str16();
                    std::string hos = r.read_str16();
                    std::string tok = r.read_str16();
                    if (r.ok() && !hid.empty() && !tok.empty()) {
                        SavedDevice dev;
                        dev.host_id = hid;
                        dev.hostname = hname;
                        dev.os_name = hos;
                        dev.ip = opts.host;
                        dev.port = opts.port;
                        dev.token = tok;
                        upsert_saved_device(dev);
                        std::lock_guard<std::mutex> lk(state.stats_mu);
                        state.last_status = "Device paired for PIN-free login";
                    }
                    break;
                }
                case TcpMsgType::GAMEPAD_FEEDBACK: {
                    GamepadFeedback fb;
                    if (parse_gamepad_feedback(r, fb)) {
                        gamepad_client.handle_feedback(fb);
                    }
                    break;
                }
                default:
                    break;
            }
        }
    });

    // Headless benchmark mode
    if (opts.headless) {
        auto t0 = std::chrono::steady_clock::now();
        uint64_t target = (opts.benchmark_frames > 0) ? static_cast<uint64_t>(opts.benchmark_frames) : 60;
        while (running) {
            uint64_t done = 0;
            {
                std::lock_guard<std::mutex> lk(state.frame_mu);
                done = state.decoded_frames;
            }
            if (done >= target) break;
            if (std::chrono::steady_clock::now() - t0 > std::chrono::seconds(10)) {
                std::cerr << "[Benchmark] Timeout waiting for frames (got " << done << ")\n";
                running = false;
                tcp_ch.close();
                udp_thread.join();
                tcp_thread.join();
                return 1;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        uint64_t frames = 0;
        uint32_t rtt = 0, enc_us = 0;
        {
            std::lock_guard<std::mutex> lk(state.frame_mu);
            frames = state.decoded_frames;
        }
        {
            std::lock_guard<std::mutex> lk(state.stats_mu);
            rtt = state.rtt_us;
            enc_us = state.host_encode_us;
        }
        std::cout << "[Benchmark] Decoded " << frames << " frames in " << secs
                  << "s (" << (frames / secs) << " FPS) | HostEnc=" << (enc_us / 1000.0)
                  << "ms | RTT=" << (rtt / 1000.0) << "ms" << std::endl;

        tcp_ch.send_msg(TcpMsgType::DISCONNECT);
        running = false;
        tcp_ch.close();
        udp_thread.join();
        tcp_thread.join();
        return 0;
    }

    // Native SDL3 Window + Hardware Renderer
    SDL_SetAppMetadata("RaguDesk", "1.2", "com.ragudesk.app");
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS | SDL_INIT_GAMEPAD)) {
        std::cerr << "SDL_Init failed: " << SDL_GetError() << "\n";
        running = false;
        tcp_ch.close();
        udp_thread.join();
        tcp_thread.join();
        return 1;
    }

    int init_w = hs.displays.empty() ? 1280 : std::min<int>(1600, hs.displays[0].width);
    int init_h = hs.displays.empty() ? 720 : std::min<int>(900, hs.displays[0].height);
    SDL_WindowFlags wflags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
    if (opts.fullscreen) wflags |= SDL_WINDOW_FULLSCREEN;

    std::string title = "RaguDesk - " + hs.peer_name + " (" + opts.host + ")";
    SDL_Window* win = SDL_CreateWindow(title.c_str(), init_w, init_h, wflags);
    SDL_Renderer* ren = win ? SDL_CreateRenderer(win, nullptr) : nullptr;
    if (!win || !ren) {
        std::cerr << "SDL_CreateWindow/Renderer failed: " << SDL_GetError() << "\n";
        if (win) SDL_DestroyWindow(win);
        SDL_Quit();
        running = false;
        tcp_ch.close();
        udp_thread.join();
        tcp_thread.join();
        return 1;
    }
    SDL_SetRenderVSync(ren, 0); // Lowest possible display latency
    gamepad_client.start();

    SDL_Texture* tex = nullptr;
    uint32_t tex_w = 0, tex_h = 0;
    bool tex_nv12 = true;
    SDL_Cursor* active_cursor = nullptr;

    bool show_hud = true;
    bool relative_mouse = false;
    bool is_fullscreen = opts.fullscreen;
    uint16_t current_display = opts.stream.display_index;
    StreamConfig live_cfg = opts.stream;
    uint32_t mouse_seq = 1;
    uint32_t file_tid = 100;

    std::string last_local_clip;
    auto last_clip_poll = std::chrono::steady_clock::now();
    SDL_FRect video_dst{0, 0, static_cast<float>(init_w), static_cast<float>(init_h)};

    auto map_window_to_norm = [&](float wx, float wy, float& nx, float& ny) {
        int out_w = 1, out_h = 1, win_w = 1, win_h = 1;
        SDL_GetWindowSize(win, &win_w, &win_h);
        SDL_GetRenderOutputSize(ren, &out_w, &out_h);
        float sx = static_cast<float>(out_w) / std::max(1, win_w);
        float sy = static_cast<float>(out_h) / std::max(1, win_h);
        float px = wx * sx;
        float py = wy * sy;
        nx = std::clamp((px - video_dst.x) / std::max(1.0f, video_dst.w), 0.0f, 1.0f);
        ny = std::clamp((py - video_dst.y) / std::max(1.0f, video_dst.h), 0.0f, 1.0f);
    };

    auto map_sdl_button = [](uint8_t b) -> uint8_t {
        switch (b) {
            case SDL_BUTTON_LEFT: return 1;
            case SDL_BUTTON_MIDDLE: return 2;
            case SDL_BUTTON_RIGHT: return 3;
            case SDL_BUTTON_X1: return 4;
            case SDL_BUTTON_X2: return 5;
            default: return 1;
        }
    };

    uint64_t bench_start_frames = 0;
    while (running) {
        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            switch (ev.type) {
                case SDL_EVENT_QUIT:
                    running = false;
                    break;
                case SDL_EVENT_KEY_DOWN:
                case SDL_EVENT_KEY_UP: {
                    bool down = (ev.type == SDL_EVENT_KEY_DOWN);
                    SDL_Keymod kmod = static_cast<SDL_Keymod>(ev.key.mod);
                    bool ctrl_alt = ((kmod & SDL_KMOD_CTRL) && (kmod & SDL_KMOD_ALT));

                    if (down && (ev.key.scancode == SDL_SCANCODE_F11 ||
                                 (ctrl_alt && ev.key.scancode == SDL_SCANCODE_F))) {
                        is_fullscreen = !is_fullscreen;
                        SDL_SetWindowFullscreen(win, is_fullscreen);
                        continue;
                    }
                    if (down && ctrl_alt && ev.key.scancode == SDL_SCANCODE_G) {
                        relative_mouse = !relative_mouse;
                        SDL_SetWindowRelativeMouseMode(win, relative_mouse);
                        continue;
                    }
                    if (down && ctrl_alt && ev.key.scancode == SDL_SCANCODE_H) {
                        show_hud = !show_hud;
                        continue;
                    }
                    if (down && ctrl_alt && ev.key.scancode == SDL_SCANCODE_M) {
                        audio_muted = !audio_muted;
                        continue;
                    }
                    if (down && ctrl_alt && ev.key.scancode == SDL_SCANCODE_D && hs.displays.size() > 1) {
                        current_display = static_cast<uint16_t>((current_display + 1) % hs.displays.size());
                        live_cfg.display_index = current_display;
                        ByteWriter cw;
                        cw.write_u16(live_cfg.display_index);
                        cw.write_u16(live_cfg.target_fps);
                        cw.write_u32(live_cfg.bitrate_kbps);
                        cw.write_u8(static_cast<uint8_t>(live_cfg.video_codec));
                        cw.write_u8(static_cast<uint8_t>(live_cfg.audio_codec));
                        cw.write_u8(live_cfg.audio_enabled);
                        cw.write_u8(live_cfg.low_latency_mode);
                        tcp_ch.send_msg(TcpMsgType::STREAM_CONFIG, cw.data());
                        continue;
                    }
                    if (down && ctrl_alt && ev.key.scancode == SDL_SCANCODE_Q) {
                        running = false;
                        continue;
                    }

                    ByteWriter kw;
                    kw.write_u16(static_cast<uint16_t>(ev.key.scancode)); // SDL_Scancode == HID!
                    kw.write_u8(down ? 1 : 0);
                    kw.write_u16(static_cast<uint16_t>(kmod));
                    tcp_ch.send_msg(TcpMsgType::INPUT_KEY, kw.data());
                    break;
                }
                case SDL_EVENT_MOUSE_MOTION: {
                    ByteWriter mw;
                    mw.write_u8(static_cast<uint8_t>(UdpMsgType::UDP_MOUSE_MOVE));
                    mw.write_u32(mouse_seq++);
                    if (relative_mouse) {
                        mw.write_u8(kMouseFlagRelative);
                        mw.write_f32(ev.motion.xrel);
                        mw.write_f32(ev.motion.yrel);
                    } else {
                        float nx = 0.0f, ny = 0.0f;
                        map_window_to_norm(ev.motion.x, ev.motion.y, nx, ny);
                        mw.write_u8(0);
                        mw.write_f32(nx);
                        mw.write_f32(ny);
                    }
                    send_udp(mw.data());
                    break;
                }
                case SDL_EVENT_MOUSE_BUTTON_DOWN:
                case SDL_EVENT_MOUSE_BUTTON_UP: {
                    float nx = -1.0f, ny = -1.0f;
                    if (!relative_mouse) {
                        map_window_to_norm(ev.button.x, ev.button.y, nx, ny);
                    }
                    ByteWriter bw;
                    bw.write_u8(map_sdl_button(ev.button.button));
                    bw.write_u8(ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN ? 1 : 0);
                    bw.write_f32(nx);
                    bw.write_f32(ny);
                    tcp_ch.send_msg(TcpMsgType::INPUT_MOUSE_BUTTON, bw.data());
                    break;
                }
                case SDL_EVENT_MOUSE_WHEEL: {
                    ByteWriter ww;
                    ww.write_f32(ev.wheel.x);
                    ww.write_f32(ev.wheel.y);
                    tcp_ch.send_msg(TcpMsgType::INPUT_MOUSE_WHEEL, ww.data());
                    break;
                }
                case SDL_EVENT_DROP_FILE: {
                    if (ev.drop.data) {
                        std::string path(ev.drop.data);
                        uint32_t tid = file_tid++;
                        std::thread([&tcp_ch, tid, path]() {
                            send_file_over_channel(tcp_ch, tid, path);
                        }).detach();
                    }
                    break;
                }
                case SDL_EVENT_GAMEPAD_ADDED:
                case SDL_EVENT_GAMEPAD_REMOVED:
                case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
                case SDL_EVENT_GAMEPAD_BUTTON_UP:
                case SDL_EVENT_GAMEPAD_AXIS_MOTION:
                case SDL_EVENT_GAMEPAD_TOUCHPAD_DOWN:
                case SDL_EVENT_GAMEPAD_TOUCHPAD_MOTION:
                case SDL_EVENT_GAMEPAD_TOUCHPAD_UP:
                case SDL_EVENT_GAMEPAD_SENSOR_UPDATE:
                    gamepad_client.handle_sdl_event(ev);
                    break;
                default:
                    break;
            }
        }

        gamepad_client.poll_sdl_gamepads();

        // Clipboard sync
        {
            std::lock_guard<std::mutex> lk(clip_mu);
            if (pending_local_clip_apply) {
                pending_local_clip_apply = false;
                last_local_clip = remote_clip_text;
                SDL_SetClipboardText(remote_clip_text.c_str());
            }
        }
        auto now = std::chrono::steady_clock::now();
        if (now - last_clip_poll >= std::chrono::milliseconds(300)) {
            last_clip_poll = now;
            char* txt = SDL_GetClipboardText();
            if (txt) {
                std::string s(txt);
                SDL_free(txt);
                if (!s.empty() && s != last_local_clip) {
                    last_local_clip = s;
                    ByteWriter cw;
                    cw.write_str32(s);
                    tcp_ch.send_msg(TcpMsgType::CLIPBOARD_TEXT, cw.data());
                }
            }
        }

        // Cursor shape update
        {
            CursorImage ci;
            bool upd = false;
            {
                std::lock_guard<std::mutex> lk(state.cursor_mu);
                if (state.has_new_cursor) {
                    ci = std::move(state.pending_cursor);
                    state.has_new_cursor = false;
                    upd = true;
                }
            }
            if (upd) {
                if (!ci.visible || ci.rgba.empty()) {
                    SDL_HideCursor();
                } else {
                    SDL_ShowCursor();
                    SDL_Surface* surf = SDL_CreateSurfaceFrom(
                        ci.width, ci.height, SDL_PIXELFORMAT_RGBA32,
                        ci.rgba.data(), ci.width * 4);
                    if (surf) {
                        SDL_Cursor* nc = SDL_CreateColorCursor(surf, ci.hot_x, ci.hot_y);
                        SDL_DestroySurface(surf);
                        if (nc) {
                            SDL_SetCursor(nc);
                            if (active_cursor) SDL_DestroyCursor(active_cursor);
                            active_cursor = nc;
                        }
                    }
                }
            }
        }

        // Upload latest video frame if arrived
        DecodedFrame df;
        bool got_frame = false;
        {
            std::lock_guard<std::mutex> lk(state.frame_mu);
            if (state.has_new_frame) {
                df = std::move(state.latest_frame);
                state.has_new_frame = false;
                got_frame = true;
                bench_start_frames = state.decoded_frames;
            }
        }

        if (got_frame && df.width > 0 && df.height > 0) {
            if (!tex || tex_w != df.width || tex_h != df.height || tex_nv12 != df.is_nv12) {
                if (tex) SDL_DestroyTexture(tex);
                SDL_PixelFormat fmt = df.is_nv12 ? SDL_PIXELFORMAT_NV12 : SDL_PIXELFORMAT_IYUV;
                tex = SDL_CreateTexture(ren, fmt, SDL_TEXTUREACCESS_STREAMING,
                                        static_cast<int>(df.width), static_cast<int>(df.height));
                tex_w = df.width;
                tex_h = df.height;
                tex_nv12 = df.is_nv12;
            }
            if (tex) {
                if (df.is_nv12) {
                    SDL_UpdateNVTexture(tex, nullptr,
                                        df.y.data(), static_cast<int>(df.y_stride),
                                        df.u.data(), static_cast<int>(df.u_stride));
                } else {
                    SDL_UpdateYUVTexture(tex, nullptr,
                                         df.y.data(), static_cast<int>(df.y_stride),
                                         df.u.data(), static_cast<int>(df.u_stride),
                                         df.v.data(), static_cast<int>(df.v_stride));
                }
            }
        }

        // Render
        int out_w = 1, out_h = 1;
        SDL_GetRenderOutputSize(ren, &out_w, &out_h);
        SDL_SetRenderDrawColor(ren, 10, 12, 18, 255);
        SDL_RenderClear(ren);

        if (tex && tex_w > 0 && tex_h > 0) {
            float src_ar = static_cast<float>(tex_w) / static_cast<float>(tex_h);
            float dst_ar = static_cast<float>(out_w) / static_cast<float>(std::max(1, out_h));
            if (dst_ar > src_ar) {
                video_dst.h = static_cast<float>(out_h);
                video_dst.w = video_dst.h * src_ar;
                video_dst.x = (static_cast<float>(out_w) - video_dst.w) * 0.5f;
                video_dst.y = 0.0f;
            } else {
                video_dst.w = static_cast<float>(out_w);
                video_dst.h = video_dst.w / src_ar;
                video_dst.x = 0.0f;
                video_dst.y = (static_cast<float>(out_h) - video_dst.h) * 0.5f;
            }
            SDL_RenderTexture(ren, tex, nullptr, &video_dst);
        }

        if (show_hud) {
            uint32_t cfps = 0, rtt = 0, henc = 0, kbps = 0;
            std::string st_txt;
            {
                std::lock_guard<std::mutex> lk(state.stats_mu);
                cfps = state.client_fps;
                rtt = state.rtt_us;
                henc = state.host_encode_us;
                kbps = state.host_bitrate_kbps;
                st_txt = state.last_status;
            }
            SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);
            SDL_FRect pill{12.0f, 10.0f, 640.0f, st_txt.empty() ? 26.0f : 44.0f};
            SDL_SetRenderDrawColor(ren, 15, 20, 30, 205);
            SDL_RenderFillRect(ren, &pill);
            SDL_SetRenderDrawColor(ren, 59, 130, 246, 220);
            SDL_RenderRect(ren, &pill);

            SDL_SetRenderDrawColor(ren, 235, 242, 255, 255);
            SDL_RenderDebugTextFormat(
                ren, 22.0f, 18.0f,
                "RaguDesk | %u FPS | RTT %.1fms | Enc %.1fms | %.1f Mbps | %s | F11 Full | Ctrl+Alt+G Lock | Ctrl+Alt+H HUD",
                cfps, rtt / 1000.0, henc / 1000.0, kbps / 1000.0,
                audio_muted ? "Muted" : "Audio");
            if (!st_txt.empty()) {
                SDL_SetRenderDrawColor(ren, 52, 211, 153, 255);
                SDL_RenderDebugText(ren, 22.0f, 34.0f, st_txt.c_str());
            }
        }

        SDL_RenderPresent(ren);

        if (opts.benchmark_frames > 0 &&
            bench_start_frames >= static_cast<uint64_t>(opts.benchmark_frames)) {
            break;
        }
        if (!got_frame) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }

    gamepad_client.stop();
    tcp_ch.send_msg(TcpMsgType::DISCONNECT);
    running = false;
    tcp_ch.close();
    udp_thread.join();
    tcp_thread.join();
    if (audio_ok) audio_out.close();

    if (active_cursor) SDL_DestroyCursor(active_cursor);
    if (tex) SDL_DestroyTexture(tex);
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    SDL_Quit();
    return 0;
}

} // namespace novadesk
