#include "sdl3_client.hpp"

#include "../../core/audio_codec.hpp"
#include "../../core/gamepad_protocol.hpp"
#include "../../core/net_socket.hpp"
#include "../../core/session.hpp"
#include "../../core/trust_store.hpp"
#include "../../core/video_transport.hpp"
#include "../common/opus_codec.hpp"
#include "ffmpeg_decoder.hpp"
#include "linux_gamepad_client.hpp"
#include "pulse_audio.hpp"

#include <SDL3/SDL.h>
extern "C" {
#include <libswscale/swscale.h>
}
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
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
    uint32_t host_capture_us = 0;
    uint32_t host_encode_us = 0;
    uint32_t host_bitrate_kbps = 0;
    uint32_t jitter_us = 0;
    uint32_t loss_permille = 0;
    uint32_t abr_target_kbps = 0;
    uint32_t decode_us = 0;
    uint64_t fec_recovered = 0;
    bool zero_copy_active = false;
    std::string encoder_name = "unknown";
    std::string decoder_name = "unknown";
    std::string renderer_name = "unknown";
    std::string audio_codec_name = "ADPCM";
    std::string net_path_label = "LAN Direct";
    bool mic_active = false;
    uint32_t client_fps = 0;
    uint16_t stream_w = 0;
    uint16_t stream_h = 0;
    std::string last_status;
    std::chrono::steady_clock::time_point last_status_ts{};
};

void set_client_status(SharedClientState& st, const std::string& msg) {
    std::lock_guard<std::mutex> lk(st.stats_mu);
    st.last_status = msg;
    st.last_status_ts = std::chrono::steady_clock::now();
}

constexpr SDL_FColor rgba_f(uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255) {
    return SDL_FColor{r / 255.0f, g / 255.0f, b / 255.0f, a / 255.0f};
}

void draw_filled_rounded_rect(SDL_Renderer* ren, const SDL_FRect& rect, float radius, SDL_FColor col) {
    if (!ren || rect.w <= 0.0f || rect.h <= 0.0f) return;
    float rad = std::clamp(radius, 0.0f, std::min(rect.w, rect.h) * 0.5f);
    if (rad < 0.5f) {
        SDL_SetRenderDrawColorFloat(ren, col.r, col.g, col.b, col.a);
        SDL_RenderFillRect(ren, &rect);
        return;
    }

    constexpr int kArcSegs = 6;
    constexpr float kHalfPi = 1.57079632679f;
    const float cx[4] = {rect.x + rect.w - rad, rect.x + rad, rect.x + rad, rect.x + rect.w - rad};
    const float cy[4] = {rect.y + rad, rect.y + rad, rect.y + rect.h - rad, rect.y + rect.h - rad};
    const float a0[4] = {-kHalfPi, -2.0f * kHalfPi, -3.0f * kHalfPi, 0.0f};

    std::vector<SDL_Vertex> verts;
    std::vector<int> indices;
    verts.reserve(1 + 4 * (kArcSegs + 1));

    SDL_Vertex center{};
    center.position = {rect.x + rect.w * 0.5f, rect.y + rect.h * 0.5f};
    center.color = col;
    verts.push_back(center);

    for (int c = 0; c < 4; ++c) {
        for (int s = 0; s <= kArcSegs; ++s) {
            float ang = a0[c] - (static_cast<float>(s) / static_cast<float>(kArcSegs)) * kHalfPi;
            SDL_Vertex v{};
            v.position = {cx[c] + std::cos(ang) * rad, cy[c] + std::sin(ang) * rad};
            v.color = col;
            verts.push_back(v);
        }
    }

    int ring = static_cast<int>(verts.size()) - 1;
    indices.reserve(ring * 3);
    for (int i = 1; i <= ring; ++i) {
        int next = (i == ring) ? 1 : (i + 1);
        indices.push_back(0);
        indices.push_back(i);
        indices.push_back(next);
    }
    SDL_RenderGeometry(ren, nullptr, verts.data(), static_cast<int>(verts.size()),
                       indices.data(), static_cast<int>(indices.size()));
}

void draw_stroked_rounded_rect(SDL_Renderer* ren, const SDL_FRect& rect, float radius, float thickness, SDL_FColor col) {
    if (!ren || rect.w <= 0.0f || rect.h <= 0.0f || thickness <= 0.0f) return;
    float outer_r = std::clamp(radius, 0.0f, std::min(rect.w, rect.h) * 0.5f);
    float t = std::min(thickness, std::min(rect.w, rect.h) * 0.5f);
    float inner_r = std::max(0.0f, outer_r - t);

    constexpr int kArcSegs = 6;
    constexpr float kHalfPi = 1.57079632679f;
    const float ox[4] = {rect.x + rect.w - outer_r, rect.x + outer_r, rect.x + outer_r, rect.x + rect.w - outer_r};
    const float oy[4] = {rect.y + outer_r, rect.y + outer_r, rect.y + rect.h - outer_r, rect.y + rect.h - outer_r};
    const float a0[4] = {-kHalfPi, -2.0f * kHalfPi, -3.0f * kHalfPi, 0.0f};

    std::vector<SDL_Vertex> verts;
    std::vector<int> indices;
    verts.reserve(8 * (kArcSegs + 1));

    for (int c = 0; c < 4; ++c) {
        for (int s = 0; s <= kArcSegs; ++s) {
            float ang = a0[c] - (static_cast<float>(s) / static_cast<float>(kArcSegs)) * kHalfPi;
            float cs = std::cos(ang);
            float sn = std::sin(ang);
            SDL_Vertex vo{};
            vo.position = {ox[c] + cs * outer_r, oy[c] + sn * outer_r};
            vo.color = col;
            SDL_Vertex vi{};
            vi.position = {ox[c] + cs * inner_r, oy[c] + sn * inner_r};
            vi.color = col;
            verts.push_back(vo);
            verts.push_back(vi);
        }
    }

    int pts = static_cast<int>(verts.size()) / 2;
    indices.reserve(pts * 6);
    for (int i = 0; i < pts; ++i) {
        int ni = (i + 1) % pts;
        int o0 = i * 2;
        int i0 = i * 2 + 1;
        int o1 = ni * 2;
        int i1 = ni * 2 + 1;
        indices.push_back(o0);
        indices.push_back(i0);
        indices.push_back(o1);
        indices.push_back(o1);
        indices.push_back(i0);
        indices.push_back(i1);
    }
    SDL_RenderGeometry(ren, nullptr, verts.data(), static_cast<int>(verts.size()),
                       indices.data(), static_cast<int>(indices.size()));
}

void draw_filled_circle(SDL_Renderer* ren, float cx, float cy, float radius, SDL_FColor col) {
    if (!ren || radius <= 0.0f) return;
    constexpr int kSegs = 16;
    SDL_Vertex verts[kSegs + 2]{};
    int indices[kSegs * 3]{};
    verts[0].position = {cx, cy};
    verts[0].color = col;
    for (int i = 0; i <= kSegs; ++i) {
        float ang = (static_cast<float>(i) / static_cast<float>(kSegs)) * 6.28318530718f;
        verts[i + 1].position = {cx + std::cos(ang) * radius, cy + std::sin(ang) * radius};
        verts[i + 1].color = col;
    }
    for (int i = 0; i < kSegs; ++i) {
        indices[i * 3 + 0] = 0;
        indices[i * 3 + 1] = i + 1;
        indices[i * 3 + 2] = i + 2;
    }
    SDL_RenderGeometry(ren, nullptr, verts, kSegs + 2, indices, kSegs * 3);
}

float sd_round_box(float px, float py, float cx, float cy, float hx, float hy, float r) {
    float qx = std::fabs(px - cx) - (hx - r);
    float qy = std::fabs(py - cy) - (hy - r);
    float mx = std::max(qx, 0.0f);
    float my = std::max(qy, 0.0f);
    return std::sqrt(mx * mx + my * my) + std::min(std::max(qx, qy), 0.0f) - r;
}

float sd_segment(float px, float py, float ax, float ay, float bx, float by) {
    float pax = px - ax, pay = py - ay;
    float bax = bx - ax, bay = by - ay;
    float denom = bax * bax + bay * bay;
    float h = (denom > 1e-6f) ? std::clamp((pax * bax + pay * bay) / denom, 0.0f, 1.0f) : 0.0f;
    float dx = pax - bax * h;
    float dy = pay - bay * h;
    return std::sqrt(dx * dx + dy * dy);
}

SDL_Texture* create_ragudesk_favicon_texture(SDL_Renderer* ren) {
    if (!ren) return nullptr;
    constexpr int kSz = 96;
    std::vector<uint8_t> rgba(static_cast<size_t>(kSz) * kSz * 4u, 0);

    auto blend = [&](int x, int y, float sr, float sg, float sb, float sa) {
        if (sa <= 0.001f) return;
        sa = std::clamp(sa, 0.0f, 1.0f);
        size_t off = (static_cast<size_t>(y) * kSz + static_cast<size_t>(x)) * 4u;
        float da = rgba[off + 3] / 255.0f;
        float dr = rgba[off + 0] / 255.0f;
        float dg = rgba[off + 1] / 255.0f;
        float db = rgba[off + 2] / 255.0f;
        float out_a = sa + da * (1.0f - sa);
        float out_r = (out_a > 1e-5f) ? (sr * sa + dr * da * (1.0f - sa)) / out_a : 0.0f;
        float out_g = (out_a > 1e-5f) ? (sg * sa + dg * da * (1.0f - sa)) / out_a : 0.0f;
        float out_b = (out_a > 1e-5f) ? (sb * sa + db * da * (1.0f - sa)) / out_a : 0.0f;
        rgba[off + 0] = static_cast<uint8_t>(std::clamp(out_r * 255.0f + 0.5f, 0.0f, 255.0f));
        rgba[off + 1] = static_cast<uint8_t>(std::clamp(out_g * 255.0f + 0.5f, 0.0f, 255.0f));
        rgba[off + 2] = static_cast<uint8_t>(std::clamp(out_b * 255.0f + 0.5f, 0.0f, 255.0f));
        rgba[off + 3] = static_cast<uint8_t>(std::clamp(out_a * 255.0f + 0.5f, 0.0f, 255.0f));
    };

    for (int y = 0; y < kSz; ++y) {
        float fy = y + 0.5f;
        for (int x = 0; x < kSz; ++x) {
            float fx = x + 0.5f;

            // Outer Obsidian squircle (#171B24 -> #0B0D11)
            float d_outer = sd_round_box(fx, fy, 48.0f, 48.0f, 44.0f, 44.0f, 20.0f);
            float a_outer = std::clamp(0.7f - d_outer, 0.0f, 1.0f);
            if (a_outer > 0.0f) {
                float t = std::clamp(fy / static_cast<float>(kSz), 0.0f, 1.0f);
                blend(x, y,
                      (23.0f * (1.0f - t) + 11.0f * t) / 255.0f,
                      (27.0f * (1.0f - t) + 13.0f * t) / 255.0f,
                      (36.0f * (1.0f - t) + 17.0f * t) / 255.0f,
                      a_outer);
                float stroke = std::clamp(1.0f - std::fabs(d_outer + 0.6f), 0.0f, 1.0f) * 0.16f;
                blend(x, y, 1.0f, 1.0f, 1.0f, stroke);
            }

            // Stand neck & base
            float d_neck = sd_round_box(fx, fy, 48.0f, 70.0f, 7.5f, 4.0f, 1.0f);
            float d_base = sd_round_box(fx, fy, 48.0f, 75.5f, 19.0f, 2.2f, 1.5f);
            float a_stand = std::clamp(0.7f - std::min(d_neck, d_base), 0.0f, 1.0f);
            if (a_stand > 0.0f) {
                blend(x, y, 27.0f / 255.0f, 32.0f / 255.0f, 42.0f / 255.0f, a_stand);
            }

            // Inner display frame
            float d_scr = sd_round_box(fx, fy, 48.0f, 43.0f, 32.5f, 24.0f, 5.0f);
            float a_scr = std::clamp(0.7f - d_scr, 0.0f, 1.0f);
            if (a_scr > 0.0f) {
                blend(x, y, 19.0f / 255.0f, 22.0f / 255.0f, 29.0f / 255.0f, a_scr);
                float stroke = std::clamp(1.0f - std::fabs(d_scr + 0.5f), 0.0f, 1.0f) * 0.14f;
                blend(x, y, 1.0f, 1.0f, 1.0f, stroke);
            }

            // Coral monogram plate (#F87171 -> #DC2626)
            float d_plate = sd_round_box(fx, fy, 48.0f, 44.0f, 23.0f, 14.0f, 4.5f);
            float a_plate = std::clamp(0.7f - d_plate, 0.0f, 1.0f);
            if (a_plate > 0.0f) {
                float tg = std::clamp((fx + fy - 42.0f) / 60.0f, 0.0f, 1.0f);
                blend(x, y,
                      (248.0f * (1.0f - tg) + 220.0f * tg) / 255.0f,
                      (113.0f * (1.0f - tg) + 38.0f * tg) / 255.0f,
                      (113.0f * (1.0f - tg) + 38.0f * tg) / 255.0f,
                      a_plate);
            }

            // White crisp "RD" monogram inside plate (R: x=31..44, D: x=50..64, y=36..52)
            float dr1 = sd_segment(fx, fy, 33.5f, 36.5f, 33.5f, 51.5f);
            float dr2 = sd_segment(fx, fy, 33.5f, 36.5f, 40.5f, 36.5f);
            float dr3 = sd_segment(fx, fy, 40.5f, 36.5f, 42.5f, 38.5f);
            float dr4 = sd_segment(fx, fy, 42.5f, 38.5f, 42.5f, 41.8f);
            float dr5 = sd_segment(fx, fy, 42.5f, 41.8f, 40.5f, 43.8f);
            float dr6 = sd_segment(fx, fy, 33.5f, 43.8f, 40.5f, 43.8f);
            float dr7 = sd_segment(fx, fy, 38.5f, 43.8f, 43.0f, 51.5f);
            float dd1 = sd_segment(fx, fy, 50.5f, 36.5f, 50.5f, 51.5f);
            float dd2 = sd_segment(fx, fy, 50.5f, 36.5f, 57.5f, 36.5f);
            float dd3 = sd_segment(fx, fy, 57.5f, 36.5f, 61.5f, 40.5f);
            float dd4 = sd_segment(fx, fy, 61.5f, 40.5f, 61.5f, 47.5f);
            float dd5 = sd_segment(fx, fy, 61.5f, 47.5f, 57.5f, 51.5f);
            float dd6 = sd_segment(fx, fy, 57.5f, 51.5f, 50.5f, 51.5f);
            float d_txt = std::min({dr1, dr2, dr3, dr4, dr5, dr6, dr7,
                                    dd1, dd2, dd3, dd4, dd5, dd6}) - 1.45f;
            float a_txt = std::clamp(0.75f - d_txt, 0.0f, 1.0f);
            if (a_txt > 0.0f) {
                blend(x, y, 1.0f, 1.0f, 1.0f, a_txt);
            }
        }
    }

    SDL_Texture* tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, kSz, kSz);
    if (tex) {
        SDL_UpdateTexture(tex, nullptr, rgba.data(), kSz * 4);
        SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
        SDL_SetTextureScaleMode(tex, SDL_SCALEMODE_LINEAR);
    }
    return tex;
}

} // namespace

int run_sdl3_client(const ClientConnectOptions& opts) {
    UdpSocket udp_sock;
    if (!udp_sock.bind_any(0)) {
        std::cerr << "Failed to bind client UDP socket\n";
        return 1;
    }
    udp_sock.configure_buffers(4 * 1024 * 1024, 4 * 1024 * 1024);

    TcpSocket sock;
    Endpoint host_udp_ep{};
    uint64_t relay_bridge_token = 0;
    bool udp_is_relayed = false;

    std::string net_path_label = "LAN Direct";
    if (!opts.relay_server.empty() && !opts.remote_id.empty()) {
        auto rres = relay_connect_client(
            opts.relay_server, opts.relay_port, opts.remote_id,
            opts.relay_token, udp_sock, 6000, opts.force_relay);
        if (!rres.ok) {
            std::cerr << "Relay connection failed: " << rres.error << "\n";
            return 1;
        }
        sock = std::move(rres.tcp_sock);
        host_udp_ep = rres.udp_ep;
        relay_bridge_token = rres.bridge_token;
        udp_is_relayed = rres.udp_is_relayed;
        net_path_label = udp_is_relayed ? "WAN Relay E2EE" : "WAN P2P";
    } else {
        sock = TcpSocket::connect_to(opts.host, opts.port, 5000);
        if (!sock.valid()) {
            std::cerr << "Failed to connect to " << opts.host << ":" << opts.port << "\n";
            return 1;
        }
    }

    SessionCipher cipher;
    std::string cid = load_or_create_client_id();
    uint32_t client_caps = kCapHevc | kCapAv1 | kCapChroma444 | kCapHdr10 | kCapFec;
    if (OpusAudioDecoder::is_compiled()) client_caps |= kCapOpus;
    if (OpusAudioEncoder::is_compiled()) client_caps |= kCapMicPassthrough;
    if (FFmpegVideoDecoder::has_vulkan_zero_copy_build()) client_caps |= kCapVulkanZeroCopy;

    HandshakeResult hs = perform_client_handshake(
        sock, opts.pin, opts.stream, get_local_hostname(), cipher, opts.encrypt,
        cid, opts.trusted_token, opts.request_pair, client_caps);
    if (!hs.ok) {
        std::cerr << "Handshake failed: " << hs.error << "\n";
        return 1;
    }

    if (!host_udp_ep.valid) {
        host_udp_ep = UdpSocket::resolve(opts.host, hs.udp_port);
    }

    std::cout << "[RaguDesk-Client] Connected to " << hs.peer_name
              << " (" << (relay_bridge_token ? opts.remote_id : opts.host)
              << " [" << net_path_label << "]"
              << ") session=" << hs.session_id
              << " displays=" << hs.displays.size() << std::endl;

    SecureTcpChannel tcp_ch;
    tcp_ch.attach(std::move(sock), cipher, opts.encrypt);

    SessionCipher udp_tx_cipher = cipher;
    SessionCipher udp_rx_cipher = cipher;
    std::mutex udp_tx_mu;
    uint64_t udp_tx_seq = 1;

    auto send_udp = [&](const std::vector<uint8_t>& payload) {
        std::lock_guard<std::mutex> lk(udp_tx_mu);
        auto pkt = build_udp_packet(hs.session_id, udp_tx_seq++, udp_tx_cipher, opts.encrypt,
                                    payload.data(), payload.size());
        if (udp_is_relayed && relay_bridge_token != 0) {
            pkt = pack_relay_udp(relay_bridge_token, pkt.data(), pkt.size());
        }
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
    std::atomic<bool> mic_enabled{opts.stream.mic_enabled != 0};
    std::atomic<bool> ptt_mode{opts.push_to_talk};
    std::atomic<bool> ptt_held{false};
    SharedClientState state;
    {
        std::lock_guard<std::mutex> lk(state.stats_mu);
        state.mic_active = (!ptt_mode.load() && mic_enabled.load());
    }

    FFmpegVideoDecoder decoder;
    if (!decoder.init(opts.stream.video_codec, opts.decoder_pref)) {
        std::cerr << "Failed to initialize FFmpeg video decoder\n";
        return 1;
    }
    {
        std::lock_guard<std::mutex> lk(state.stats_mu);
        state.decoder_name = decoder.name();
    }

    PulseAudioPlayback audio_out;
    bool audio_ok = (!opts.headless && opts.stream.audio_enabled) ? audio_out.init(48000, 2) : false;
    ImaAdpcmDecoder adpcm;
    OpusAudioDecoder opus_audio_dec;
    bool opus_audio_ok = false;
    uint32_t last_audio_seq = 0;
    std::vector<int16_t> opus_pcm;
    std::vector<int16_t> opus_plc;
    ImaAdpcm4chDecoder haptic_adpcm[kMaxGamepads];
    std::atomic<uint32_t> raw_hid_seq{1};
    std::atomic<uint32_t> mic_seq{1};

    LinuxGamepadClient gamepad_client;
    gamepad_client.on_connect = [&](const GamepadInfo& info) {
        if (!running.load()) return;
        tcp_ch.send_msg(TcpMsgType::GAMEPAD_CONNECT, serialize_gamepad_info(info));
        set_client_status(state,
                          "Gamepad: " + info.name +
                          (info.transport == GamepadTransport::RAW_HID_BT
                               ? " (Raw HID BT)"
                               : (info.transport == GamepadTransport::RAW_HID_USB
                                      ? " (Raw HID USB)"
                                      : " (SDL3)")));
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

        auto handle_completed_frames = [&]() {
            for (auto& rf : completed) {
                bool is_key = (rf.video_flags & kVideoFlagKeyframe) != 0;
                if (reassembler.waiting_for_idr() && !is_key) {
                    continue;
                }
                VideoCodec fcodec = video_codec_from_flags(rf.video_flags);
                if (fcodec != active_codec) {
                    decoder.init(fcodec, opts.decoder_pref);
                    active_codec = fcodec;
                    std::lock_guard<std::mutex> lk(state.stats_mu);
                    state.decoder_name = decoder.name();
                }
                DecodedFrame df;
                uint64_t dec0 = steady_now_us();
                bool ok_dec = decoder.decode(rf.data.data(), rf.data.size(), df);
                uint64_t dec1 = steady_now_us();
                if (ok_dec) {
                    auto t_now = std::chrono::steady_clock::now();
                    bool want_thumb = (!saved_first_thumb && t_now - connect_ts >= std::chrono::milliseconds(1500)) ||
                                      (saved_first_thumb && t_now - last_thumb >= std::chrono::seconds(15));
                    if (want_thumb && !opts.headless && !df.y.empty() && !df.u.empty() &&
                        df.width > 0 && df.height > 0 && df.y_stride >= df.width &&
                        df.color_depth == ColorDepth::BIT8_SDR) {
                        saved_first_thumb = true;
                        last_thumb = t_now;
                        constexpr uint32_t kTW = 320;
                        constexpr uint32_t kTH = 180;
                        std::vector<uint8_t> bgra(static_cast<size_t>(kTW) * kTH * 4u);
                        bool c444 = (df.chroma == ChromaFormat::YUV444 && !df.is_nv12);
                        uint32_t uv_h = c444 ? df.height : std::max<uint32_t>(1, df.height / 2);
                        for (uint32_t dy = 0; dy < kTH; ++dy) {
                            uint32_t sy = (dy * df.height) / kTH;
                            if (sy >= df.height) sy = df.height - 1;
                            uint32_t uvy = std::min<uint32_t>(c444 ? sy : (sy / 2), uv_h - 1);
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
                                    uint32_t uvx = c444 ? sx : (sx / 2);
                                    size_t u_off = static_cast<size_t>(uvy) * df.u_stride + uvx;
                                    size_t v_off = static_cast<size_t>(uvy) * df.v_stride + uvx;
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
                    {
                        std::lock_guard<std::mutex> slk(state.stats_mu);
                        state.decode_us = static_cast<uint32_t>(dec1 - dec0);
                        state.fec_recovered = reassembler.fec_recovered();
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
        };

        auto process_udp = [&](int n) {
            const uint8_t* raw_ptr = buf;
            size_t raw_len = static_cast<size_t>(n);
            uint64_t rtok = 0;
            const uint8_t* inner = nullptr;
            size_t inner_len = 0;
            if (unpack_relay_udp(raw_ptr, raw_len, rtok, inner, inner_len)) {
                if (inner_len == 0) return;
                raw_ptr = inner;
                raw_len = inner_len;
            }
            if (!parse_udp_packet(raw_ptr, raw_len, hs.session_id,
                                  udp_rx_cipher, opts.encrypt, payload) || payload.empty()) {
                return;
            }
            auto mtype = static_cast<UdpMsgType>(payload[0]);
            if (mtype == UdpMsgType::UDP_VIDEO_FRAG) {
                completed.clear();
                reassembler.push_fragment(payload.data(), payload.size(), completed);
                handle_completed_frames();
            } else if (mtype == UdpMsgType::UDP_VIDEO_FEC) {
                completed.clear();
                reassembler.push_fec_packet(payload.data(), payload.size(), completed);
                handle_completed_frames();
            } else if (mtype == UdpMsgType::UDP_AUDIO && audio_ok && !audio_muted) {
                ByteReader ar(payload);
                (void)ar.read_u8();
                uint32_t aseq = ar.read_u32();
                auto acodec = static_cast<AudioCodec>(ar.read_u8());
                uint16_t samples = ar.read_u16();
                (void)ar.read_u64();
                if (ar.ok() && samples > 0) {
                    if (acodec == AudioCodec::OPUS) {
                        if (!opus_audio_ok) {
                            opus_audio_ok = opus_audio_dec.init(48000, 2);
                        }
                        if (opus_audio_ok) {
                            if (last_audio_seq > 0 && aseq > last_audio_seq + 1 &&
                                aseq - last_audio_seq <= 4) {
                                uint32_t miss = aseq - last_audio_seq - 1;
                                for (uint32_t g = 0; g < miss; ++g) {
                                    if (opus_audio_dec.decode_plc(samples, opus_plc) && !opus_plc.empty()) {
                                        audio_out.write_frames(opus_plc.data(), opus_plc.size() / 2);
                                    }
                                }
                            }
                            if (opus_audio_dec.decode(ar.ptr(), ar.remaining(), samples, opus_pcm) &&
                                !opus_pcm.empty()) {
                                audio_out.write_frames(opus_pcm.data(), opus_pcm.size() / 2);
                                {
                                    std::lock_guard<std::mutex> slk(state.stats_mu);
                                    state.audio_codec_name = "OPUS";
                                }
                            }
                        }
                        last_audio_seq = aseq;
                    } else if (acodec == AudioCodec::IMA_ADPCM) {
                        auto pcm = adpcm.decode(ar.ptr(), ar.remaining(), samples);
                        if (!pcm.empty()) audio_out.write_frames(pcm.data(), pcm.size() / 2);
                        last_audio_seq = aseq;
                        {
                            std::lock_guard<std::mutex> slk(state.stats_mu);
                            state.audio_codec_name = "ADPCM";
                        }
                    } else if (acodec == AudioCodec::PCM16 && ar.remaining() >= samples * 4) {
                        audio_out.write_frames(reinterpret_cast<const int16_t*>(ar.ptr()), samples);
                        last_audio_seq = aseq;
                        {
                            std::lock_guard<std::mutex> slk(state.stats_mu);
                            state.audio_codec_name = "PCM16";
                        }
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
                uint32_t cur_rtt = 0;
                {
                    std::lock_guard<std::mutex> lk(state.stats_mu);
                    cur_rtt = state.rtt_us;
                }
                ByteWriter pw;
                pw.write_u64(steady_now_us());
                pw.write_u32(cur_rtt);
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
                    uint32_t hcap = 0, hjit = 0, hloss = 0, habr = 0;
                    bool hzc = false;
                    std::string henc_name;
                    if (r.remaining() >= 2 && r.read_u16() == 0x5632) {
                        hcap = r.read_u32();
                        hjit = r.read_u32();
                        hloss = r.read_u32();
                        habr = r.read_u32();
                        hzc = (r.read_u8() != 0);
                        henc_name = r.read_str16();
                    }
                    if (r.ok()) {
                        uint64_t now_us = steady_now_us();
                        std::lock_guard<std::mutex> lk(state.stats_mu);
                        state.rtt_us = (now_us > ts) ? static_cast<uint32_t>(now_us - ts) : 0;
                        state.host_fps = hfps;
                        state.host_encode_us = henc;
                        state.host_bitrate_kbps = hkbps;
                        if (hcap > 0 || !henc_name.empty()) {
                            state.host_capture_us = hcap;
                            state.jitter_us = hjit;
                            state.loss_permille = hloss;
                            state.abr_target_kbps = habr;
                            state.zero_copy_active = hzc;
                            if (!henc_name.empty()) state.encoder_name = henc_name;
                        }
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
                        set_client_status(state, "Saved: " + saved);
                    }
                    break;
                }
                case TcpMsgType::FILE_ACK: {
                    (void)r.read_u32();
                    uint8_t ok = r.read_u8();
                    std::string p = r.read_str16();
                    if (r.ok() && ok) {
                        set_client_status(state, "Uploaded -> " + p);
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
                        set_client_status(state, summary);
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
                        set_client_status(state, "Device paired for PIN-free login");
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

    std::thread mic_thread([&]() {
        PulseMicCapture mic_cap;
        OpusAudioEncoder mic_enc;
        bool cap_open = false;
        bool enc_open = false;
        constexpr size_t kMicFrames = 480;
        std::vector<int16_t> mpcm(kMicFrames);
        std::vector<uint8_t> mpkt;

        while (running) {
            const bool want_mic_open = !opts.headless && (mic_enabled.load(std::memory_order_relaxed) ||
                                                          ptt_mode.load(std::memory_order_relaxed));
            if (!want_mic_open) {
                if (cap_open) {
                    mic_cap.close();
                    cap_open = false;
                }
                if (enc_open) {
                    mic_enc.close();
                    enc_open = false;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
                continue;
            }
            if (!cap_open) {
                cap_open = mic_cap.init(48000, 1);
                if (!cap_open) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(200));
                    continue;
                }
                enc_open = mic_enc.init(48000, 1, 48, true);
            }
            if (!mic_cap.read_frames(mpcm.data(), kMicFrames)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                continue;
            }
            const bool tx_active = ptt_mode.load(std::memory_order_relaxed)
                                       ? ptt_held.load(std::memory_order_relaxed)
                                       : mic_enabled.load(std::memory_order_relaxed);
            if (!tx_active) {
                continue;
            }
            AudioCodec mcodec = AudioCodec::PCM16;
            bool encoded = (enc_open && mic_enc.encode(mpcm.data(), kMicFrames, mpkt) && !mpkt.empty());
            if (encoded) mcodec = AudioCodec::OPUS;

            ByteWriter mw(24 + (encoded ? mpkt.size() : mpcm.size() * sizeof(int16_t)));
            mw.write_u8(static_cast<uint8_t>(UdpMsgType::UDP_MIC_AUDIO));
            mw.write_u32(mic_seq.fetch_add(1, std::memory_order_relaxed));
            mw.write_u8(static_cast<uint8_t>(mcodec));
            mw.write_u16(static_cast<uint16_t>(kMicFrames));
            mw.write_u64(steady_now_us());
            if (encoded) {
                mw.write_bytes(mpkt.data(), mpkt.size());
            } else {
                mw.write_bytes(mpcm.data(), mpcm.size() * sizeof(int16_t));
            }
            send_udp(mw.data());
        }
        if (enc_open) mic_enc.close();
        if (cap_open) mic_cap.close();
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
                mic_thread.join();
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
        mic_thread.join();
        return 0;
    }

    // Native SDL3 Window + Hardware Renderer
    SDL_SetAppMetadata("RaguDesk", "2.0.0", "com.ragudesk.app");
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS | SDL_INIT_GAMEPAD)) {
        std::cerr << "SDL_Init failed: " << SDL_GetError() << "\n";
        running = false;
        tcp_ch.close();
        udp_thread.join();
        tcp_thread.join();
        mic_thread.join();
        return 1;
    }

    int init_w = hs.displays.empty() ? 1280 : std::min<int>(1600, hs.displays[0].width);
    int init_h = hs.displays.empty() ? 720 : std::min<int>(900, hs.displays[0].height);
    SDL_WindowFlags wflags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
    if (opts.fullscreen) wflags |= SDL_WINDOW_FULLSCREEN;

    std::string title = "RaguDesk 2.0 - " + hs.peer_name + " (" + opts.host + ")";
    SDL_Window* win = SDL_CreateWindow(title.c_str(), init_w, init_h, wflags);
    SDL_Renderer* ren = nullptr;
    if (win) {
        auto create_ren_props = [&](const char* driver_name, bool hdr10) -> SDL_Renderer* {
            SDL_PropertiesID rprops = SDL_CreateProperties();
            if (!rprops) return nullptr;
            if (driver_name) SDL_SetStringProperty(rprops, SDL_PROP_RENDERER_CREATE_NAME_STRING, driver_name);
            SDL_SetPointerProperty(rprops, SDL_PROP_RENDERER_CREATE_WINDOW_POINTER, win);
            SDL_SetNumberProperty(rprops, SDL_PROP_RENDERER_CREATE_PRESENT_VSYNC_NUMBER, 0);
            if (hdr10) {
                SDL_SetNumberProperty(rprops, SDL_PROP_RENDERER_CREATE_OUTPUT_COLORSPACE_NUMBER,
                                      static_cast<Sint64>(SDL_COLORSPACE_HDR10));
            }
            SDL_Renderer* r = SDL_CreateRendererWithProperties(rprops);
            SDL_DestroyProperties(rprops);
            return r;
        };
        if (opts.stream.color_depth == ColorDepth::BIT10_HDR) {
            ren = create_ren_props("vulkan", true);
        }
        if (!ren) ren = create_ren_props("vulkan", false);
        if (!ren) ren = SDL_CreateRenderer(win, nullptr);
    }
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
    {
        const char* rname = SDL_GetRendererName(ren);
        std::lock_guard<std::mutex> lk(state.stats_mu);
        state.renderer_name = rname ? rname : "sdl3";
    }
    if (opts.smooth_pacing) {
        if (!SDL_SetRenderVSync(ren, SDL_RENDERER_VSYNC_ADAPTIVE)) {
            SDL_SetRenderVSync(ren, 1);
        }
    } else {
        SDL_SetRenderVSync(ren, 0); // Lowest possible display latency
    }
    gamepad_client.start();

    SDL_Texture* tex = nullptr;
    uint32_t tex_w = 0, tex_h = 0;
    SDL_PixelFormat tex_fmt = SDL_PIXELFORMAT_UNKNOWN;
    std::vector<uint8_t> rgba_444_scratch;
    SwsContext* yuv444_sws = nullptr;
    uint32_t yuv444_sws_w = 0, yuv444_sws_h = 0;
    SwsContext* p010_sws = nullptr;
    uint32_t p010_sws_w = 0, p010_sws_h = 0;
    bool stats_overlay_visible = false;
    uint32_t last_render_us = 0;
    std::deque<float> lat_hist_ms;
    const float mouse_sens = std::clamp(opts.mouse_sensitivity, 0.25f, 3.0f);
    SDL_Texture* favicon_tex = create_ragudesk_favicon_texture(ren);
    SDL_Cursor* active_cursor = nullptr;
    SDL_Cursor* cur_pointer = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_POINTER);
    SDL_Cursor* cur_move = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_MOVE);
    SDL_Cursor* cur_default = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_DEFAULT);
    bool remote_cursor_visible = true;

    enum class HudMode { Expanded, Bubble };
    enum HudBtnId {
        kHudBtnNone = 0,
        kHudBtnBubble,
        kHudBtnFavicon,
        kHudBtnFullscreen,
        kHudBtnGameMode,
        kHudBtnAudio,
        kHudBtnMic,
        kHudBtnDisplay,
        kHudBtnDisconnect,
        kHudBtnMinimize,
    };
    struct HudBtn {
        SDL_FRect rect{};
        std::string label;
        int id = kHudBtnNone;
        bool active = false;
        bool danger = false;
    };

    static constexpr float kHudMargin = 10.0f;
    static constexpr float kHudPillH = 38.0f;
    static constexpr float kHudBubbleSize = 42.0f;

    HudMode hud_mode = HudMode::Expanded;
    float hud_anchor_nx = 0.5f;
    float hud_anchor_ny = 0.0f;
    SDL_FRect hud_rect{0, 0, 0, 0};
    SDL_FRect hud_favicon_rect{0, 0, 0, 0};
    SDL_FRect hud_telem_rect{0, 0, 0, 0};
    float hud_grip_x = 0.0f;
    SDL_FPoint hud_dot_pt{0, 0};
    bool hud_favicon_on_right = false;
    std::vector<HudBtn> hud_buttons;
    bool hud_pointer_down = false;
    bool hud_dragging = false;
    float hud_drag_start_x = 0.0f;
    float hud_drag_start_y = 0.0f;
    float hud_drag_orig_left = 0.0f;
    float hud_drag_orig_top = 0.0f;
    int hud_down_btn = kHudBtnNone;
    bool hovered_hud_area = false;
    int hovered_hud_btn = kHudBtnNone;
    uint32_t held_remote_buttons = 0;

    bool relative_mouse = false;
    bool is_fullscreen = opts.fullscreen;
    uint16_t current_display = opts.stream.display_index;
    StreamConfig live_cfg = opts.stream;
    uint32_t mouse_seq = 1;
    uint32_t file_tid = 100;

    std::string last_local_clip;
    auto last_clip_poll = std::chrono::steady_clock::now();
    SDL_FRect video_dst{0, 0, static_cast<float>(init_w), static_cast<float>(init_h)};

    auto compute_hud_layout = [&](float cw, float ch) {
        hud_buttons.clear();
        if (hud_mode == HudMode::Bubble) {
            float avail_x = std::max(0.0f, cw - 2.0f * kHudMargin - kHudBubbleSize);
            float avail_y = std::max(0.0f, ch - 2.0f * kHudMargin - kHudBubbleSize);
            float bx = kHudMargin + std::clamp(hud_anchor_nx, 0.0f, 1.0f) * avail_x;
            float by = kHudMargin + std::clamp(hud_anchor_ny, 0.0f, 1.0f) * avail_y;
            hud_rect = SDL_FRect{bx, by, kHudBubbleSize, kHudBubbleSize};
            hud_favicon_rect = hud_rect;
            hud_telem_rect = SDL_FRect{0, 0, 0, 0};
            hud_grip_x = 0.0f;
            hud_dot_pt = SDL_FPoint{bx + kHudBubbleSize - 6.5f, by + kHudBubbleSize - 6.5f};
            hud_buttons.push_back({hud_rect, "", kHudBtnBubble, false, false});
            return;
        }

        bool compact = (cw < 880.0f);
        bool has_multi_disp = (hs.displays.size() > 1);
        float min_w = 24.0f;
        float exit_w = compact ? 46.0f : 94.0f;
        float disp_w = has_multi_disp ? (compact ? 46.0f : 70.0f) : 0.0f;
        float aud_w = compact ? 52.0f : 56.0f;
        float mic_w = compact ? 48.0f : 62.0f;
        float game_w = compact ? 46.0f : 110.0f;
        float full_w = compact ? 46.0f : (is_fullscreen ? 110.0f : 96.0f);
        float btns_w = min_w + exit_w + disp_w + aud_w + mic_w + game_w + full_w +
                       (has_multi_disp ? 30.0f : 25.0f);

        float ideal_pill_w = (compact ? 210.0f : 310.0f) + btns_w;
        float max_avail = std::max(300.0f, cw - 2.0f * kHudMargin);
        float px_min = std::min(560.0f, max_avail);
        float pill_w = std::clamp(ideal_pill_w, px_min, max_avail);

        float avail_x = std::max(0.0f, cw - 2.0f * kHudMargin - pill_w);
        float avail_y = std::max(0.0f, ch - 2.0f * kHudMargin - kHudPillH);
        float px = kHudMargin + std::clamp(hud_anchor_nx, 0.0f, 1.0f) * avail_x;
        float py = kHudMargin + std::clamp(hud_anchor_ny, 0.0f, 1.0f) * avail_y;
        hud_rect = SDL_FRect{px, py, pill_w, kHudPillH};
        hud_favicon_on_right = (hud_anchor_nx > 0.65f);

        std::string full_lbl = compact ? "Full" : (is_fullscreen ? "Window [F11]" : "Full [F11]");
        std::string game_lbl = compact ? "Game" : "Game [C+A+G]";
        std::string aud_lbl = audio_muted.load() ? "Muted" : "Audio";
        std::string mic_lbl = ptt_mode.load()
                                  ? (ptt_held.load() ? "PTT*" : "PTT")
                                  : (mic_enabled.load() ? "Mic ON" : "Mic");
        bool mic_hi = ptt_mode.load() ? ptt_held.load() : mic_enabled.load();
        std::string disp_lbl = compact ? "Disp" : "Display";
        std::string exit_lbl = compact ? "Exit" : "Disconnect";

        if (!hud_favicon_on_right) {
            hud_favicon_rect = SDL_FRect{px + 5.0f, py + 4.0f, 30.0f, 30.0f};
            hud_buttons.push_back({hud_favicon_rect, "", kHudBtnFavicon, false, false});
            hud_grip_x = px + 42.0f;
            hud_dot_pt = SDL_FPoint{px + 57.0f, py + kHudPillH * 0.5f};

            float rx = px + pill_w - 6.0f;
            auto push_btn = [&](float bw, const std::string& lbl, int id, bool active, bool danger) {
                float bx0 = rx - bw;
                hud_buttons.push_back({SDL_FRect{bx0, py + 7.0f, bw, kHudPillH - 14.0f}, lbl, id, active, danger});
                rx = bx0 - 5.0f;
            };
            push_btn(min_w, "", kHudBtnMinimize, false, false);
            push_btn(exit_w, exit_lbl, kHudBtnDisconnect, false, true);
            if (has_multi_disp) {
                push_btn(disp_w, disp_lbl, kHudBtnDisplay, false, false);
            }
            push_btn(aud_w, aud_lbl, kHudBtnAudio, audio_muted.load(), false);
            push_btn(mic_w, mic_lbl, kHudBtnMic, mic_hi, false);
            push_btn(game_w, game_lbl, kHudBtnGameMode, relative_mouse, false);
            push_btn(full_w, full_lbl, kHudBtnFullscreen, is_fullscreen, false);

            float tx0 = px + 66.0f;
            hud_telem_rect = SDL_FRect{tx0, py, std::max(0.0f, rx - 6.0f - tx0), kHudPillH};
        } else {
            hud_favicon_rect = SDL_FRect{px + pill_w - 35.0f, py + 4.0f, 30.0f, 30.0f};
            hud_buttons.push_back({hud_favicon_rect, "", kHudBtnFavicon, false, false});
            hud_buttons.push_back({SDL_FRect{px + 6.0f, py + 7.0f, min_w, kHudPillH - 14.0f},
                                   "", kHudBtnMinimize, false, false});
            hud_grip_x = px + 12.0f + min_w;
            hud_dot_pt = SDL_FPoint{hud_grip_x + 15.0f, py + kHudPillH * 0.5f};

            float rx = px + pill_w - 41.0f;
            auto push_btn = [&](float bw, const std::string& lbl, int id, bool active, bool danger) {
                float bx0 = rx - bw;
                hud_buttons.push_back({SDL_FRect{bx0, py + 7.0f, bw, kHudPillH - 14.0f}, lbl, id, active, danger});
                rx = bx0 - 5.0f;
            };
            push_btn(exit_w, exit_lbl, kHudBtnDisconnect, false, true);
            if (has_multi_disp) {
                push_btn(disp_w, disp_lbl, kHudBtnDisplay, false, false);
            }
            push_btn(aud_w, aud_lbl, kHudBtnAudio, audio_muted.load(), false);
            push_btn(mic_w, mic_lbl, kHudBtnMic, mic_hi, false);
            push_btn(game_w, game_lbl, kHudBtnGameMode, relative_mouse, false);
            push_btn(full_w, full_lbl, kHudBtnFullscreen, is_fullscreen, false);

            float tx0 = hud_dot_pt.x + 9.0f;
            hud_telem_rect = SDL_FRect{tx0, py, std::max(0.0f, rx - 6.0f - tx0), kHudPillH};
        }
    };

    auto point_in_rect = [](float x, float y, const SDL_FRect& r) {
        return x >= r.x && x <= r.x + r.w && y >= r.y && y <= r.y + r.h;
    };

    auto hit_test_hud_button = [&](float x, float y) -> int {
        if (!point_in_rect(x, y, hud_rect)) return kHudBtnNone;
        if (hud_mode == HudMode::Bubble) return kHudBtnBubble;
        for (const auto& b : hud_buttons) {
            if (point_in_rect(x, y, b.rect)) return b.id;
        }
        return kHudBtnNone;
    };

    auto sync_hud_cursor = [&]() {
        if (relative_mouse) return;
        if (hud_dragging) {
            SDL_ShowCursor();
            if (cur_move) SDL_SetCursor(cur_move);
        } else if (hovered_hud_area) {
            SDL_ShowCursor();
            if (hud_mode == HudMode::Bubble || hovered_hud_btn != kHudBtnNone) {
                if (cur_pointer) SDL_SetCursor(cur_pointer);
            } else {
                if (cur_move) SDL_SetCursor(cur_move);
            }
        } else {
            if (!remote_cursor_visible) {
                SDL_HideCursor();
            } else {
                SDL_ShowCursor();
                if (active_cursor) SDL_SetCursor(active_cursor);
                else if (cur_default) SDL_SetCursor(cur_default);
            }
        }
    };

    auto send_live_stream_config = [&]() {
        ByteWriter cw;
        cw.write_u16(live_cfg.display_index);
        cw.write_u16(live_cfg.target_fps);
        cw.write_u32(live_cfg.bitrate_kbps);
        cw.write_u8(static_cast<uint8_t>(live_cfg.video_codec));
        cw.write_u8(static_cast<uint8_t>(live_cfg.audio_codec));
        cw.write_u8(live_cfg.audio_enabled);
        cw.write_u8(live_cfg.low_latency_mode);
        cw.write_u16(live_cfg.desired_width);
        cw.write_u16(live_cfg.desired_height);
        cw.write_u8(live_cfg.virtual_display_mode);
        write_stream_config_v2_ext(cw, live_cfg);
        tcp_ch.send_msg(TcpMsgType::STREAM_CONFIG, cw.data());
    };

    auto select_display = [&](uint16_t idx) {
        if (hs.displays.empty() || idx >= hs.displays.size()) return;
        current_display = idx;
        live_cfg.display_index = hs.displays[idx].index;
        send_live_stream_config();
        set_client_status(state, "Monitor " + std::to_string(idx + 1) + ": " + hs.displays[idx].name);
    };

    auto switch_next_display = [&]() {
        if (hs.displays.size() <= 1) return;
        select_display(static_cast<uint16_t>((current_display + 1) % hs.displays.size()));
    };

    auto toggle_game_mode = [&]() {
        relative_mouse = !relative_mouse;
        hud_pointer_down = false;
        hud_dragging = false;
        hud_down_btn = kHudBtnNone;
        hovered_hud_area = false;
        hovered_hud_btn = kHudBtnNone;
        SDL_SetWindowRelativeMouseMode(win, relative_mouse);
        set_client_status(state, relative_mouse ? "Game Mode ON (Ctrl+Alt+G)" : "Game Mode OFF");
    };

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
        int win_w = 1, win_h = 1;
        SDL_GetWindowSize(win, &win_w, &win_h);
        compute_hud_layout(static_cast<float>(std::max(1, win_w)),
                           static_cast<float>(std::max(1, win_h)));

        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            switch (ev.type) {
                case SDL_EVENT_QUIT:
                    running = false;
                    break;
                case SDL_EVENT_WINDOW_FOCUS_LOST:
                    hud_pointer_down = false;
                    hud_dragging = false;
                    hud_down_btn = kHudBtnNone;
                    held_remote_buttons = 0;
                    if (ptt_held.exchange(false)) {
                        std::lock_guard<std::mutex> slk(state.stats_mu);
                        state.mic_active = false;
                    }
                    if (relative_mouse) {
                        toggle_game_mode();
                    }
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
                        toggle_game_mode();
                        sync_hud_cursor();
                        continue;
                    }
                    if (down && ctrl_alt && ev.key.scancode == SDL_SCANCODE_H) {
                        hud_mode = (hud_mode == HudMode::Expanded) ? HudMode::Bubble : HudMode::Expanded;
                        SDL_GetWindowSize(win, &win_w, &win_h);
                        compute_hud_layout(static_cast<float>(std::max(1, win_w)),
                                           static_cast<float>(std::max(1, win_h)));
                        if (hud_mode == HudMode::Bubble) {
                            set_client_status(state, "HUD minimized to icon (Ctrl+Alt+H)");
                        }
                        sync_hud_cursor();
                        continue;
                    }
                    if (down && ctrl_alt && ev.key.scancode == SDL_SCANCODE_M) {
                        bool next_mute = !audio_muted.load();
                        audio_muted = next_mute;
                        set_client_status(state, next_mute ? "Audio Muted (Ctrl+Alt+M)" : "Audio Unmuted");
                        continue;
                    }
                    if (down && ctrl_alt && ev.key.scancode == SDL_SCANCODE_V) {
                        bool next_mic = !mic_enabled.load();
                        mic_enabled = next_mic;
                        if (next_mic && ptt_mode.load()) {
                            ptt_mode = false;
                            ptt_held = false;
                        }
                        live_cfg.mic_enabled = next_mic ? 1 : 0;
                        {
                            std::lock_guard<std::mutex> slk(state.stats_mu);
                            state.mic_active = (!ptt_mode.load() && next_mic);
                        }
                        send_live_stream_config();
                        set_client_status(state, next_mic ? "Mic Passthrough ON (Ctrl+Alt+V)" : "Mic Passthrough OFF");
                        continue;
                    }
                    if (down && ctrl_alt && ev.key.scancode == SDL_SCANCODE_P) {
                        bool next_ptt = !ptt_mode.load();
                        ptt_mode = next_ptt;
                        ptt_held = false;
                        if (next_ptt) {
                            mic_enabled = true;
                            live_cfg.mic_enabled = 1;
                            send_live_stream_config();
                        }
                        {
                            std::lock_guard<std::mutex> slk(state.stats_mu);
                            state.mic_active = (!next_ptt && mic_enabled.load());
                        }
                        set_client_status(state, next_ptt ? "Push-to-Talk ON (Hold Right Alt | Ctrl+Alt+P)"
                                                          : "Push-to-Talk OFF");
                        continue;
                    }
                    if (ptt_mode.load() && ev.key.scancode == SDL_SCANCODE_RALT) {
                        ptt_held = down;
                        {
                            std::lock_guard<std::mutex> slk(state.stats_mu);
                            state.mic_active = down;
                        }
                        continue;
                    }
                    if (down && ctrl_alt && ev.key.scancode == SDL_SCANCODE_O) {
                        stats_overlay_visible = !stats_overlay_visible;
                        set_client_status(state, stats_overlay_visible ? "Performance Overlay ON (Ctrl+Alt+O)" : "Performance Overlay OFF");
                        continue;
                    }
                    if (down && ctrl_alt && ev.key.scancode == SDL_SCANCODE_D && hs.displays.size() > 1) {
                        switch_next_display();
                        continue;
                    }
                    if (down && ctrl_alt &&
                        (ev.key.scancode == SDL_SCANCODE_1 || ev.key.scancode == SDL_SCANCODE_2 ||
                         ev.key.scancode == SDL_SCANCODE_3 || ev.key.scancode == SDL_SCANCODE_4)) {
                        uint16_t idx = static_cast<uint16_t>(ev.key.scancode - SDL_SCANCODE_1);
                        if (idx < hs.displays.size()) select_display(idx);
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
                    if (hud_pointer_down) {
                        float dx = ev.motion.x - hud_drag_start_x;
                        float dy = ev.motion.y - hud_drag_start_y;
                        bool draggable = (hud_mode == HudMode::Bubble) ||
                                         (hud_down_btn == kHudBtnNone) ||
                                         (hud_down_btn == kHudBtnFavicon);
                        if (draggable && !hud_dragging && (dx * dx + dy * dy >= 25.0f)) {
                            hud_dragging = true;
                        }
                        if (hud_dragging) {
                            SDL_GetWindowSize(win, &win_w, &win_h);
                            float cw = static_cast<float>(std::max(1, win_w));
                            float ch = static_cast<float>(std::max(1, win_h));
                            float rw = std::max(1.0f, hud_rect.w);
                            float rh = std::max(1.0f, hud_rect.h);
                            float avail_x = std::max(0.0f, cw - 2.0f * kHudMargin - rw);
                            float avail_y = std::max(0.0f, ch - 2.0f * kHudMargin - rh);
                            float nl = std::clamp(hud_drag_orig_left + dx, kHudMargin, kHudMargin + avail_x);
                            float nt = std::clamp(hud_drag_orig_top + dy, kHudMargin, kHudMargin + avail_y);
                            hud_anchor_nx = (avail_x > 1.0f) ? std::clamp((nl - kHudMargin) / avail_x, 0.0f, 1.0f) : 0.5f;
                            hud_anchor_ny = (avail_y > 1.0f) ? std::clamp((nt - kHudMargin) / avail_y, 0.0f, 1.0f) : 0.0f;
                            compute_hud_layout(cw, ch);
                            sync_hud_cursor();
                        }
                        break;
                    }

                    hovered_hud_area = (!relative_mouse && held_remote_buttons == 0 &&
                                        point_in_rect(ev.motion.x, ev.motion.y, hud_rect));
                    hovered_hud_btn = hovered_hud_area ? hit_test_hud_button(ev.motion.x, ev.motion.y) : kHudBtnNone;
                    sync_hud_cursor();
                    if (hovered_hud_area) {
                        break;
                    }

                    ByteWriter mw;
                    mw.write_u8(static_cast<uint8_t>(UdpMsgType::UDP_MOUSE_MOVE));
                    mw.write_u32(mouse_seq++);
                    if (relative_mouse) {
                        mw.write_u8(kMouseFlagRelative);
                        mw.write_f32(ev.motion.xrel * mouse_sens);
                        mw.write_f32(ev.motion.yrel * mouse_sens);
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
                    bool is_down = (ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN);
                    if (is_down && ev.button.button == SDL_BUTTON_LEFT &&
                        !relative_mouse && held_remote_buttons == 0 &&
                        point_in_rect(ev.button.x, ev.button.y, hud_rect)) {
                        hud_pointer_down = true;
                        hud_dragging = false;
                        hud_drag_start_x = ev.button.x;
                        hud_drag_start_y = ev.button.y;
                        hud_drag_orig_left = hud_rect.x;
                        hud_drag_orig_top = hud_rect.y;
                        hud_down_btn = (hud_mode == HudMode::Bubble)
                                           ? kHudBtnBubble
                                           : hit_test_hud_button(ev.button.x, ev.button.y);
                        sync_hud_cursor();
                        break;
                    }
                    if (!is_down && ev.button.button == SDL_BUTTON_LEFT && hud_pointer_down) {
                        bool was_drag = hud_dragging;
                        int down_btn = hud_down_btn;
                        hud_pointer_down = false;
                        hud_dragging = false;
                        hud_down_btn = kHudBtnNone;
                        SDL_GetWindowSize(win, &win_w, &win_h);
                        float cw = static_cast<float>(std::max(1, win_w));
                        float ch = static_cast<float>(std::max(1, win_h));
                        if (!was_drag) {
                            if (hud_mode == HudMode::Bubble) {
                                if (point_in_rect(ev.button.x, ev.button.y, hud_rect)) {
                                    hud_mode = HudMode::Expanded;
                                    compute_hud_layout(cw, ch);
                                }
                            } else {
                                int up_btn = hit_test_hud_button(ev.button.x, ev.button.y);
                                if (up_btn != kHudBtnNone && up_btn == down_btn) {
                                    if (up_btn == kHudBtnFavicon || up_btn == kHudBtnMinimize) {
                                        hud_mode = HudMode::Bubble;
                                        compute_hud_layout(cw, ch);
                                        set_client_status(state, "HUD minimized to icon (Ctrl+Alt+H)");
                                    } else if (up_btn == kHudBtnFullscreen) {
                                        is_fullscreen = !is_fullscreen;
                                        SDL_SetWindowFullscreen(win, is_fullscreen);
                                    } else if (up_btn == kHudBtnGameMode) {
                                        toggle_game_mode();
                                    } else if (up_btn == kHudBtnAudio) {
                                        bool next_mute = !audio_muted.load();
                                        audio_muted = next_mute;
                                        set_client_status(state, next_mute ? "Audio Muted" : "Audio Unmuted");
                                    } else if (up_btn == kHudBtnMic) {
                                        if (ptt_mode.load()) {
                                            ptt_mode = false;
                                            ptt_held = false;
                                            mic_enabled = true;
                                            live_cfg.mic_enabled = 1;
                                            {
                                                std::lock_guard<std::mutex> slk(state.stats_mu);
                                                state.mic_active = true;
                                            }
                                            send_live_stream_config();
                                            set_client_status(state, "Mic Passthrough ON (Open Mic)");
                                        } else {
                                            bool next_mic = !mic_enabled.load();
                                            mic_enabled = next_mic;
                                            live_cfg.mic_enabled = next_mic ? 1 : 0;
                                            {
                                                std::lock_guard<std::mutex> slk(state.stats_mu);
                                                state.mic_active = next_mic;
                                            }
                                            send_live_stream_config();
                                            set_client_status(state, next_mic ? "Mic Passthrough ON (Ctrl+Alt+V)"
                                                                              : "Mic Passthrough OFF");
                                        }
                                    } else if (up_btn == kHudBtnDisplay) {
                                        switch_next_display();
                                    } else if (up_btn == kHudBtnDisconnect) {
                                        running = false;
                                    }
                                }
                            }
                        }
                        hovered_hud_area = (!relative_mouse && point_in_rect(ev.button.x, ev.button.y, hud_rect));
                        hovered_hud_btn = hovered_hud_area ? hit_test_hud_button(ev.button.x, ev.button.y) : kHudBtnNone;
                        sync_hud_cursor();
                        break;
                    }
                    if (!relative_mouse && held_remote_buttons == 0 &&
                        point_in_rect(ev.button.x, ev.button.y, hud_rect)) {
                        break;
                    }

                    uint32_t bit = (ev.button.button < 16) ? (1u << ev.button.button) : 0u;
                    if (is_down) held_remote_buttons |= bit;
                    else held_remote_buttons &= ~bit;

                    float nx = -1.0f, ny = -1.0f;
                    if (!relative_mouse) {
                        map_window_to_norm(ev.button.x, ev.button.y, nx, ny);
                    }
                    ByteWriter bw;
                    bw.write_u8(map_sdl_button(ev.button.button));
                    bw.write_u8(is_down ? 1 : 0);
                    bw.write_f32(nx);
                    bw.write_f32(ny);
                    tcp_ch.send_msg(TcpMsgType::INPUT_MOUSE_BUTTON, bw.data());
                    break;
                }
                case SDL_EVENT_MOUSE_WHEEL: {
                    if (!relative_mouse && hovered_hud_area) {
                        break;
                    }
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
                    remote_cursor_visible = false;
                } else {
                    remote_cursor_visible = true;
                    SDL_Surface* surf = SDL_CreateSurfaceFrom(
                        ci.width, ci.height, SDL_PIXELFORMAT_RGBA32,
                        ci.rgba.data(), ci.width * 4);
                    if (surf) {
                        SDL_Cursor* nc = SDL_CreateColorCursor(surf, ci.hot_x, ci.hot_y);
                        SDL_DestroySurface(surf);
                        if (nc) {
                            if (active_cursor) SDL_DestroyCursor(active_cursor);
                            active_cursor = nc;
                        }
                    }
                }
                sync_hud_cursor();
            }
        }

        // Upload latest video frame if arrived
        uint64_t frame_render_t0 = steady_now_us();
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
            SDL_PixelFormat want_fmt = SDL_PIXELFORMAT_IYUV;
            if (df.is_nv12) {
                want_fmt = (df.color_depth == ColorDepth::BIT10_HDR)
                               ? SDL_PIXELFORMAT_P010
                               : SDL_PIXELFORMAT_NV12;
            } else if (df.chroma == ChromaFormat::YUV444) {
                want_fmt = SDL_PIXELFORMAT_RGBA32;
            }

            if (!tex || tex_w != df.width || tex_h != df.height || tex_fmt != want_fmt) {
                if (tex) SDL_DestroyTexture(tex);
                auto make_stream_tex = [&](SDL_PixelFormat pfmt) -> SDL_Texture* {
                    SDL_PropertiesID tprops = SDL_CreateProperties();
                    if (!tprops) {
                        return SDL_CreateTexture(ren, pfmt, SDL_TEXTUREACCESS_STREAMING,
                                                 static_cast<int>(df.width), static_cast<int>(df.height));
                    }
                    SDL_SetNumberProperty(tprops, SDL_PROP_TEXTURE_CREATE_FORMAT_NUMBER, static_cast<Sint64>(pfmt));
                    SDL_SetNumberProperty(tprops, SDL_PROP_TEXTURE_CREATE_ACCESS_NUMBER,
                                          static_cast<Sint64>(SDL_TEXTUREACCESS_STREAMING));
                    SDL_SetNumberProperty(tprops, SDL_PROP_TEXTURE_CREATE_WIDTH_NUMBER, static_cast<Sint64>(df.width));
                    SDL_SetNumberProperty(tprops, SDL_PROP_TEXTURE_CREATE_HEIGHT_NUMBER, static_cast<Sint64>(df.height));
                    if (pfmt == SDL_PIXELFORMAT_P010) {
                        SDL_SetNumberProperty(tprops, SDL_PROP_TEXTURE_CREATE_COLORSPACE_NUMBER,
                                              static_cast<Sint64>(SDL_COLORSPACE_HDR10));
                    } else if (pfmt == SDL_PIXELFORMAT_NV12 || pfmt == SDL_PIXELFORMAT_IYUV) {
                        SDL_SetNumberProperty(tprops, SDL_PROP_TEXTURE_CREATE_COLORSPACE_NUMBER,
                                              static_cast<Sint64>(SDL_COLORSPACE_BT709_LIMITED));
                    }
                    SDL_Texture* t = SDL_CreateTextureWithProperties(ren, tprops);
                    SDL_DestroyProperties(tprops);
                    if (!t) {
                        t = SDL_CreateTexture(ren, pfmt, SDL_TEXTUREACCESS_STREAMING,
                                              static_cast<int>(df.width), static_cast<int>(df.height));
                    }
                    return t;
                };
                tex = make_stream_tex(want_fmt);
                if (!tex && want_fmt == SDL_PIXELFORMAT_P010) {
                    want_fmt = SDL_PIXELFORMAT_RGBA32;
                    tex = make_stream_tex(want_fmt);
                }
                tex_w = df.width;
                tex_h = df.height;
                tex_fmt = want_fmt;
            }
            if (tex) {
                if (tex_fmt == SDL_PIXELFORMAT_NV12 || tex_fmt == SDL_PIXELFORMAT_P010) {
                    SDL_UpdateNVTexture(tex, nullptr,
                                        df.y.data(), static_cast<int>(df.y_stride),
                                        df.u.data(), static_cast<int>(df.u_stride));
                } else if (tex_fmt == SDL_PIXELFORMAT_IYUV) {
                    SDL_UpdateYUVTexture(tex, nullptr,
                                         df.y.data(), static_cast<int>(df.y_stride),
                                         df.u.data(), static_cast<int>(df.u_stride),
                                         df.v.data(), static_cast<int>(df.v_stride));
                } else if (tex_fmt == SDL_PIXELFORMAT_RGBA32 && df.chroma == ChromaFormat::YUV444) {
                    if (!yuv444_sws || yuv444_sws_w != df.width || yuv444_sws_h != df.height) {
                        if (yuv444_sws) sws_freeContext(yuv444_sws);
                        yuv444_sws = sws_getContext(
                            static_cast<int>(df.width), static_cast<int>(df.height), AV_PIX_FMT_YUV444P,
                            static_cast<int>(df.width), static_cast<int>(df.height), AV_PIX_FMT_RGBA,
                            SWS_FAST_BILINEAR, nullptr, nullptr, nullptr);
                        if (yuv444_sws) {
                            const int* coeffs = sws_getCoefficients(SWS_CS_ITU709);
                            sws_setColorspaceDetails(yuv444_sws, coeffs, 0, coeffs, 1, 0, 1 << 16, 1 << 16);
                        }
                        yuv444_sws_w = df.width;
                        yuv444_sws_h = df.height;
                    }
                    rgba_444_scratch.resize(static_cast<size_t>(df.width) * df.height * 4u);
                    if (yuv444_sws) {
                        const uint8_t* src_slices[4] = {df.y.data(), df.u.data(), df.v.data(), nullptr};
                        int src_strides[4] = {static_cast<int>(df.y_stride),
                                              static_cast<int>(df.u_stride),
                                              static_cast<int>(df.v_stride), 0};
                        uint8_t* dst_slices[4] = {rgba_444_scratch.data(), nullptr, nullptr, nullptr};
                        int dst_strides[4] = {static_cast<int>(df.width * 4u), 0, 0, 0};
                        sws_scale(yuv444_sws, src_slices, src_strides, 0,
                                  static_cast<int>(df.height), dst_slices, dst_strides);
                    }
                    SDL_UpdateTexture(tex, nullptr, rgba_444_scratch.data(), static_cast<int>(df.width * 4u));
                } else if (tex_fmt == SDL_PIXELFORMAT_RGBA32 &&
                           df.color_depth == ColorDepth::BIT10_HDR && df.is_nv12) {
                    if (!p010_sws || p010_sws_w != df.width || p010_sws_h != df.height) {
                        if (p010_sws) sws_freeContext(p010_sws);
                        p010_sws = sws_getContext(
                            static_cast<int>(df.width), static_cast<int>(df.height), AV_PIX_FMT_P010LE,
                            static_cast<int>(df.width), static_cast<int>(df.height), AV_PIX_FMT_RGBA,
                            SWS_FAST_BILINEAR, nullptr, nullptr, nullptr);
                        if (p010_sws) {
                            const int* coeffs = sws_getCoefficients(SWS_CS_BT2020);
                            sws_setColorspaceDetails(p010_sws, coeffs, 0, coeffs, 1, 0, 1 << 16, 1 << 16);
                        }
                        p010_sws_w = df.width;
                        p010_sws_h = df.height;
                    }
                    rgba_444_scratch.resize(static_cast<size_t>(df.width) * df.height * 4u);
                    if (p010_sws) {
                        const uint8_t* src_slices[4] = {df.y.data(), df.u.data(), nullptr, nullptr};
                        int src_strides[4] = {static_cast<int>(df.y_stride),
                                              static_cast<int>(df.u_stride), 0, 0};
                        uint8_t* dst_slices[4] = {rgba_444_scratch.data(), nullptr, nullptr, nullptr};
                        int dst_strides[4] = {static_cast<int>(df.width * 4u), 0, 0, 0};
                        sws_scale(p010_sws, src_slices, src_strides, 0,
                                  static_cast<int>(df.height), dst_slices, dst_strides);
                    }
                    SDL_UpdateTexture(tex, nullptr, rgba_444_scratch.data(), static_cast<int>(df.width * 4u));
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

        // Render Coral-Obsidian Movable/Collapsible HUD Pill or Floating Favicon Bubble
        {
            SDL_GetWindowSize(win, &win_w, &win_h);
            float cw = static_cast<float>(std::max(1, win_w));
            float ch = static_cast<float>(std::max(1, win_h));
            float sx = static_cast<float>(out_w) / cw;
            float sy = static_cast<float>(out_h) / ch;
            SDL_SetRenderScale(ren, sx, sy);
            compute_hud_layout(cw, ch);

            uint32_t cfps = 0, rtt = 0;
            std::string st_txt;
            std::chrono::steady_clock::time_point st_ts{};
            {
                std::lock_guard<std::mutex> lk(state.stats_mu);
                cfps = state.client_fps;
                rtt = state.rtt_us;
                st_txt = state.last_status;
                st_ts = state.last_status_ts;
            }
            bool toast_active = !st_txt.empty() &&
                (std::chrono::steady_clock::now() - st_ts < std::chrono::milliseconds(3500));

            constexpr SDL_FColor kColBg         = rgba_f(17, 23, 34, 235);
            constexpr SDL_FColor kColBgDark     = rgba_f(10, 12, 18, 255);
            constexpr SDL_FColor kColBorder     = rgba_f(255, 255, 255, 36);
            constexpr SDL_FColor kColCoral      = rgba_f(233, 83, 79, 255);
            constexpr SDL_FColor kColCoralGlow  = rgba_f(244, 162, 132, 210);
            constexpr SDL_FColor kColEmerald    = rgba_f(52, 211, 153, 255);
            constexpr SDL_FColor kColBtn        = rgba_f(28, 36, 52, 230);
            constexpr SDL_FColor kColBtnHover   = rgba_f(42, 54, 76, 245);
            constexpr SDL_FColor kColDanger     = rgba_f(153, 27, 27, 230);
            constexpr SDL_FColor kColText       = rgba_f(248, 250, 252, 255);
            constexpr SDL_FColor kColMuted      = rgba_f(135, 149, 170, 255);

            SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);

            if (hud_mode == HudMode::Bubble) {
                bool hi = hovered_hud_area || hud_dragging;
                draw_filled_rounded_rect(ren, hud_rect, 11.0f, kColBg);
                draw_stroked_rounded_rect(ren, hud_rect, 11.0f, hi ? 1.75f : 1.1f,
                                          hi ? kColCoralGlow : kColBorder);

                SDL_FRect icon_dst{hud_rect.x + 3.0f, hud_rect.y + 3.0f,
                                   hud_rect.w - 6.0f, hud_rect.h - 6.0f};
                if (favicon_tex) {
                    SDL_SetTextureAlphaMod(favicon_tex, hi ? 255 : 225);
                    SDL_RenderTexture(ren, favicon_tex, nullptr, &icon_dst);
                } else {
                    draw_filled_rounded_rect(ren, icon_dst, 8.0f, kColCoral);
                }

                draw_filled_circle(ren, hud_dot_pt.x, hud_dot_pt.y, 5.2f, kColBgDark);
                draw_filled_circle(ren, hud_dot_pt.x, hud_dot_pt.y, 3.6f,
                                   relative_mouse ? kColCoral : kColEmerald);

                if (hovered_hud_area && !hud_dragging && !toast_active && !relative_mouse) {
                    char tip_buf[128];
                    std::snprintf(tip_buf, sizeof(tip_buf),
                                  "%u FPS | %.1fms | Click: Menu | Drag: Move",
                                  cfps, static_cast<double>(rtt) / 1000.0);
                    float tip_w = static_cast<float>(std::strlen(tip_buf)) * 8.0f + 24.0f;
                    float tip_x = std::clamp(
                        hud_rect.x + (hud_rect.w - tip_w) * 0.5f,
                        kHudMargin, std::max(kHudMargin, cw - kHudMargin - tip_w));
                    float tip_y = (hud_rect.y + hud_rect.h + 34.0f <= ch)
                        ? (hud_rect.y + hud_rect.h + 6.0f)
                        : std::max(kHudMargin, hud_rect.y - 28.0f);
                    SDL_FRect tr{tip_x, tip_y, tip_w, 22.0f};
                    draw_filled_rounded_rect(ren, tr, 11.0f, kColBg);
                    draw_stroked_rounded_rect(ren, tr, 11.0f, 0.8f, kColBorder);
                    SDL_SetRenderDrawColorFloat(ren, kColText.r, kColText.g, kColText.b, kColText.a);
                    SDL_RenderDebugText(ren, tr.x + 12.0f, tr.y + 7.0f, tip_buf);
                }
            } else {
                draw_filled_rounded_rect(ren, hud_rect, kHudPillH * 0.5f, kColBg);
                draw_stroked_rounded_rect(ren, hud_rect, kHudPillH * 0.5f,
                                          hud_dragging ? 1.5f : 1.0f,
                                          hud_dragging ? kColCoralGlow : kColBorder);

                // 6-dot vertical drag grip
                for (int row = 0; row < 3; ++row) {
                    float gy = hud_rect.y + 13.0f + static_cast<float>(row) * 6.0f;
                    for (int col = 0; col < 2; ++col) {
                        float gx = hud_grip_x + static_cast<float>(col) * 4.5f;
                        draw_filled_circle(ren, gx, gy, 1.2f, kColMuted);
                    }
                }

                // Live status dot
                draw_filled_circle(ren, hud_dot_pt.x, hud_dot_pt.y, 3.5f,
                                   relative_mouse ? kColCoral : kColEmerald);

                if (hud_telem_rect.w >= 40.0f) {
                    uint32_t sw = tex_w;
                    uint32_t sh = tex_h;
                    char telem_buf[96];
                    if (hud_telem_rect.w >= 210.0f && sw > 0 && sh > 0) {
                        std::snprintf(telem_buf, sizeof(telem_buf),
                                      "%u FPS | %.1fms | %ux%u",
                                      cfps, static_cast<double>(rtt) / 1000.0, sw, sh);
                    } else {
                        std::snprintf(telem_buf, sizeof(telem_buf),
                                      "%u FPS | %.1fms",
                                      cfps, static_cast<double>(rtt) / 1000.0);
                    }
                    std::string tstr(telem_buf);
                    size_t max_chars = static_cast<size_t>(std::max(0.0f, hud_telem_rect.w) / 8.0f);
                    if (tstr.size() > max_chars && max_chars >= 4) {
                        tstr = tstr.substr(0, max_chars - 3) + "...";
                    } else if (tstr.size() > max_chars) {
                        tstr.resize(max_chars);
                    }
                    if (!tstr.empty()) {
                        SDL_SetRenderDrawColorFloat(ren, kColText.r, kColText.g, kColText.b, kColText.a);
                        SDL_RenderDebugText(ren, hud_telem_rect.x,
                                            hud_rect.y + (kHudPillH - 8.0f) * 0.5f, tstr.c_str());
                    }
                }

                for (const auto& b : hud_buttons) {
                    if (b.id == kHudBtnFavicon) {
                        SDL_FRect ir{b.rect.x + 1.0f, b.rect.y + 1.0f,
                                     b.rect.w - 2.0f, b.rect.h - 2.0f};
                        if (favicon_tex) {
                            SDL_SetTextureAlphaMod(favicon_tex, 255);
                            SDL_RenderTexture(ren, favicon_tex, nullptr, &ir);
                        } else {
                            draw_filled_rounded_rect(ren, ir, 7.0f, kColCoral);
                        }
                        if (hovered_hud_btn == kHudBtnFavicon) {
                            draw_stroked_rounded_rect(ren, b.rect, 8.0f, 1.4f, kColCoralGlow);
                        }
                        continue;
                    }

                    SDL_FColor fill = kColBtn;
                    if (b.active) fill = kColCoral;
                    else if (b.danger) fill = (hovered_hud_btn == b.id) ? kColCoral : kColDanger;
                    else if (hovered_hud_btn == b.id) fill = kColBtnHover;

                    draw_filled_rounded_rect(ren, b.rect, 11.0f, fill);
                    draw_stroked_rounded_rect(ren, b.rect, 11.0f, 0.75f, kColBorder);

                    if (b.id == kHudBtnMinimize) {
                        SDL_FRect dash{b.rect.x + (b.rect.w - 10.0f) * 0.5f,
                                       b.rect.y + (b.rect.h - 2.0f) * 0.5f,
                                       10.0f, 2.0f};
                        SDL_SetRenderDrawColorFloat(ren, kColText.r, kColText.g, kColText.b, kColText.a);
                        SDL_RenderFillRect(ren, &dash);
                    } else if (!b.label.empty()) {
                        float lw = static_cast<float>(b.label.size()) * 8.0f;
                        float lx = b.rect.x + (b.rect.w - lw) * 0.5f;
                        float ly = b.rect.y + (b.rect.h - 8.0f) * 0.5f;
                        SDL_SetRenderDrawColorFloat(ren, kColText.r, kColText.g, kColText.b, kColText.a);
                        SDL_RenderDebugText(ren, lx, ly, b.label.c_str());
                    }
                }
            }

            if (toast_active) {
                float tw = std::clamp(static_cast<float>(st_txt.size()) * 8.0f + 28.0f,
                                      180.0f, std::max(180.0f, cw - 2.0f * kHudMargin));
                float tx = std::clamp(
                    hud_rect.x + (hud_rect.w - tw) * 0.5f,
                    kHudMargin, std::max(kHudMargin, cw - kHudMargin - tw));
                float ty = (hud_rect.y + hud_rect.h + 34.0f <= ch)
                    ? (hud_rect.y + hud_rect.h + 6.0f)
                    : std::max(kHudMargin, hud_rect.y - 28.0f);
                SDL_FRect tr{tx, ty, tw, 22.0f};
                draw_filled_rounded_rect(ren, tr, 11.0f, kColBg);
                draw_stroked_rounded_rect(ren, tr, 11.0f, 0.8f, kColBorder);
                size_t max_chars = static_cast<size_t>(std::max(0.0f, (tw - 20.0f) / 8.0f));
                std::string shown = (st_txt.size() > max_chars && max_chars >= 4)
                    ? (st_txt.substr(0, max_chars - 3) + "...")
                    : st_txt.substr(0, std::min(st_txt.size(), max_chars));
                SDL_SetRenderDrawColorFloat(ren, kColEmerald.r, kColEmerald.g, kColEmerald.b, kColEmerald.a);
                SDL_RenderDebugText(ren, tx + (tw - static_cast<float>(shown.size()) * 8.0f) * 0.5f,
                                    ty + 7.0f, shown.c_str());
            }

            if (stats_overlay_visible) {
                uint32_t s_fps = 0, s_cap = 0, s_enc = 0, s_dec = 0, s_rtt = 0, s_jit = 0, s_loss = 0, s_abr = 0;
                uint64_t s_fec = 0;
                bool s_zc = false, s_mic = false;
                std::string s_ename, s_dname, s_rname, s_acodec, s_netpath;
                {
                    std::lock_guard<std::mutex> slk(state.stats_mu);
                    s_fps = state.client_fps;
                    s_cap = state.host_capture_us;
                    s_enc = state.host_encode_us;
                    s_dec = state.decode_us;
                    s_rtt = state.rtt_us;
                    s_jit = state.jitter_us;
                    s_loss = state.loss_permille;
                    s_abr = state.abr_target_kbps;
                    s_fec = state.fec_recovered;
                    s_zc = state.zero_copy_active;
                    s_ename = state.encoder_name;
                    s_dname = state.decoder_name;
                    s_rname = state.renderer_name;
                    s_acodec = state.audio_codec_name;
                    s_mic = state.mic_active;
                    s_netpath = net_path_label;
                }
                SDL_FRect ov{14.0f, std::max(14.0f, ch - 160.0f), 544.0f, 146.0f};
                draw_filled_rounded_rect(ren, ov, 12.0f, rgba_f(11, 14, 21, 224));
                draw_stroked_rounded_rect(ren, ov, 12.0f, 1.1f, kColCoral);

                const char* mic_tag = ptt_mode.load()
                                          ? (ptt_held.load() ? "PTT*" : "PTT")
                                          : (s_mic ? "ON" : "OFF");
                char l1[160], l2[160], l3[160], l4[160];
                std::snprintf(l1, sizeof(l1), "RAGUDESK v2.0 TELEMETRY (Ctrl+Alt+O)  %u FPS %ux%u [%s | %s]",
                              s_fps, tex_w, tex_h, opts.smooth_pacing ? "Smooth" : "MinLat", s_netpath.c_str());
                std::snprintf(l2, sizeof(l2), "Pipeline: %s -> %s -> SDL(%s)%s",
                              s_ename.c_str(), s_dname.c_str(), s_rname.c_str(),
                              s_zc ? " [DMA-BUF 0-Copy]" : "");
                std::snprintf(l3, sizeof(l3), "Lat(ms): Cap %.1f | Enc %.1f | RTT %.1f (J %.1f) | Dec %.1f | Ren %.1f",
                              s_cap / 1000.0, s_enc / 1000.0, s_rtt / 1000.0,
                              s_jit / 1000.0, s_dec / 1000.0, last_render_us / 1000.0);
                std::snprintf(l4, sizeof(l4), "Net: Loss %.1f%% | FEC %llu | ABR %.1fM | %s | MIC:%s",
                              s_loss / 10.0, static_cast<unsigned long long>(s_fec),
                              s_abr / 1000.0, s_acodec.c_str(), mic_tag);

                SDL_SetRenderDrawColorFloat(ren, kColCoralGlow.r, kColCoralGlow.g, kColCoralGlow.b, 1.0f);
                SDL_RenderDebugText(ren, ov.x + 12.0f, ov.y + 10.0f, l1);
                SDL_SetRenderDrawColorFloat(ren, kColText.r, kColText.g, kColText.b, 1.0f);
                SDL_RenderDebugText(ren, ov.x + 12.0f, ov.y + 28.0f, l2);
                SDL_RenderDebugText(ren, ov.x + 12.0f, ov.y + 46.0f, l3);
                SDL_SetRenderDrawColorFloat(ren, kColEmerald.r, kColEmerald.g, kColEmerald.b, 1.0f);
                SDL_RenderDebugText(ren, ov.x + 12.0f, ov.y + 64.0f, l4);

                SDL_FRect sp{ov.x + 12.0f, ov.y + 84.0f, ov.w - 24.0f, 50.0f};
                draw_filled_rounded_rect(ren, sp, 7.0f, rgba_f(17, 23, 34, 210));
                draw_stroked_rounded_rect(ren, sp, 7.0f, 0.8f, rgba_f(255, 255, 255, 28));

                float max_ms = 20.0f;
                float cur_ms = lat_hist_ms.empty() ? 0.0f : lat_hist_ms.back();
                for (float v : lat_hist_ms) {
                    if (v > max_ms) max_ms = v;
                }
                max_ms = std::min(120.0f, max_ms * 1.15f);

                // 16.6ms (60 FPS budget) baseline guide inside sparkline
                float y60 = sp.y + sp.h - 4.0f - (16.6f / max_ms) * (sp.h - 8.0f);
                if (y60 > sp.y + 3.0f && y60 < sp.y + sp.h - 3.0f) {
                    SDL_SetRenderDrawColorFloat(ren, kColEmerald.r, kColEmerald.g, kColEmerald.b, 0.28f);
                    SDL_RenderLine(ren, sp.x + 4.0f, y60, sp.x + sp.w - 4.0f, y60);
                }

                if (lat_hist_ms.size() >= 2) {
                    const size_t npts = lat_hist_ms.size();
                    const float inner_w = sp.w - 8.0f;
                    const float inner_h = sp.h - 8.0f;
                    for (size_t i = 1; i < npts; ++i) {
                        float x0 = sp.x + 4.0f + (static_cast<float>(i - 1) / 95.0f) * inner_w;
                        float x1 = sp.x + 4.0f + (static_cast<float>(i) / 95.0f) * inner_w;
                        float v0 = std::clamp(lat_hist_ms[i - 1], 0.0f, max_ms);
                        float v1 = std::clamp(lat_hist_ms[i], 0.0f, max_ms);
                        float y0 = sp.y + sp.h - 4.0f - (v0 / max_ms) * inner_h;
                        float y1 = sp.y + sp.h - 4.0f - (v1 / max_ms) * inner_h;
                        bool healthy = (v1 <= 16.6f);
                        SDL_SetRenderDrawColorFloat(ren,
                                                    healthy ? kColEmerald.r : kColCoralGlow.r,
                                                    healthy ? kColEmerald.g : kColCoralGlow.g,
                                                    healthy ? kColEmerald.b : kColCoralGlow.b,
                                                    0.95f);
                        SDL_RenderLine(ren, x0, y0, x1, y1);
                    }
                }
                char sp_lbl[64];
                std::snprintf(sp_lbl, sizeof(sp_lbl), "Tot %.1fms  Max %.1fms", cur_ms, max_ms / 1.15f);
                SDL_SetRenderDrawColorFloat(ren, kColMuted.r, kColMuted.g, kColMuted.b, 0.9f);
                SDL_RenderDebugText(ren, sp.x + sp.w - static_cast<float>(std::strlen(sp_lbl)) * 8.0f - 8.0f,
                                    sp.y + 6.0f, sp_lbl);
            }

            SDL_SetRenderScale(ren, 1.0f, 1.0f);
        }

        SDL_RenderPresent(ren);
        if (got_frame) {
            uint32_t ren_sample = static_cast<uint32_t>(steady_now_us() - frame_render_t0);
            last_render_us = (last_render_us == 0) ? ren_sample : ((last_render_us * 3u + ren_sample) / 4u);
            uint32_t h_cap = 0, h_enc = 0, h_rtt = 0, h_dec = 0;
            {
                std::lock_guard<std::mutex> slk(state.stats_mu);
                h_cap = state.host_capture_us;
                h_enc = state.host_encode_us;
                h_rtt = state.rtt_us;
                h_dec = state.decode_us;
            }
            float tot_ms = (h_cap + h_enc + h_rtt + h_dec + last_render_us) / 1000.0f;
            lat_hist_ms.push_back(tot_ms);
            if (lat_hist_ms.size() > 96) lat_hist_ms.pop_front();
        }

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
    mic_thread.join();
    if (audio_ok) audio_out.close();

    if (yuv444_sws) sws_freeContext(yuv444_sws);
    if (p010_sws) sws_freeContext(p010_sws);
    if (cur_pointer) SDL_DestroyCursor(cur_pointer);
    if (cur_move) SDL_DestroyCursor(cur_move);
    if (cur_default) SDL_DestroyCursor(cur_default);
    if (active_cursor) SDL_DestroyCursor(active_cursor);
    if (favicon_tex) SDL_DestroyTexture(favicon_tex);
    if (tex) SDL_DestroyTexture(tex);
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    SDL_Quit();
    return 0;
}

} // namespace novadesk
