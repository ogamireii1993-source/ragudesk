#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "win_d3d11_client.hpp"

#include "../../core/audio_codec.hpp"
#include "../../core/gamepad_protocol.hpp"
#include "../../core/keycodes.hpp"
#include "../../core/net_socket.hpp"
#include "../../core/relay.hpp"
#include "../../core/session.hpp"
#include "../../core/trust_store.hpp"
#include "../../core/video_transport.hpp"
#include "../common/opus_codec.hpp"
#include "resource.h"
#include "win_clipboard.hpp"
#include "win_gamepad_client.hpp"
#include "win_mf_decoder.hpp"
#include "win_wasapi_audio.hpp"

#include <windows.h>
#include <windowsx.h>
#include <commdlg.h>
#include <d2d1_1.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dwmapi.h>
#include <dwrite.h>
#include <dxgi1_5.h>
#include <objbase.h>
#include <shellapi.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace novadesk {

namespace {

using Microsoft::WRL::ComPtr;

constexpr DWORD kDwmUseImmersiveDarkMode = 20;

struct OutTcpMsg {
    TcpMsgType type{};
    std::vector<uint8_t> payload;
};

std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) return {};
    int needed = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), needed);
    return out;
}

std::string wide_to_utf8(const std::wstring& w) {
    if (w.empty()) return {};
    int needed = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

std::wstring resolve_client_asset_path(const std::wstring& rel) {
    wchar_t exe_path[MAX_PATH * 2]{};
    DWORD len = GetModuleFileNameW(nullptr, exe_path, static_cast<DWORD>(std::size(exe_path)));
    std::filesystem::path base = (len > 0) ? std::filesystem::path(std::wstring(exe_path, len)).parent_path()
                                           : std::filesystem::path(L".");
    const std::filesystem::path candidates[] = {
        base / L"assets" / rel,
        base.parent_path() / L"assets" / rel,
        base.parent_path().parent_path() / L"assets" / rel,
    };
    for (const auto& c : candidates) {
        DWORD attr = GetFileAttributesW(c.c_str());
        if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            return c.wstring();
        }
    }
    return {};
}

static const char* kVideoVsHlsl = R"HLSL(
struct VSOut {
    float4 pos : SV_POSITION;
    float2 uv  : TEXCOORD0;
};

VSOut main(uint vid : SV_VertexID) {
    VSOut o;
    float2 p = float2((vid == 1 || vid == 3) ? 1.0 : -1.0,
                      (vid == 0 || vid == 1) ? 1.0 : -1.0);
    float2 t = float2((vid == 1 || vid == 3) ? 1.0 : 0.0,
                      (vid == 0 || vid == 1) ? 0.0 : 1.0);
    o.pos = float4(p, 0.0, 1.0);
    o.uv  = t;
    return o;
}
)HLSL";

static const char* kVideoPsHlsl = R"HLSL(
Texture2D texY  : register(t0);
Texture2D texUV : register(t1);
Texture2D texU  : register(t2);
Texture2D texV  : register(t3);
SamplerState sampLinear : register(s0);

cbuffer ModeCB : register(b0) {
    uint is_nv12;
    float3 pad;
};

struct PSIn {
    float4 pos : SV_POSITION;
    float2 uv  : TEXCOORD0;
};

float4 main(PSIn input) : SV_TARGET {
    float y = texY.Sample(sampLinear, input.uv).r;
    float2 uv;
    if (is_nv12 != 0) {
        uv = texUV.Sample(sampLinear, input.uv).rg;
    } else {
        uv = float2(texU.Sample(sampLinear, input.uv).r,
                    texV.Sample(sampLinear, input.uv).r);
    }
    float c = (y - (16.0 / 255.0)) * 1.16438356;
    float u = uv.x - 0.5;
    float v = uv.y - 0.5;
    float r = saturate(c + 1.59602678 * v);
    float g = saturate(c - 0.39176229 * u - 0.81296765 * v);
    float b = saturate(c + 2.01723214 * u);
    return float4(r, g, b, 1.0);
}
)HLSL";

struct ModeCBData {
    uint32_t is_nv12 = 1;
    float pad[3]{};
};

enum class HudMode {
    Expanded = 0,
    Bubble = 1,
};

enum HudBtnId : int {
    kHudBtnNone = 0,
    kHudBtnFavicon = 1,    // Favicon inside expanded pill (click: collapse to bubble; drag >5px: move pill)
    kHudBtnFullscreen = 2, // Toggle Fullscreen [F11]
    kHudBtnGameMode = 3,   // Toggle Game Mode [Ctrl+Alt+G]
    kHudBtnImmersive = 8,  // Toggle Immersive Mode [Ctrl+Alt+I]
    kHudBtnAudio = 4,      // Mute / Unmute Audio
    kHudBtnSendFile = 5,   // Send File dialog
    kHudBtnDisconnect = 6, // Close session
    kHudBtnMinimize = 7,   // Dedicated "—" minimize button -> collapse to bubble
    kHudBtnBubble = 100,   // Collapsed floating favicon bubble
};

struct HudButton {
    D2D1_RECT_F rect{};
    std::wstring label;
    int id = kHudBtnNone;
    bool active = false;
    bool danger = false;
};

void save_thumbnail_from_frame(const DecodedFrame& df, const std::string& host_id, const std::string& host_ip) {
    if (df.y.empty() || df.u.empty() || df.width == 0 || df.height == 0 || df.y_stride < df.width) {
        return;
    }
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
    if (!host_id.empty()) {
        save_device_thumbnail_bmp(host_id, bgra.data(), kTW, kTH, kTW * 4u);
    }
    if (!host_ip.empty() && host_ip != host_id) {
        save_device_thumbnail_bmp(host_ip, bgra.data(), kTW, kTH, kTW * 4u);
    }
}

uint16_t query_win_key_modifiers(bool async_state = false,
                                 bool ll_lwin = false,
                                 bool ll_rwin = false) {
    auto key_down = [async_state](int vk) -> bool {
        SHORT s = async_state ? GetAsyncKeyState(vk) : GetKeyState(vk);
        return (s & 0x8000) != 0;
    };
    uint16_t mods = MOD_NONE;
    if (key_down(VK_LSHIFT)) mods |= MOD_LSHIFT;
    if (key_down(VK_RSHIFT)) mods |= MOD_RSHIFT;
    if (key_down(VK_LCONTROL)) mods |= MOD_LCTRL;
    if (key_down(VK_RCONTROL)) mods |= MOD_RCTRL;
    if (key_down(VK_LMENU)) mods |= MOD_LALT;
    if (key_down(VK_RMENU)) mods |= MOD_RALT;
    if (ll_lwin || key_down(VK_LWIN)) mods |= MOD_LGUI;
    if (ll_rwin || key_down(VK_RWIN)) mods |= MOD_RGUI;
    if ((GetKeyState(VK_CAPITAL) & 0x0001) != 0) mods |= MOD_CAPS;
    return mods;
}

uint16_t hid_from_vk_and_scan(DWORD vk, uint16_t scan, bool extended) {
    switch (vk) {
        case VK_LWIN: return ND_KEY_LGUI;
        case VK_RWIN: return ND_KEY_RGUI;
        case VK_TAB: return ND_KEY_TAB;
        case VK_ESCAPE: return ND_KEY_ESCAPE;
        case VK_F4: return ND_KEY_F4;
        case VK_SPACE: return ND_KEY_SPACE;
        case VK_SNAPSHOT: return ND_KEY_PRINTSCREEN;
        case VK_PAUSE: return ND_KEY_PAUSE;
        default: break;
    }
    if (scan == 0) {
        UINT mapped = MapVirtualKeyW(static_cast<UINT>(vk), MAPVK_VK_TO_VSC_EX);
        scan = static_cast<uint16_t>(mapped & 0xFFu);
        extended = ((mapped >> 8) & 0xFFu) == 0xE0u;
    }
    return windows_scancode_to_hid(scan, extended);
}

uint16_t hid_from_win_key(WPARAM wParam, LPARAM lParam) {
    uint16_t scan = static_cast<uint16_t>((lParam >> 16) & 0xFF);
    bool extended = (lParam & (1LL << 24)) != 0;
    return hid_from_vk_and_scan(static_cast<DWORD>(wParam), scan, extended);
}

} // namespace

struct WinD3D11ClientSession::Impl {
    explicit Impl(WinClientConnectOptions o) : opts(std::move(o)) {}

    WinClientConnectOptions opts;
    std::atomic<bool> running{false};
    std::atomic<bool> stop_requested{false};
    std::atomic<bool> cancel_transfers{false};
    std::atomic<bool> audio_muted{false};

    mutable std::mutex id_mu;
    std::string peer_host_id;
    std::string peer_host_name;

    // Network & protocol state
    SecureTcpChannel tcp_ch;
    UdpSocket udp_sock;
    Endpoint host_udp_ep{};
    uint64_t relay_bridge_token = 0;
    bool udp_is_relayed = false;
    SessionCipher udp_tx_cipher;
    SessionCipher udp_rx_cipher;
    std::mutex udp_tx_mu;
    uint64_t udp_tx_seq = 1;
    uint32_t session_id = 0;
    std::vector<RemoteDisplayInfo> displays;
    uint16_t current_display = 0;
    StreamConfig live_cfg{};
    std::atomic<uint32_t> file_tid{100};
    uint32_t mouse_seq = 1;

    std::mutex upload_mu;
    std::vector<std::thread> upload_threads;

    // Decoded video frame handoff (buffer-swapped for zero per-frame alloc)
    std::mutex frame_mu;
    DecodedFrame latest_frame;
    DecodedFrame upload_frame;
    bool has_new_frame = false;
    uint64_t decoded_frames = 0;

    // 2-slot Video Decode Queue (separates UDP rx from WinMfDecoder decode)
    std::mutex dec_mu;
    std::condition_variable dec_cv;
    std::deque<ReassembledFrame> dec_queue;

    // Non-blocking outbound TCP priority queue
    std::mutex tx_mu;
    std::condition_variable tx_cv;
    std::deque<OutTcpMsg> high_tx_q;
    std::deque<OutTcpMsg> low_tx_q;

    // Cursor handoff
    std::mutex cursor_mu;
    CursorImage pending_cursor;
    bool has_new_cursor = false;

    // Telemetry
    std::mutex stats_mu;
    uint32_t rtt_us = 0;
    uint32_t host_fps = 0;
    uint32_t host_encode_us = 0;
    uint32_t host_bitrate_kbps = 0;
    uint32_t client_fps = 0;
    uint16_t stream_w = 0;
    uint16_t stream_h = 0;
    std::string last_status;
    std::chrono::steady_clock::time_point last_status_ts{};

    // Win32 window & DirectX state (owned by GUI thread)
    HWND hwnd = nullptr;
    std::atomic<HWND> atomic_hwnd{nullptr};
    HANDLE frame_event = nullptr;
    std::atomic<bool> needs_render{false};
    bool allow_tearing = false;
    bool raw_input_registered = false;
    bool relative_mouse = false;
    std::atomic<bool> immersive_mode{false};
    HHOOK kbd_hook = nullptr;
    std::array<bool, 256> ll_swallowed_vk{};
    std::atomic<bool> ll_lwin_down{false};
    std::atomic<bool> ll_rwin_down{false};
    inline static std::atomic<Impl*> s_immersive_impl{nullptr};
    HudMode hud_mode = HudMode::Expanded;
    bool is_fullscreen = false;
    bool os_cursor_hidden = false;
    uint8_t held_buttons_mask = 0;
    std::chrono::steady_clock::time_point last_abs_move_ts{};
    WINDOWPLACEMENT saved_placement{sizeof(WINDOWPLACEMENT)};
    DWORD saved_style = 0;
    DWORD saved_exstyle = 0;

    static constexpr float kHudMargin = 10.0f;
    static constexpr float kHudBubbleSize = 42.0f;
    static constexpr float kHudPillH = 38.0f;

    float hud_anchor_nx = 0.5f;
    float hud_anchor_ny = 0.0f;
    bool hud_pointer_down = false;
    bool hud_dragging = false;
    int hud_down_btn = kHudBtnNone;
    float hud_drag_start_x = 0.0f;
    float hud_drag_start_y = 0.0f;
    float hud_drag_orig_left = 0.0f;
    float hud_drag_orig_top = 0.0f;
    bool hovered_hud_area = false;
    bool hud_favicon_on_right = false;

    float mouse_client_x = 0.0f;
    float mouse_client_y = 0.0f;
    bool mouse_in_client = false;
    int hovered_hud_btn = kHudBtnNone;
    D2D1_RECT_F hud_rect{};
    D2D1_RECT_F hud_favicon_rect{};
    D2D1_RECT_F hud_telem_rect{};
    float hud_grip_x = 0.0f;
    D2D1_POINT_2F hud_dot_pt{};
    std::vector<HudButton> hud_buttons;
    std::array<bool, 256> swallowed_hids{};
    D2D1_RECT_F video_dst_rect{0.0f, 0.0f, 1280.0f, 720.0f};

    // D3D11 + D2D1
    ComPtr<ID3D11Device> d3d_dev;
    ComPtr<ID3D11DeviceContext> d3d_ctx;
    ComPtr<IDXGISwapChain1> swap_chain;
    ComPtr<ID3D11RenderTargetView> rtv;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    ComPtr<ID3D11Buffer> mode_cb;
    ComPtr<ID3D11SamplerState> sampler;
    ComPtr<ID3D11RasterizerState> rast_state;

    ComPtr<ID3D11Texture2D> tex_y;
    ComPtr<ID3D11ShaderResourceView> srv_y;
    ComPtr<ID3D11Texture2D> tex_uv;
    ComPtr<ID3D11ShaderResourceView> srv_uv;
    ComPtr<ID3D11Texture2D> tex_u;
    ComPtr<ID3D11ShaderResourceView> srv_u;
    ComPtr<ID3D11Texture2D> tex_v;
    ComPtr<ID3D11ShaderResourceView> srv_v;
    uint32_t video_tex_w = 0;
    uint32_t video_tex_h = 0;
    bool video_tex_nv12 = true;

    ComPtr<ID2D1Factory1> d2d_factory;
    ComPtr<ID2D1Device> d2d_device;
    ComPtr<ID2D1DeviceContext> d2d_ctx;
    ComPtr<ID2D1Bitmap1> d2d_target_bitmap;
    ComPtr<IDWriteFactory> dwrite_factory;
    ComPtr<IDWriteTextFormat> hud_font;
    ComPtr<IDWriteTextFormat> hud_btn_font;
    ComPtr<IDWriteTextFormat> toast_font;

    // Pre-allocated HUD brushes & favicon (zero per-frame COM creation)
    ComPtr<ID2D1Bitmap> app_icon_bitmap;
    bool app_icon_tried = false;
    ComPtr<ID2D1SolidColorBrush> br_bg;
    ComPtr<ID2D1SolidColorBrush> br_bg_dark;
    ComPtr<ID2D1SolidColorBrush> br_border;
    ComPtr<ID2D1SolidColorBrush> br_emerald;
    ComPtr<ID2D1SolidColorBrush> br_coral;
    ComPtr<ID2D1SolidColorBrush> br_coral_glow;
    ComPtr<ID2D1SolidColorBrush> br_btn;
    ComPtr<ID2D1SolidColorBrush> br_btn_hover;
    ComPtr<ID2D1SolidColorBrush> br_danger;
    ComPtr<ID2D1SolidColorBrush> br_txt;
    ComPtr<ID2D1SolidColorBrush> br_muted;

    ComPtr<ID2D1Bitmap> cursor_bitmap;
    CursorImage active_cursor;

    uint32_t client_w = 1280;
    uint32_t client_h = 720;

    void request_render() {
        needs_render.store(true, std::memory_order_release);
        if (frame_event) {
            SetEvent(frame_event);
        }
    }

    void enqueue_tcp_high(TcpMsgType type, std::vector<uint8_t> payload) {
        if (!running.load()) return;
        {
            std::lock_guard<std::mutex> lk(tx_mu);
            high_tx_q.push_back(OutTcpMsg{type, std::move(payload)});
        }
        tx_cv.notify_one();
    }

    void enqueue_tcp_low(TcpMsgType type, std::vector<uint8_t> payload) {
        if (!running.load()) return;
        {
            std::lock_guard<std::mutex> lk(tx_mu);
            low_tx_q.push_back(OutTcpMsg{type, std::move(payload)});
        }
        tx_cv.notify_one();
    }

    void send_udp(const std::vector<uint8_t>& payload) {
        std::lock_guard<std::mutex> lk(udp_tx_mu);
        auto pkt = build_udp_packet(session_id, udp_tx_seq++, udp_tx_cipher, opts.encrypt,
                                    payload.data(), payload.size());
        if (udp_is_relayed && relay_bridge_token != 0) {
            pkt = pack_relay_udp(relay_bridge_token, pkt.data(), pkt.size());
        }
        udp_sock.send_to(pkt.data(), pkt.size(), host_udp_ep);
    }

    void set_status(const std::string& msg) {
        {
            std::lock_guard<std::mutex> lk(stats_mu);
            last_status = msg;
            last_status_ts = std::chrono::steady_clock::now();
        }
        if (opts.on_status) {
            opts.on_status(msg);
        }
    }

    void queue_send_file(const std::string& path) {
        if (path.empty() || !running.load() || !tcp_ch.valid()) return;
        uint32_t tid = file_tid.fetch_add(1, std::memory_order_relaxed);
        std::lock_guard<std::mutex> lk(upload_mu);
        upload_threads.emplace_back([this, tid, path]() {
            std::string fname = std::filesystem::path(path).filename().string();
            uint64_t total_sz = 0;
            {
                std::error_code ec;
                auto sz = std::filesystem::file_size(path, ec);
                if (!ec) total_sz = static_cast<uint64_t>(sz);
            }
            if (opts.on_file_transfer) {
                FileTransferEvent ev{};
                ev.transfer_id = tid;
                ev.filename = fname;
                ev.full_path = path;
                ev.incoming = false;
                ev.total_bytes = total_sz;
                opts.on_file_transfer(ev);
            }
            bool ok = send_file_over_channel(
                tcp_ch, tid, path, "",
                [this, fname, path](uint32_t id, uint64_t done, uint64_t total) {
                    if (opts.on_file_transfer) {
                        FileTransferEvent ev{};
                        ev.transfer_id = id;
                        ev.filename = fname;
                        ev.full_path = path;
                        ev.incoming = false;
                        ev.bytes_done = done;
                        ev.total_bytes = total;
                        opts.on_file_transfer(ev);
                    }
                },
                &cancel_transfers);
            if (opts.on_file_transfer) {
                FileTransferEvent ev{};
                ev.transfer_id = tid;
                ev.filename = fname;
                ev.full_path = path;
                ev.incoming = false;
                ev.bytes_done = ok ? total_sz : 0;
                ev.total_bytes = total_sz;
                ev.completed = ok;
                ev.failed = !ok;
                opts.on_file_transfer(ev);
            }
            set_status(ok ? ("Sent: " + fname) : ("Failed to send: " + fname));
        });
    }

    void join_uploads() {
        cancel_transfers = true;
        std::vector<std::thread> to_join;
        {
            std::lock_guard<std::mutex> lk(upload_mu);
            to_join.swap(upload_threads);
        }
        for (auto& t : to_join) {
            if (t.joinable()) t.join();
        }
    }

    void set_os_cursor_hidden(bool hide) {
        if (hide && !os_cursor_hidden) {
            while (ShowCursor(FALSE) >= 0) {}
            os_cursor_hidden = true;
        } else if (!hide && os_cursor_hidden) {
            while (ShowCursor(TRUE) < 0) {}
            os_cursor_hidden = false;
        }
    }

    void register_raw_mouse(bool enable) {
        if (enable) {
            if (raw_input_registered || !hwnd) return;
            RAWINPUTDEVICE rid{};
            rid.usUsagePage = 0x01;
            rid.usUsage = 0x02;
            rid.dwFlags = 0; // Foreground-only (no RIDEV_INPUTSINK background flood)
            rid.hwndTarget = hwnd;
            raw_input_registered = (RegisterRawInputDevices(&rid, 1, sizeof(rid)) != FALSE);
        } else {
            if (!raw_input_registered) return;
            RAWINPUTDEVICE rid{};
            rid.usUsagePage = 0x01;
            rid.usUsage = 0x02;
            rid.dwFlags = RIDEV_REMOVE;
            rid.hwndTarget = nullptr;
            RegisterRawInputDevices(&rid, 1, sizeof(rid));
            raw_input_registered = false;
        }
    }

    void set_relative_mouse(bool enable, bool announce = true) {
        relative_mouse = enable;
        register_raw_mouse(enable);
        if (enable && hwnd && GetForegroundWindow() == hwnd) {
            RECT rc{};
            GetClientRect(hwnd, &rc);
            POINT tl{rc.left, rc.top};
            POINT br{rc.right, rc.bottom};
            ClientToScreen(hwnd, &tl);
            ClientToScreen(hwnd, &br);
            RECT clip{tl.x, tl.y, br.x, br.y};
            ClipCursor(&clip);
            set_os_cursor_hidden(true);
            if (announce) {
                set_status("Game Mode ON (Ctrl+Alt+G to release)");
            }
        } else {
            ClipCursor(nullptr);
            set_os_cursor_hidden(false);
            if (!enable && announce) {
                set_status("Game Mode OFF");
            }
        }
    }

    void toggle_fullscreen() {
        if (!hwnd) return;
        if (!is_fullscreen) {
            saved_style = static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_STYLE));
            saved_exstyle = static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_EXSTYLE));
            saved_placement.length = sizeof(WINDOWPLACEMENT);
            GetWindowPlacement(hwnd, &saved_placement);
            MONITORINFO mi{sizeof(MONITORINFO)};
            if (GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi)) {
                DWORD fs_style = (saved_style & ~(WS_OVERLAPPEDWINDOW | WS_MAXIMIZE | WS_MINIMIZE)) | WS_POPUP;
                DWORD fs_exstyle = saved_exstyle & ~(WS_EX_DLGMODALFRAME | WS_EX_WINDOWEDGE | WS_EX_CLIENTEDGE | WS_EX_STATICEDGE);
                SetWindowLongPtrW(hwnd, GWL_STYLE, static_cast<LONG_PTR>(fs_style));
                SetWindowLongPtrW(hwnd, GWL_EXSTYLE, static_cast<LONG_PTR>(fs_exstyle));
                SetWindowPos(hwnd, HWND_TOP,
                             mi.rcMonitor.left, mi.rcMonitor.top,
                             mi.rcMonitor.right - mi.rcMonitor.left,
                             mi.rcMonitor.bottom - mi.rcMonitor.top,
                             SWP_NOOWNERZORDER | SWP_FRAMECHANGED | SWP_SHOWWINDOW);
                is_fullscreen = true;
                set_status("Fullscreen ON (F11 / Ctrl+Alt+F)");
            }
        } else {
            SetWindowLongPtrW(hwnd, GWL_STYLE, static_cast<LONG_PTR>(saved_style));
            SetWindowLongPtrW(hwnd, GWL_EXSTYLE, static_cast<LONG_PTR>(saved_exstyle));
            SetWindowPlacement(hwnd, &saved_placement);
            SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED | SWP_SHOWWINDOW);
            is_fullscreen = false;
            set_status("Fullscreen OFF");
        }
        if (relative_mouse) {
            set_relative_mouse(true, false);
        }
        request_render();
    }

    uint16_t current_key_modifiers(bool async_state = false) const {
        return query_win_key_modifiers(
            async_state,
            ll_lwin_down.load(std::memory_order_relaxed),
            ll_rwin_down.load(std::memory_order_relaxed));
    }

    void send_remote_key(uint16_t hid, bool down, uint16_t mods) {
        if (hid == ND_KEY_UNKNOWN || !running.load(std::memory_order_acquire)) return;
        ByteWriter kw;
        kw.write_u16(hid);
        kw.write_u8(down ? 1 : 0);
        kw.write_u16(mods);
        enqueue_tcp_high(TcpMsgType::INPUT_KEY, std::move(kw.data()));
    }

    void release_swallowed_ll_keys() {
        for (size_t vk = 0; vk < ll_swallowed_vk.size(); ++vk) {
            if (!ll_swallowed_vk[vk]) continue;
            ll_swallowed_vk[vk] = false;
            if (vk == VK_LWIN) ll_lwin_down.store(false, std::memory_order_relaxed);
            if (vk == VK_RWIN) ll_rwin_down.store(false, std::memory_order_relaxed);
            uint16_t hid = hid_from_vk_and_scan(static_cast<DWORD>(vk), 0, false);
            send_remote_key(hid, false, current_key_modifiers(true));
        }
        if (ll_lwin_down.exchange(false, std::memory_order_relaxed)) {
            send_remote_key(ND_KEY_LGUI, false, current_key_modifiers(true));
        }
        if (ll_rwin_down.exchange(false, std::memory_order_relaxed)) {
            send_remote_key(ND_KEY_RGUI, false, current_key_modifiers(true));
        }
    }

    static LRESULT CALLBACK ll_keyboard_proc(int nCode, WPARAM wp, LPARAM lp) {
        if (nCode != HC_ACTION || !lp) {
            return CallNextHookEx(nullptr, nCode, wp, lp);
        }

        Impl* self = s_immersive_impl.load(std::memory_order_acquire);
        if (!self || !self->running.load(std::memory_order_acquire) ||
            !self->immersive_mode.load(std::memory_order_acquire)) {
            return CallNextHookEx(nullptr, nCode, wp, lp);
        }

        HWND w = self->atomic_hwnd.load(std::memory_order_acquire);
        if (!w || GetForegroundWindow() != w) {
            return CallNextHookEx(nullptr, nCode, wp, lp);
        }

        const auto* kb = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lp);
        if ((kb->flags & LLKHF_INJECTED) != 0) {
            return CallNextHookEx(nullptr, nCode, wp, lp);
        }

        const bool down = (wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN);
        const bool up = (wp == WM_KEYUP || wp == WM_SYSKEYUP);
        const DWORD vk = kb->vkCode;

        const bool lalt = (GetAsyncKeyState(VK_LMENU) & 0x8000) != 0;
        const bool ralt = (GetAsyncKeyState(VK_RMENU) & 0x8000) != 0;
        const bool alt_down = lalt || ralt || ((kb->flags & LLKHF_ALTDOWN) != 0);
        const bool ctrl_down = ((GetAsyncKeyState(VK_LCONTROL) & 0x8000) != 0) ||
                               ((GetAsyncKeyState(VK_RCONTROL) & 0x8000) != 0);
        const bool shift_down = ((GetAsyncKeyState(VK_LSHIFT) & 0x8000) != 0) ||
                                ((GetAsyncKeyState(VK_RSHIFT) & 0x8000) != 0);
        const bool ctrl_lalt = ctrl_down && lalt;

        if (up && vk < self->ll_swallowed_vk.size() && self->ll_swallowed_vk[vk]) {
            self->ll_swallowed_vk[vk] = false;
            if (vk == VK_LWIN) self->ll_lwin_down.store(false, std::memory_order_relaxed);
            if (vk == VK_RWIN) self->ll_rwin_down.store(false, std::memory_order_relaxed);
            uint16_t hid = hid_from_vk_and_scan(
                vk, static_cast<uint16_t>(kb->scanCode & 0xFFu), (kb->flags & LLKHF_EXTENDED) != 0);
            self->send_remote_key(hid, false, self->current_key_modifiers(true));
            return 1;
        }

        if (down) {
            const bool is_ragu_escape =
                (vk == VK_F11) ||
                (ctrl_lalt && (vk == 'I' || vk == 'F' || vk == VK_RETURN ||
                               vk == 'G' || vk == 'H' || vk == 'M' ||
                               vk == 'D' || vk == 'Q'));
            if (is_ragu_escape) {
                return CallNextHookEx(nullptr, nCode, wp, lp);
            }

            const bool should_swallow =
                (vk == VK_LWIN || vk == VK_RWIN) ||
                (vk == VK_TAB && alt_down) ||
                (vk == VK_ESCAPE && (alt_down || (ctrl_down && !shift_down))) ||
                (vk == VK_F4 && alt_down && !ctrl_down) ||
                (vk == VK_SPACE && alt_down && !ctrl_down) ||
                (vk == VK_SNAPSHOT);

            if (should_swallow) {
                if (vk < self->ll_swallowed_vk.size()) {
                    self->ll_swallowed_vk[vk] = true;
                }
                if (vk == VK_LWIN) self->ll_lwin_down.store(true, std::memory_order_relaxed);
                if (vk == VK_RWIN) self->ll_rwin_down.store(true, std::memory_order_relaxed);
                uint16_t hid = hid_from_vk_and_scan(
                    vk, static_cast<uint16_t>(kb->scanCode & 0xFFu), (kb->flags & LLKHF_EXTENDED) != 0);
                self->send_remote_key(hid, true, self->current_key_modifiers(true));
                return 1;
            }
        }

        return CallNextHookEx(nullptr, nCode, wp, lp);
    }

    void set_immersive_mode(bool enable, bool announce = true) {
        if (enable) {
            s_immersive_impl.store(this, std::memory_order_release);
            if (!kbd_hook) {
                kbd_hook = SetWindowsHookExW(
                    WH_KEYBOARD_LL, Impl::ll_keyboard_proc, GetModuleHandleW(nullptr), 0);
            }
            if (kbd_hook) {
                immersive_mode.store(true, std::memory_order_release);
                if (announce) {
                    set_status("Immersive Mode ON (Alt+Tab & Win -> Remote | Ctrl+Alt+I)");
                }
            } else {
                immersive_mode.store(false, std::memory_order_release);
                Impl* expected = this;
                s_immersive_impl.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel);
                if (announce) {
                    set_status("Immersive Mode unavailable");
                }
            }
        } else {
            bool was = immersive_mode.exchange(false, std::memory_order_acq_rel);
            release_swallowed_ll_keys();
            if (kbd_hook) {
                UnhookWindowsHookEx(kbd_hook);
                kbd_hook = nullptr;
            }
            Impl* expected = this;
            s_immersive_impl.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel);
            if (was && announce) {
                set_status("Immersive Mode OFF");
            }
        }
    }

    void open_send_file_dialog() {
        if (!hwnd) return;
        bool was_rel = relative_mouse;
        if (was_rel) set_relative_mouse(false);
        bool was_imm = immersive_mode.load(std::memory_order_acquire);
        if (was_imm) set_immersive_mode(false, false);

        wchar_t file_buf[4096]{};
        OPENFILENAMEW ofn{};
        ofn.lStructSize = sizeof(ofn);
        ofn.hwndOwner = hwnd;
        ofn.lpstrFilter = L"All Files\0*.*\0";
        ofn.lpstrFile = file_buf;
        ofn.nMaxFile = static_cast<DWORD>(std::size(file_buf));
        ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
        ofn.lpstrTitle = L"Send File to Remote Host";
        if (GetOpenFileNameW(&ofn)) {
            queue_send_file(wide_to_utf8(file_buf));
        }

        if (was_imm && running.load(std::memory_order_acquire)) {
            set_immersive_mode(true, false);
        }
    }

    bool init_d3d_and_d2d(HWND w) {
        RECT rc{};
        GetClientRect(w, &rc);
        client_w = std::max<uint32_t>(1, static_cast<uint32_t>(rc.right - rc.left));
        client_h = std::max<uint32_t>(1, static_cast<uint32_t>(rc.bottom - rc.top));

        UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
        D3D_FEATURE_LEVEL levels[] = {
            D3D_FEATURE_LEVEL_11_1,
            D3D_FEATURE_LEVEL_11_0,
            D3D_FEATURE_LEVEL_10_1,
            D3D_FEATURE_LEVEL_10_0,
        };
        D3D_FEATURE_LEVEL chosen{};
        HRESULT hr = D3D11CreateDevice(
            nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
            levels, static_cast<UINT>(std::size(levels)), D3D11_SDK_VERSION,
            &d3d_dev, &chosen, &d3d_ctx);
        if (FAILED(hr)) {
            hr = D3D11CreateDevice(
                nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags,
                levels, static_cast<UINT>(std::size(levels)), D3D11_SDK_VERSION,
                &d3d_dev, &chosen, &d3d_ctx);
            if (FAILED(hr)) return false;
        }

        ComPtr<IDXGIDevice> dxgi_dev;
        if (FAILED(d3d_dev.As(&dxgi_dev))) return false;
        ComPtr<IDXGIAdapter> dxgi_adapter;
        if (FAILED(dxgi_dev->GetAdapter(&dxgi_adapter))) return false;
        ComPtr<IDXGIFactory2> dxgi_factory;
        if (FAILED(dxgi_adapter->GetParent(IID_PPV_ARGS(&dxgi_factory)))) return false;

        allow_tearing = false;
        ComPtr<IDXGIFactory5> dxgi_factory5;
        if (SUCCEEDED(dxgi_factory.As(&dxgi_factory5)) && dxgi_factory5) {
            BOOL tearing_ok = FALSE;
            if (SUCCEEDED(dxgi_factory5->CheckFeatureSupport(
                    DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing_ok, sizeof(tearing_ok))) &&
                tearing_ok) {
                allow_tearing = true;
            }
        }

        DXGI_SWAP_CHAIN_DESC1 scd{};
        scd.Width = client_w;
        scd.Height = client_h;
        scd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        scd.SampleDesc.Count = 1;
        scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        scd.BufferCount = 3;
        scd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        scd.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
        scd.Flags = allow_tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0u;

        hr = dxgi_factory->CreateSwapChainForHwnd(d3d_dev.Get(), w, &scd, nullptr, nullptr, &swap_chain);
        if (FAILED(hr) && allow_tearing) {
            allow_tearing = false;
            scd.Flags = 0;
            hr = dxgi_factory->CreateSwapChainForHwnd(d3d_dev.Get(), w, &scd, nullptr, nullptr, &swap_chain);
        }
        if (FAILED(hr)) return false;
        dxgi_factory->MakeWindowAssociation(w, DXGI_MWA_NO_ALT_ENTER);

        // Compile HLSL shaders
        ComPtr<ID3DBlob> vs_blob, ps_blob, err_blob;
        hr = D3DCompile(kVideoVsHlsl, std::strlen(kVideoVsHlsl), "vs", nullptr, nullptr,
                        "main", "vs_4_0", 0, 0, &vs_blob, &err_blob);
        if (FAILED(hr)) return false;
        err_blob.Reset();
        hr = D3DCompile(kVideoPsHlsl, std::strlen(kVideoPsHlsl), "ps", nullptr, nullptr,
                        "main", "ps_4_0", 0, 0, &ps_blob, &err_blob);
        if (FAILED(hr)) return false;

        if (FAILED(d3d_dev->CreateVertexShader(vs_blob->GetBufferPointer(), vs_blob->GetBufferSize(), nullptr, &vs))) {
            return false;
        }
        if (FAILED(d3d_dev->CreatePixelShader(ps_blob->GetBufferPointer(), ps_blob->GetBufferSize(), nullptr, &ps))) {
            return false;
        }

        D3D11_BUFFER_DESC cbd{};
        cbd.ByteWidth = sizeof(ModeCBData);
        cbd.Usage = D3D11_USAGE_DEFAULT;
        cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        if (FAILED(d3d_dev->CreateBuffer(&cbd, nullptr, &mode_cb))) return false;

        D3D11_SAMPLER_DESC sampd{};
        sampd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sampd.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
        sampd.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
        sampd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        if (FAILED(d3d_dev->CreateSamplerState(&sampd, &sampler))) return false;

        D3D11_RASTERIZER_DESC rastd{};
        rastd.FillMode = D3D11_FILL_SOLID;
        rastd.CullMode = D3D11_CULL_NONE;
        if (FAILED(d3d_dev->CreateRasterizerState(&rastd, &rast_state))) return false;

        // Direct2D 1.1 + DirectWrite sharing DXGI device
        D2D1_FACTORY_OPTIONS fopt{};
        if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1),
                                     &fopt, reinterpret_cast<void**>(d2d_factory.GetAddressOf())))) {
            return false;
        }
        if (FAILED(d2d_factory->CreateDevice(dxgi_dev.Get(), &d2d_device))) return false;
        if (FAILED(d2d_device->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &d2d_ctx))) return false;
        d2d_ctx->SetDpi(96.0f, 96.0f);

        if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                       reinterpret_cast<IUnknown**>(dwrite_factory.GetAddressOf())))) {
            return false;
        }
        dwrite_factory->CreateTextFormat(
            L"Consolas", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, 12.0f, L"en-US", &hud_font);
        dwrite_factory->CreateTextFormat(
            L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, 11.5f, L"en-US", &hud_btn_font);
        dwrite_factory->CreateTextFormat(
            L"Segoe UI", nullptr, DWRITE_FONT_WEIGHT_MEDIUM, DWRITE_FONT_STYLE_NORMAL,
            DWRITE_FONT_STRETCH_NORMAL, 11.5f, L"en-US", &toast_font);
        if (hud_font) {
            hud_font->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        }
        if (hud_btn_font) {
            hud_btn_font->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            hud_btn_font->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        }
        if (toast_font) {
            toast_font->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            toast_font->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        }

        return create_swapchain_targets();
    }

    void reset_hud_brushes() {
        br_bg.Reset();
        br_bg_dark.Reset();
        br_border.Reset();
        br_emerald.Reset();
        br_coral.Reset();
        br_coral_glow.Reset();
        br_btn.Reset();
        br_btn_hover.Reset();
        br_danger.Reset();
        br_txt.Reset();
        br_muted.Reset();
    }

    bool create_hud_brushes() {
        if (!d2d_ctx) return false;
        reset_hud_brushes();
        d2d_ctx->CreateSolidColorBrush(D2D1::ColorF(0x111722, 0.92f), &br_bg);
        d2d_ctx->CreateSolidColorBrush(D2D1::ColorF(0x0A0C12, 0.96f), &br_bg_dark);
        d2d_ctx->CreateSolidColorBrush(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.14f), &br_border);
        d2d_ctx->CreateSolidColorBrush(D2D1::ColorF(0x34D399, 1.0f), &br_emerald);
        d2d_ctx->CreateSolidColorBrush(D2D1::ColorF(0xE9534F, 0.95f), &br_coral);
        d2d_ctx->CreateSolidColorBrush(D2D1::ColorF(0xF47A60, 0.85f), &br_coral_glow);
        d2d_ctx->CreateSolidColorBrush(D2D1::ColorF(0x1F2736, 0.95f), &br_btn);
        d2d_ctx->CreateSolidColorBrush(D2D1::ColorF(0x2B3549, 0.98f), &br_btn_hover);
        d2d_ctx->CreateSolidColorBrush(D2D1::ColorF(0x521C22, 0.95f), &br_danger);
        d2d_ctx->CreateSolidColorBrush(D2D1::ColorF(0xF8FAFC, 1.0f), &br_txt);
        d2d_ctx->CreateSolidColorBrush(D2D1::ColorF(0x94A3B8, 1.0f), &br_muted);
        return br_bg && br_bg_dark && br_border && br_emerald && br_coral &&
               br_coral_glow && br_btn && br_btn_hover && br_danger && br_txt && br_muted;
    }

    bool create_swapchain_targets() {
        ComPtr<ID3D11Texture2D> backbuf;
        if (FAILED(swap_chain->GetBuffer(0, IID_PPV_ARGS(&backbuf)))) return false;
        if (FAILED(d3d_dev->CreateRenderTargetView(backbuf.Get(), nullptr, &rtv))) return false;

        ComPtr<IDXGISurface> surface;
        if (FAILED(swap_chain->GetBuffer(0, IID_PPV_ARGS(&surface)))) return false;
        D2D1_BITMAP_PROPERTIES1 bp = D2D1::BitmapProperties1(
            D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
            96.0f, 96.0f);
        if (FAILED(d2d_ctx->CreateBitmapFromDxgiSurface(surface.Get(), &bp, &d2d_target_bitmap))) {
            return false;
        }
        if (!br_bg && !create_hud_brushes()) {
            return false;
        }
        return true;
    }

    void resize_swapchain(uint32_t w, uint32_t h) {
        if (!swap_chain || w == 0 || h == 0) return;
        client_w = w;
        client_h = h;
        d2d_ctx->SetTarget(nullptr);
        d2d_target_bitmap.Reset();
        d3d_ctx->OMSetRenderTargets(0, nullptr, nullptr);
        rtv.Reset();
        d3d_ctx->Flush();
        UINT sc_flags = allow_tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0u;
        if (SUCCEEDED(swap_chain->ResizeBuffers(0, w, h, DXGI_FORMAT_UNKNOWN, sc_flags))) {
            create_swapchain_targets();
        }
    }

    bool ensure_video_textures(uint32_t w, uint32_t h, bool is_nv12) {
        if (tex_y && video_tex_w == w && video_tex_h == h && video_tex_nv12 == is_nv12) {
            return true;
        }
        tex_y.Reset(); srv_y.Reset();
        tex_uv.Reset(); srv_uv.Reset();
        tex_u.Reset(); srv_u.Reset();
        tex_v.Reset(); srv_v.Reset();

        auto create_plane = [&](uint32_t pw, uint32_t ph, DXGI_FORMAT fmt,
                                ComPtr<ID3D11Texture2D>& out_tex,
                                ComPtr<ID3D11ShaderResourceView>& out_srv) -> bool {
            D3D11_TEXTURE2D_DESC td{};
            td.Width = pw;
            td.Height = ph;
            td.MipLevels = 1;
            td.ArraySize = 1;
            td.Format = fmt;
            td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DYNAMIC;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            td.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            if (FAILED(d3d_dev->CreateTexture2D(&td, nullptr, &out_tex))) return false;
            if (FAILED(d3d_dev->CreateShaderResourceView(out_tex.Get(), nullptr, &out_srv))) return false;
            return true;
        };

        uint32_t cw = std::max<uint32_t>(1, w / 2);
        uint32_t ch = std::max<uint32_t>(1, h / 2);
        if (!create_plane(w, h, DXGI_FORMAT_R8_UNORM, tex_y, srv_y)) return false;
        if (is_nv12) {
            if (!create_plane(cw, ch, DXGI_FORMAT_R8G8_UNORM, tex_uv, srv_uv)) return false;
        } else {
            if (!create_plane(cw, ch, DXGI_FORMAT_R8_UNORM, tex_u, srv_u)) return false;
            if (!create_plane(cw, ch, DXGI_FORMAT_R8_UNORM, tex_v, srv_v)) return false;
        }

        video_tex_w = w;
        video_tex_h = h;
        video_tex_nv12 = is_nv12;
        return true;
    }

    void upload_plane(ID3D11Texture2D* tex, const uint8_t* src, uint32_t row_bytes,
                      uint32_t src_stride, uint32_t rows, size_t src_buf_size) {
        if (!tex || !src || src_stride < row_bytes || rows == 0) return;
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(d3d_ctx->Map(tex, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) return;
        auto* dst = static_cast<uint8_t*>(mapped.pData);
        if (mapped.RowPitch == src_stride && src_stride == row_bytes &&
            static_cast<size_t>(rows) * row_bytes <= src_buf_size) {
            std::memcpy(dst, src, static_cast<size_t>(row_bytes) * rows);
        } else {
            for (uint32_t r = 0; r < rows; ++r) {
                size_t soff = static_cast<size_t>(r) * src_stride;
                if (soff + row_bytes > src_buf_size) break;
                std::memcpy(dst + static_cast<size_t>(r) * mapped.RowPitch, src + soff, row_bytes);
            }
        }
        d3d_ctx->Unmap(tex, 0);
    }

    void upload_video_frame(const DecodedFrame& df) {
        if (df.width == 0 || df.height == 0 || df.y.empty() || df.u.empty()) return;
        if (!ensure_video_textures(df.width, df.height, df.is_nv12)) return;

        upload_plane(tex_y.Get(), df.y.data(), df.width, df.y_stride, df.height, df.y.size());
        uint32_t ch = std::max<uint32_t>(1, df.height / 2);
        if (df.is_nv12) {
            uint32_t uv_row_bytes = (df.width / 2) * 2;
            upload_plane(tex_uv.Get(), df.u.data(), uv_row_bytes, df.u_stride, ch, df.u.size());
        } else if (!df.v.empty()) {
            uint32_t cw = std::max<uint32_t>(1, df.width / 2);
            upload_plane(tex_u.Get(), df.u.data(), cw, df.u_stride, ch, df.u.size());
            upload_plane(tex_v.Get(), df.v.data(), cw, df.v_stride, ch, df.v.size());
        }
    }

    void update_cursor_bitmap(const CursorImage& ci) {
        active_cursor = ci;
        cursor_bitmap.Reset();
        if (!d2d_ctx || !ci.visible || ci.width == 0 || ci.height == 0 ||
            ci.rgba.size() < static_cast<size_t>(ci.width) * ci.height * 4u) {
            return;
        }
        // Convert RGBA -> premultiplied BGRA for Direct2D
        std::vector<uint8_t> bgra(static_cast<size_t>(ci.width) * ci.height * 4u);
        for (size_t i = 0; i < static_cast<size_t>(ci.width) * ci.height; ++i) {
            uint8_t r = ci.rgba[i * 4 + 0];
            uint8_t g = ci.rgba[i * 4 + 1];
            uint8_t b = ci.rgba[i * 4 + 2];
            uint8_t a = ci.rgba[i * 4 + 3];
            bgra[i * 4 + 0] = static_cast<uint8_t>((static_cast<uint32_t>(b) * a + 127u) / 255u);
            bgra[i * 4 + 1] = static_cast<uint8_t>((static_cast<uint32_t>(g) * a + 127u) / 255u);
            bgra[i * 4 + 2] = static_cast<uint8_t>((static_cast<uint32_t>(r) * a + 127u) / 255u);
            bgra[i * 4 + 3] = a;
        }
        D2D1_BITMAP_PROPERTIES props = D2D1::BitmapProperties(
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
            96.0f, 96.0f);
        d2d_ctx->CreateBitmap(D2D1::SizeU(ci.width, ci.height), bgra.data(),
                              ci.width * 4u, &props, &cursor_bitmap);
    }

    void load_app_icon_bitmap() {
        if (app_icon_bitmap || app_icon_tried || !d2d_ctx) return;
        app_icon_tried = true;

        ComPtr<IWICImagingFactory> wic;
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                    IID_PPV_ARGS(&wic))) || !wic) {
            return;
        }

        auto make_from_wic = [&](IWICBitmapSource* src) -> bool {
            if (!src) return false;
            ComPtr<IWICFormatConverter> conv;
            if (FAILED(wic->CreateFormatConverter(&conv)) || !conv) return false;
            if (FAILED(conv->Initialize(src, GUID_WICPixelFormat32bppPBGRA,
                                        WICBitmapDitherTypeNone, nullptr, 0.0,
                                        WICBitmapPaletteTypeMedianCut))) {
                return false;
            }
            return SUCCEEDED(d2d_ctx->CreateBitmapFromWicBitmap(
                conv.Get(), static_cast<const D2D1_BITMAP_PROPERTIES*>(nullptr), &app_icon_bitmap));
        };

        std::wstring png_path = resolve_client_asset_path(L"ragudesk-icon.png");
        if (!png_path.empty()) {
            ComPtr<IWICBitmapDecoder> decoder;
            ComPtr<IWICBitmapFrameDecode> frame;
            if (SUCCEEDED(wic->CreateDecoderFromFilename(png_path.c_str(), nullptr, GENERIC_READ,
                                                         WICDecodeMetadataCacheOnDemand, &decoder)) &&
                decoder && SUCCEEDED(decoder->GetFrame(0, &frame)) && frame &&
                make_from_wic(frame.Get())) {
                return;
            }
        }

        HICON hico = static_cast<HICON>(LoadImageW(
            GetModuleHandleW(nullptr), MAKEINTRESOURCEW(IDI_APPICON),
            IMAGE_ICON, 64, 64, LR_DEFAULTCOLOR));
        if (hico) {
            ComPtr<IWICBitmap> wic_bmp;
            if (SUCCEEDED(wic->CreateBitmapFromHICON(hico, &wic_bmp)) && wic_bmp) {
                make_from_wic(wic_bmp.Get());
            }
            DestroyIcon(hico);
        }
    }

    void draw_app_icon_or_fallback(const D2D1_RECT_F& dst, float opacity = 1.0f) {
        if (app_icon_bitmap) {
            d2d_ctx->DrawBitmap(app_icon_bitmap.Get(), &dst, opacity,
                                D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC, nullptr, nullptr);
        } else {
            float rx = std::max(4.0f, (dst.right - dst.left) * 0.25f);
            D2D1_ROUNDED_RECT frr = D2D1::RoundedRect(dst, rx, rx);
            d2d_ctx->FillRoundedRectangle(frr, br_coral.Get());
            if (hud_btn_font) {
                d2d_ctx->DrawTextW(L"RD", 2, hud_btn_font.Get(), dst, br_txt.Get());
            }
        }
    }

    void compute_hud_layout(float cw, float ch) {
        hud_buttons.clear();
        if (hud_mode == HudMode::Bubble) {
            float avail_x = std::max(0.0f, cw - 2.0f * kHudMargin - kHudBubbleSize);
            float avail_y = std::max(0.0f, ch - 2.0f * kHudMargin - kHudBubbleSize);
            float bx = kHudMargin + std::clamp(hud_anchor_nx, 0.0f, 1.0f) * avail_x;
            float by = kHudMargin + std::clamp(hud_anchor_ny, 0.0f, 1.0f) * avail_y;
            hud_rect = D2D1::RectF(bx, by, bx + kHudBubbleSize, by + kHudBubbleSize);
            hud_favicon_rect = hud_rect;
            hud_telem_rect = D2D1_RECT_F{};
            hud_grip_x = 0.0f;
            hud_dot_pt = D2D1::Point2F(hud_rect.right - 6.5f, hud_rect.bottom - 6.5f);
            hud_buttons.push_back({hud_rect, L"", kHudBtnBubble, false, false});
            return;
        }

        bool compact = (cw < 920.0f);
        float pill_w = compact ? std::max(500.0f, std::min(840.0f, cw - 16.0f))
                               : std::min(900.0f, std::max(720.0f, cw - 20.0f));
        pill_w = std::min(pill_w, std::max(300.0f, cw - 2.0f * kHudMargin));

        float avail_x = std::max(0.0f, cw - 2.0f * kHudMargin - pill_w);
        float avail_y = std::max(0.0f, ch - 2.0f * kHudMargin - kHudPillH);
        float px = kHudMargin + std::clamp(hud_anchor_nx, 0.0f, 1.0f) * avail_x;
        float py = kHudMargin + std::clamp(hud_anchor_ny, 0.0f, 1.0f) * avail_y;
        hud_rect = D2D1::RectF(px, py, px + pill_w, py + kHudPillH);
        hud_favicon_on_right = (hud_anchor_nx > 0.65f);

        const bool imm_on = immersive_mode.load(std::memory_order_relaxed);
        const float min_w = compact ? 24.0f : 26.0f;
        const float exit_w = compact ? 44.0f : 78.0f;
        const float file_w = compact ? 42.0f : 68.0f;
        const float aud_w = compact ? 48.0f : 54.0f;
        const float game_w = compact ? 48.0f : 104.0f;
        const float imm_w = compact ? 46.0f : 122.0f;
        const float full_w = compact ? 44.0f : 88.0f;

        std::wstring full_lbl = compact ? L"Full" : (is_fullscreen ? L"Window [F11]" : L"Full [F11]");
        std::wstring imm_lbl = compact ? L"Imm" : L"Immersive [C+A+I]";
        std::wstring game_lbl = compact ? L"Game" : L"Game [C+A+G]";
        std::wstring aud_lbl = audio_muted.load() ? L"Muted" : L"Audio";
        std::wstring file_lbl = compact ? L"File" : L"Send File";
        std::wstring exit_lbl = compact ? L"Exit" : L"Disconnect";

        if (!hud_favicon_on_right) {
            hud_favicon_rect = D2D1::RectF(px + 5.0f, py + 4.0f, px + 35.0f, py + 34.0f);
            hud_buttons.push_back({hud_favicon_rect, L"", kHudBtnFavicon, false, false});
            hud_grip_x = px + 42.0f;
            hud_dot_pt = D2D1::Point2F(px + 57.0f, py + kHudPillH * 0.5f);

            float rx = px + pill_w - 6.0f;
            auto push_btn = [&](float bw, const std::wstring& lbl, int id, bool active, bool danger) {
                float bx0 = rx - bw;
                hud_buttons.push_back({D2D1::RectF(bx0, py + 6.0f, rx, py + kHudPillH - 6.0f), lbl, id, active, danger});
                rx = bx0 - 5.0f;
            };
            push_btn(min_w, L"\u2014", kHudBtnMinimize, false, false);
            push_btn(exit_w, exit_lbl, kHudBtnDisconnect, false, true);
            push_btn(file_w, file_lbl, kHudBtnSendFile, false, false);
            push_btn(aud_w, aud_lbl, kHudBtnAudio, audio_muted.load(), false);
            push_btn(game_w, game_lbl, kHudBtnGameMode, relative_mouse, false);
            push_btn(imm_w, imm_lbl, kHudBtnImmersive, imm_on, false);
            push_btn(full_w, full_lbl, kHudBtnFullscreen, is_fullscreen, false);

            hud_telem_rect = D2D1::RectF(px + 66.0f, py, std::max(px + 66.0f, rx - 6.0f), py + kHudPillH);
        } else {
            hud_favicon_rect = D2D1::RectF(px + pill_w - 35.0f, py + 4.0f, px + pill_w - 5.0f, py + 34.0f);
            hud_buttons.push_back({hud_favicon_rect, L"", kHudBtnFavicon, false, false});
            hud_buttons.push_back({D2D1::RectF(px + 6.0f, py + 6.0f, px + 6.0f + min_w, py + kHudPillH - 6.0f),
                                   L"\u2014", kHudBtnMinimize, false, false});
            hud_grip_x = px + 12.0f + min_w;
            hud_dot_pt = D2D1::Point2F(hud_grip_x + 15.0f, py + kHudPillH * 0.5f);

            float rx = px + pill_w - 41.0f;
            auto push_btn = [&](float bw, const std::wstring& lbl, int id, bool active, bool danger) {
                float bx0 = rx - bw;
                hud_buttons.push_back({D2D1::RectF(bx0, py + 6.0f, rx, py + kHudPillH - 6.0f), lbl, id, active, danger});
                rx = bx0 - 5.0f;
            };
            push_btn(exit_w, exit_lbl, kHudBtnDisconnect, false, true);
            push_btn(file_w, file_lbl, kHudBtnSendFile, false, false);
            push_btn(aud_w, aud_lbl, kHudBtnAudio, audio_muted.load(), false);
            push_btn(game_w, game_lbl, kHudBtnGameMode, relative_mouse, false);
            push_btn(imm_w, imm_lbl, kHudBtnImmersive, imm_on, false);
            push_btn(full_w, full_lbl, kHudBtnFullscreen, is_fullscreen, false);

            float tx0 = hud_dot_pt.x + 9.0f;
            hud_telem_rect = D2D1::RectF(tx0, py, std::max(tx0, rx - 6.0f), py + kHudPillH);
        }
    }

    bool point_in_hud(float x, float y) const {
        return x >= hud_rect.left && x <= hud_rect.right &&
               y >= hud_rect.top && y <= hud_rect.bottom;
    }

    int hit_test_hud_button(float x, float y) const {
        if (!point_in_hud(x, y)) return kHudBtnNone;
        if (hud_mode == HudMode::Bubble) return kHudBtnBubble;
        for (const auto& b : hud_buttons) {
            if (x >= b.rect.left && x <= b.rect.right &&
                y >= b.rect.top && y <= b.rect.bottom) {
                return b.id;
            }
        }
        return kHudBtnNone;
    }

    void map_client_to_norm(float x, float y, float& nx, float& ny) const {
        float w = std::max(1.0f, video_dst_rect.right - video_dst_rect.left);
        float h = std::max(1.0f, video_dst_rect.bottom - video_dst_rect.top);
        nx = std::clamp((x - video_dst_rect.left) / w, 0.0f, 1.0f);
        ny = std::clamp((y - video_dst_rect.top) / h, 0.0f, 1.0f);
    }

    void render_frame() {
        if (!d3d_ctx || !swap_chain || !rtv) return;

        // 1. Check pending video frame & cursor (swap reusable DecodedFrame buffers)
        bool got_frame = false;
        {
            std::lock_guard<std::mutex> lk(frame_mu);
            if (has_new_frame) {
                std::swap(upload_frame, latest_frame);
                has_new_frame = false;
                got_frame = true;
            }
        }
        if (got_frame) {
            upload_video_frame(upload_frame);
        }

        CursorImage ci;
        bool got_cursor = false;
        {
            std::lock_guard<std::mutex> lk(cursor_mu);
            if (has_new_cursor) {
                ci = std::move(pending_cursor);
                has_new_cursor = false;
                got_cursor = true;
            }
        }
        if (got_cursor) {
            update_cursor_bitmap(ci);
        }

        // 2. Clear backbuffer to Obsidian #0A0C12
        const float clear_col[4] = {10.0f / 255.0f, 12.0f / 255.0f, 18.0f / 255.0f, 1.0f};
        ID3D11RenderTargetView* rtvs[1] = {rtv.Get()};
        d3d_ctx->OMSetRenderTargets(1, rtvs, nullptr);
        d3d_ctx->ClearRenderTargetView(rtv.Get(), clear_col);

        // 3. Draw letterboxed YUV video quad
        float cw = static_cast<float>(std::max<uint32_t>(1, client_w));
        float ch = static_cast<float>(std::max<uint32_t>(1, client_h));
        if (tex_y && video_tex_w > 0 && video_tex_h > 0) {
            float src_ar = static_cast<float>(video_tex_w) / static_cast<float>(video_tex_h);
            float dst_ar = cw / ch;
            float vw = cw, vh = ch, vx = 0.0f, vy = 0.0f;
            if (dst_ar > src_ar) {
                vh = ch;
                vw = vh * src_ar;
                vx = (cw - vw) * 0.5f;
            } else {
                vw = cw;
                vh = vw / src_ar;
                vy = (ch - vh) * 0.5f;
            }
            video_dst_rect = D2D1::RectF(vx, vy, vx + vw, vy + vh);

            D3D11_VIEWPORT vp{vx, vy, vw, vh, 0.0f, 1.0f};
            d3d_ctx->RSSetViewports(1, &vp);
            d3d_ctx->RSSetState(rast_state.Get());
            d3d_ctx->IASetInputLayout(nullptr);
            d3d_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);

            ModeCBData cbd{};
            cbd.is_nv12 = video_tex_nv12 ? 1u : 0u;
            d3d_ctx->UpdateSubresource(mode_cb.Get(), 0, nullptr, &cbd, 0, 0);

            ID3D11Buffer* cbs[1] = {mode_cb.Get()};
            ID3D11ShaderResourceView* srvs[4] = {
                srv_y.Get(),
                video_tex_nv12 ? srv_uv.Get() : nullptr,
                video_tex_nv12 ? nullptr : srv_u.Get(),
                video_tex_nv12 ? nullptr : srv_v.Get(),
            };
            ID3D11SamplerState* samps[1] = {sampler.Get()};
            d3d_ctx->VSSetShader(vs.Get(), nullptr, 0);
            d3d_ctx->PSSetShader(ps.Get(), nullptr, 0);
            d3d_ctx->PSSetConstantBuffers(0, 1, cbs);
            d3d_ctx->PSSetShaderResources(0, 4, srvs);
            d3d_ctx->PSSetSamplers(0, 1, samps);
            d3d_ctx->Draw(4, 0);

            ID3D11ShaderResourceView* null_srvs[4] = {nullptr, nullptr, nullptr, nullptr};
            d3d_ctx->PSSetShaderResources(0, 4, null_srvs);
        } else {
            video_dst_rect = D2D1::RectF(0.0f, 0.0f, cw, ch);
        }

        // 4. Direct2D overlay (Cursor + Movable/Collapsible Obsidian-Coral HUD)
        if (d2d_ctx && d2d_target_bitmap) {
            compute_hud_layout(cw, ch);
            load_app_icon_bitmap();

            d2d_ctx->SetTarget(d2d_target_bitmap.Get());
            d2d_ctx->BeginDraw();
            d2d_ctx->SetTransform(D2D1::Matrix3x2F::Identity());

            // Software remote cursor overlay when not over HUD or dragging HUD
            if (!relative_mouse && mouse_in_client && !hud_dragging &&
                !point_in_hud(mouse_client_x, mouse_client_y) &&
                cursor_bitmap && active_cursor.visible) {
                float cx = mouse_client_x - static_cast<float>(active_cursor.hot_x);
                float cy = mouse_client_y - static_cast<float>(active_cursor.hot_y);
                D2D1_RECT_F cr = D2D1::RectF(
                    cx, cy, cx + static_cast<float>(active_cursor.width),
                    cy + static_cast<float>(active_cursor.height));
                d2d_ctx->DrawBitmap(cursor_bitmap.Get(), &cr, 1.0f,
                                    D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
            }

            if (br_bg || create_hud_brushes()) {
                uint32_t cfps = 0, rtt = 0, sw = 0, sh = 0;
                std::string st_txt;
                std::chrono::steady_clock::time_point st_ts{};
                {
                    std::lock_guard<std::mutex> lk(stats_mu);
                    cfps = client_fps;
                    rtt = rtt_us;
                    sw = stream_w ? stream_w : static_cast<uint16_t>(video_tex_w);
                    sh = stream_h ? stream_h : static_cast<uint16_t>(video_tex_h);
                    st_txt = last_status;
                    st_ts = last_status_ts;
                }

                bool toast_active = !st_txt.empty() &&
                    (std::chrono::steady_clock::now() - st_ts < std::chrono::milliseconds(3500));

                if (hud_mode == HudMode::Bubble) {
                    bool hi = hovered_hud_area || hud_dragging;
                    float op = hi ? 1.0f : 0.88f;
                    D2D1_ROUNDED_RECT brr = D2D1::RoundedRect(hud_rect, 11.0f, 11.0f);
                    d2d_ctx->FillRoundedRectangle(brr, br_bg.Get());
                    d2d_ctx->DrawRoundedRectangle(brr, hi ? br_coral_glow.Get() : br_border.Get(),
                                                  hi ? 1.75f : 1.1f);

                    D2D1_RECT_F ir = D2D1::RectF(hud_rect.left + 3.0f, hud_rect.top + 3.0f,
                                                 hud_rect.right - 3.0f, hud_rect.bottom - 3.0f);
                    draw_app_icon_or_fallback(ir, op);

                    d2d_ctx->FillEllipse(D2D1::Ellipse(hud_dot_pt, 5.2f, 5.2f), br_bg_dark.Get());
                    d2d_ctx->FillEllipse(D2D1::Ellipse(hud_dot_pt, 3.6f, 3.6f),
                                         (relative_mouse || immersive_mode.load(std::memory_order_relaxed))
                                             ? br_coral.Get()
                                             : br_emerald.Get());

                    if (hovered_hud_area && !hud_dragging && !toast_active && !relative_mouse) {
                        wchar_t tip_buf[128]{};
                        std::swprintf(tip_buf, std::size(tip_buf),
                                      L"%u FPS  \u00B7  %.1fms  \u00B7  Click: Menu  \u00B7  Drag: Move",
                                      cfps, static_cast<double>(rtt) / 1000.0);
                        float tip_w = 276.0f;
                        float tip_x = std::clamp(
                            (hud_rect.left + hud_rect.right - tip_w) * 0.5f,
                            kHudMargin, std::max(kHudMargin, cw - kHudMargin - tip_w));
                        float tip_y = (hud_rect.bottom + 34.0f <= ch) ? (hud_rect.bottom + 6.0f)
                                                                      : (hud_rect.top - 28.0f);
                        D2D1_RECT_F tr = D2D1::RectF(tip_x, tip_y, tip_x + tip_w, tip_y + 22.0f);
                        D2D1_ROUNDED_RECT trr = D2D1::RoundedRect(tr, 11.0f, 11.0f);
                        d2d_ctx->FillRoundedRectangle(trr, br_bg.Get());
                        d2d_ctx->DrawRoundedRectangle(trr, br_border.Get(), 0.75f);
                        if (toast_font) {
                            d2d_ctx->DrawTextW(tip_buf, static_cast<UINT32>(std::wcslen(tip_buf)),
                                               toast_font.Get(), tr, br_txt.Get());
                        }
                    }
                } else {
                    D2D1_ROUNDED_RECT pill_rr = D2D1::RoundedRect(hud_rect, kHudPillH * 0.5f, kHudPillH * 0.5f);
                    d2d_ctx->FillRoundedRectangle(pill_rr, br_bg.Get());
                    d2d_ctx->DrawRoundedRectangle(pill_rr, hud_dragging ? br_coral_glow.Get() : br_border.Get(),
                                                  hud_dragging ? 1.5f : 1.0f);

                    // 6-dot vertical drag grip
                    for (int row = 0; row < 3; ++row) {
                        float gy = hud_rect.top + 13.0f + static_cast<float>(row) * 6.0f;
                        for (int col = 0; col < 2; ++col) {
                            float gx = hud_grip_x + static_cast<float>(col) * 4.5f;
                            d2d_ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(gx, gy), 1.2f, 1.2f),
                                                 br_muted.Get());
                        }
                    }

                    // Live status dot
                    d2d_ctx->FillEllipse(D2D1::Ellipse(hud_dot_pt, 3.5f, 3.5f),
                                         (relative_mouse || immersive_mode.load(std::memory_order_relaxed))
                                             ? br_coral.Get()
                                             : br_emerald.Get());

                    if (hud_telem_rect.right > hud_telem_rect.left + 20.0f && hud_font) {
                        wchar_t telem_buf[128]{};
                        std::swprintf(telem_buf, std::size(telem_buf),
                                      L"%u FPS  \u00B7  %.1fms  \u00B7  %ux%u",
                                      cfps, static_cast<double>(rtt) / 1000.0, sw, sh);
                        d2d_ctx->DrawTextW(telem_buf, static_cast<UINT32>(std::wcslen(telem_buf)),
                                           hud_font.Get(), hud_telem_rect, br_txt.Get(),
                                           D2D1_DRAW_TEXT_OPTIONS_CLIP);
                    }

                    for (const auto& b : hud_buttons) {
                        if (b.id == kHudBtnFavicon) {
                            D2D1_RECT_F ir = D2D1::RectF(b.rect.left + 1.0f, b.rect.top + 1.0f,
                                                         b.rect.right - 1.0f, b.rect.bottom - 1.0f);
                            draw_app_icon_or_fallback(ir, 1.0f);
                            if (hovered_hud_btn == kHudBtnFavicon) {
                                d2d_ctx->DrawRoundedRectangle(D2D1::RoundedRect(b.rect, 8.0f, 8.0f),
                                                              br_coral_glow.Get(), 1.4f);
                            }
                            continue;
                        }

                        ID2D1SolidColorBrush* fill = br_btn.Get();
                        if (b.active) fill = br_coral.Get();
                        else if (b.danger) fill = (hovered_hud_btn == b.id) ? br_coral.Get() : br_danger.Get();
                        else if (hovered_hud_btn == b.id) fill = br_btn_hover.Get();

                        D2D1_ROUNDED_RECT brr = D2D1::RoundedRect(b.rect, 11.0f, 11.0f);
                        d2d_ctx->FillRoundedRectangle(brr, fill);
                        d2d_ctx->DrawRoundedRectangle(brr, br_border.Get(), 0.75f);
                        if (hud_btn_font) {
                            d2d_ctx->DrawTextW(b.label.c_str(), static_cast<UINT32>(b.label.size()),
                                               hud_btn_font.Get(), b.rect, br_txt.Get());
                        }
                    }
                }

                // Brief toast pill anchored near HUD (below or above if near bottom edge)
                if (toast_active) {
                    std::wstring wst = utf8_to_wide(st_txt);
                    float tw = std::min(520.0f, std::max(220.0f, static_cast<float>(wst.size()) * 7.2f + 28.0f));
                    float tx = std::clamp(
                        (hud_rect.left + hud_rect.right - tw) * 0.5f,
                        kHudMargin, std::max(kHudMargin, cw - kHudMargin - tw));
                    float ty = (hud_rect.bottom + 34.0f <= ch) ? (hud_rect.bottom + 6.0f)
                                                                 : (hud_rect.top - 28.0f);
                    D2D1_RECT_F tr = D2D1::RectF(tx, ty, tx + tw, ty + 22.0f);
                    D2D1_ROUNDED_RECT trr = D2D1::RoundedRect(tr, 11.0f, 11.0f);
                    d2d_ctx->FillRoundedRectangle(trr, br_bg.Get());
                    d2d_ctx->DrawRoundedRectangle(trr, br_border.Get(), 0.75f);
                    if (toast_font) {
                        d2d_ctx->DrawTextW(wst.c_str(), static_cast<UINT32>(wst.size()),
                                           toast_font.Get(), tr, br_emerald.Get());
                    }
                }
            }

            HRESULT hr = d2d_ctx->EndDraw();
            if (hr == D2DERR_RECREATE_TARGET) {
                d2d_ctx->SetTarget(nullptr);
                d2d_target_bitmap.Reset();
                app_icon_bitmap.Reset();
                app_icon_tried = false;
                reset_hud_brushes();
                create_swapchain_targets();
            }
        }

        swap_chain->Present(0, allow_tearing ? DXGI_PRESENT_ALLOW_TEARING : 0u);
    }

    LRESULT handle_msg(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
        switch (msg) {
            case WM_CREATE: {
                hwnd = w;
                atomic_hwnd.store(w, std::memory_order_release);
                BOOL dark = TRUE;
                DwmSetWindowAttribute(w, kDwmUseImmersiveDarkMode, &dark, sizeof(dark));
                DragAcceptFiles(w, TRUE);
                return 0;
            }
            case WM_SIZE: {
                uint32_t nw = LOWORD(lp);
                uint32_t nh = HIWORD(lp);
                if (nw > 0 && nh > 0 && wp != SIZE_MINIMIZED) {
                    resize_swapchain(nw, nh);
                    request_render();
                }
                return 0;
            }
            case WM_ACTIVATE: {
                if (LOWORD(wp) == WA_INACTIVE) {
                    hud_pointer_down = false;
                    hud_dragging = false;
                    hud_down_btn = kHudBtnNone;
                    release_swallowed_ll_keys();
                    if (relative_mouse) {
                        set_relative_mouse(false);
                    }
                }
                return 0;
            }
            case WM_KILLFOCUS: {
                held_buttons_mask = 0;
                hud_pointer_down = false;
                hud_dragging = false;
                hud_down_btn = kHudBtnNone;
                swallowed_hids.fill(false);
                release_swallowed_ll_keys();
                if (relative_mouse) {
                    set_relative_mouse(false);
                }
                return 0;
            }
            case WM_SYSCOMMAND: {
                if (immersive_mode.load(std::memory_order_acquire) && (wp & 0xFFF0u) == SC_KEYMENU) {
                    return 0;
                }
                return DefWindowProcW(w, msg, wp, lp);
            }
            case WM_CAPTURECHANGED: {
                if (reinterpret_cast<HWND>(lp) != w) {
                    held_buttons_mask = 0;
                    hud_pointer_down = false;
                    hud_dragging = false;
                    hud_down_btn = kHudBtnNone;
                }
                return 0;
            }
            case WM_SETCURSOR: {
                if (LOWORD(lp) == HTCLIENT) {
                    if (hud_dragging) {
                        SetCursor(LoadCursorW(nullptr, IDC_SIZEALL));
                        return TRUE;
                    }
                    if (!relative_mouse && point_in_hud(mouse_client_x, mouse_client_y)) {
                        if (hud_mode == HudMode::Bubble || hovered_hud_btn != kHudBtnNone) {
                            SetCursor(LoadCursorW(nullptr, IDC_HAND));
                        } else {
                            SetCursor(LoadCursorW(nullptr, IDC_SIZEALL));
                        }
                        return TRUE;
                    }
                    if (relative_mouse ||
                        (!point_in_hud(mouse_client_x, mouse_client_y) && cursor_bitmap && active_cursor.visible)) {
                        SetCursor(nullptr);
                        return TRUE;
                    }
                }
                return DefWindowProcW(w, msg, wp, lp);
            }
            case WM_INPUT: {
                if (!relative_mouse || GetForegroundWindow() != w || !running.load()) {
                    return DefWindowProcW(w, msg, wp, lp);
                }
                UINT sz = 0;
                GetRawInputData(reinterpret_cast<HRAWINPUT>(lp), RID_INPUT, nullptr, &sz, sizeof(RAWINPUTHEADER));
                if (sz > 0 && sz <= 256) {
                    uint8_t raw_buf[256]{};
                    if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lp), RID_INPUT,
                                        raw_buf, &sz, sizeof(RAWINPUTHEADER)) == sz) {
                        const auto* raw = reinterpret_cast<const RAWINPUT*>(raw_buf);
                        if (raw->header.dwType == RIM_TYPEMOUSE &&
                            (raw->data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE) == 0) {
                            LONG dx = raw->data.mouse.lLastX;
                            LONG dy = raw->data.mouse.lLastY;
                            if (dx != 0 || dy != 0) {
                                ByteWriter mw;
                                mw.write_u8(static_cast<uint8_t>(UdpMsgType::UDP_MOUSE_MOVE));
                                mw.write_u32(mouse_seq++);
                                mw.write_u8(kMouseFlagRelative);
                                mw.write_f32(static_cast<float>(dx));
                                mw.write_f32(static_cast<float>(dy));
                                send_udp(mw.data());
                            }
                        }
                    }
                }
                return 0;
            }
            case WM_MOUSEMOVE: {
                mouse_client_x = static_cast<float>(GET_X_LPARAM(lp));
                mouse_client_y = static_cast<float>(GET_Y_LPARAM(lp));
                mouse_in_client = true;

                if (hud_pointer_down) {
                    float dx = mouse_client_x - hud_drag_start_x;
                    float dy = mouse_client_y - hud_drag_start_y;
                    bool draggable = (hud_mode == HudMode::Bubble) ||
                                     (hud_down_btn == kHudBtnNone) ||
                                     (hud_down_btn == kHudBtnFavicon);
                    if (draggable && !hud_dragging && (dx * dx + dy * dy >= 25.0f)) {
                        hud_dragging = true;
                    }
                    if (hud_dragging) {
                        float cw = static_cast<float>(std::max<uint32_t>(1, client_w));
                        float ch = static_cast<float>(std::max<uint32_t>(1, client_h));
                        float rw = std::max(1.0f, hud_rect.right - hud_rect.left);
                        float rh = std::max(1.0f, hud_rect.bottom - hud_rect.top);
                        float avail_x = std::max(0.0f, cw - 2.0f * kHudMargin - rw);
                        float avail_y = std::max(0.0f, ch - 2.0f * kHudMargin - rh);
                        float nl = std::clamp(hud_drag_orig_left + dx, kHudMargin, kHudMargin + avail_x);
                        float nt = std::clamp(hud_drag_orig_top + dy, kHudMargin, kHudMargin + avail_y);
                        hud_anchor_nx = (avail_x > 1.0f) ? std::clamp((nl - kHudMargin) / avail_x, 0.0f, 1.0f) : 0.5f;
                        hud_anchor_ny = (avail_y > 1.0f) ? std::clamp((nt - kHudMargin) / avail_y, 0.0f, 1.0f) : 0.0f;
                        compute_hud_layout(cw, ch);
                        request_render();
                    }
                    return 0;
                }

                bool prev_hover_area = hovered_hud_area;
                int prev_hover = hovered_hud_btn;
                hovered_hud_area = (!relative_mouse && point_in_hud(mouse_client_x, mouse_client_y));
                hovered_hud_btn = hovered_hud_area ? hit_test_hud_button(mouse_client_x, mouse_client_y) : kHudBtnNone;
                if (!relative_mouse && running.load() && !hovered_hud_area) {
                    auto now = std::chrono::steady_clock::now();
                    if (now - last_abs_move_ts >= std::chrono::milliseconds(3)) {
                        last_abs_move_ts = now;
                        float nx = 0.0f, ny = 0.0f;
                        map_client_to_norm(mouse_client_x, mouse_client_y, nx, ny);
                        ByteWriter mw;
                        mw.write_u8(static_cast<uint8_t>(UdpMsgType::UDP_MOUSE_MOVE));
                        mw.write_u32(mouse_seq++);
                        mw.write_u8(0);
                        mw.write_f32(nx);
                        mw.write_f32(ny);
                        send_udp(mw.data());
                    }
                }
                if (hovered_hud_area != prev_hover_area || hovered_hud_btn != prev_hover ||
                    (!relative_mouse && cursor_bitmap && active_cursor.visible)) {
                    request_render();
                }
                return 0;
            }
            case WM_LBUTTONDOWN:
            case WM_LBUTTONUP:
            case WM_RBUTTONDOWN:
            case WM_RBUTTONUP:
            case WM_MBUTTONDOWN:
            case WM_MBUTTONUP:
            case WM_XBUTTONDOWN:
            case WM_XBUTTONUP: {
                float mx = static_cast<float>(GET_X_LPARAM(lp));
                float my = static_cast<float>(GET_Y_LPARAM(lp));
                if (msg == WM_LBUTTONDOWN && !relative_mouse && held_buttons_mask == 0 && point_in_hud(mx, my)) {
                    if (GetFocus() != w) SetFocus(w);
                    hud_pointer_down = true;
                    hud_dragging = false;
                    hud_drag_start_x = mx;
                    hud_drag_start_y = my;
                    hud_drag_orig_left = hud_rect.left;
                    hud_drag_orig_top = hud_rect.top;
                    hud_down_btn = (hud_mode == HudMode::Bubble) ? kHudBtnBubble : hit_test_hud_button(mx, my);
                    SetCapture(w);
                    request_render();
                    return 0;
                }
                if (msg == WM_LBUTTONUP && hud_pointer_down) {
                    bool was_drag = hud_dragging;
                    int down_btn = hud_down_btn;
                    hud_pointer_down = false;
                    hud_dragging = false;
                    hud_down_btn = kHudBtnNone;
                    if (held_buttons_mask == 0 && GetCapture() == w) {
                        ReleaseCapture();
                    }
                    float cw = static_cast<float>(std::max<uint32_t>(1, client_w));
                    float ch = static_cast<float>(std::max<uint32_t>(1, client_h));
                    if (!was_drag) {
                        if (hud_mode == HudMode::Bubble) {
                            if (point_in_hud(mx, my)) {
                                hud_mode = HudMode::Expanded;
                                compute_hud_layout(cw, ch);
                                hovered_hud_area = point_in_hud(mx, my);
                                hovered_hud_btn = hit_test_hud_button(mx, my);
                            }
                        } else {
                            int up_btn = hit_test_hud_button(mx, my);
                            if (up_btn != kHudBtnNone && up_btn == down_btn) {
                                if (up_btn == kHudBtnFavicon || up_btn == kHudBtnMinimize) {
                                    hud_mode = HudMode::Bubble;
                                    compute_hud_layout(cw, ch);
                                    hovered_hud_area = point_in_hud(mx, my);
                                    hovered_hud_btn = hit_test_hud_button(mx, my);
                                    set_status("HUD minimized to icon (Ctrl+Alt+H)");
                                } else if (up_btn == kHudBtnFullscreen) {
                                    toggle_fullscreen();
                                } else if (up_btn == kHudBtnImmersive) {
                                    set_immersive_mode(!immersive_mode.load(std::memory_order_acquire));
                                } else if (up_btn == kHudBtnGameMode) {
                                    set_relative_mouse(!relative_mouse);
                                } else if (up_btn == kHudBtnAudio) {
                                    bool next_mute = !audio_muted.load();
                                    audio_muted = next_mute;
                                    set_status(next_mute ? "Audio Muted" : "Audio Unmuted");
                                } else if (up_btn == kHudBtnSendFile) {
                                    open_send_file_dialog();
                                } else if (up_btn == kHudBtnDisconnect) {
                                    PostMessageW(w, WM_CLOSE, 0, 0);
                                }
                            }
                        }
                    }
                    request_render();
                    return 0;
                }
                if ((msg == WM_RBUTTONDOWN || msg == WM_RBUTTONUP ||
                     msg == WM_MBUTTONDOWN || msg == WM_MBUTTONUP) &&
                    !relative_mouse && held_buttons_mask == 0 && point_in_hud(mx, my)) {
                    return 0;
                }
                if (!running.load()) return 0;
                uint8_t btn = 1;
                bool down = false;
                switch (msg) {
                    case WM_LBUTTONDOWN: btn = 1; down = true; break;
                    case WM_LBUTTONUP: btn = 1; down = false; break;
                    case WM_MBUTTONDOWN: btn = 2; down = true; break;
                    case WM_MBUTTONUP: btn = 2; down = false; break;
                    case WM_RBUTTONDOWN: btn = 3; down = true; break;
                    case WM_RBUTTONUP: btn = 3; down = false; break;
                    case WM_XBUTTONDOWN:
                        btn = (GET_XBUTTON_WPARAM(wp) == XBUTTON1) ? 4 : 5;
                        down = true;
                        break;
                    case WM_XBUTTONUP:
                        btn = (GET_XBUTTON_WPARAM(wp) == XBUTTON1) ? 4 : 5;
                        down = false;
                        break;
                    default: break;
                }
                if (down && GetFocus() != w) {
                    SetFocus(w);
                }
                uint8_t bit = static_cast<uint8_t>(1u << (btn - 1u));
                if (down) {
                    if (held_buttons_mask == 0) SetCapture(w);
                    held_buttons_mask |= bit;
                } else {
                    held_buttons_mask &= static_cast<uint8_t>(~bit);
                    if (held_buttons_mask == 0 && GetCapture() == w) {
                        ReleaseCapture();
                    }
                }
                float nx = -1.0f, ny = -1.0f;
                if (!relative_mouse) {
                    map_client_to_norm(mx, my, nx, ny);
                }
                ByteWriter bw;
                bw.write_u8(btn);
                bw.write_u8(down ? 1 : 0);
                bw.write_f32(nx);
                bw.write_f32(ny);
                enqueue_tcp_high(TcpMsgType::INPUT_MOUSE_BUTTON, std::move(bw.data()));
                return 0;
            }
            case WM_MOUSEWHEEL:
            case WM_MOUSEHWHEEL: {
                if (!running.load()) return 0;
                float delta = static_cast<float>(GET_WHEEL_DELTA_WPARAM(wp)) / static_cast<float>(WHEEL_DELTA);
                ByteWriter ww;
                if (msg == WM_MOUSEHWHEEL) {
                    ww.write_f32(delta);
                    ww.write_f32(0.0f);
                } else {
                    ww.write_f32(0.0f);
                    ww.write_f32(delta);
                }
                enqueue_tcp_high(TcpMsgType::INPUT_MOUSE_WHEEL, std::move(ww.data()));
                return 0;
            }
            case WM_KEYDOWN:
            case WM_KEYUP:
            case WM_SYSKEYDOWN:
            case WM_SYSKEYUP: {
                if (!running.load()) return 0;
                bool down = (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN);
                bool repeat = down && ((lp & (1LL << 30)) != 0);
                uint16_t hid = hid_from_win_key(wp, lp);
                uint16_t mods = current_key_modifiers();
                // Require Left Alt so AltGr (LCtrl+RAlt) on Spanish/LatAm layouts never fires shortcuts
                bool ctrl_lalt = ((mods & (MOD_LCTRL | MOD_RCTRL)) != 0) &&
                                 ((mods & MOD_LALT) != 0);

                if (!down) {
                    if (hid < swallowed_hids.size() && swallowed_hids[hid]) {
                        swallowed_hids[hid] = false;
                        return 0;
                    }
                } else {
                    bool is_fs_shortcut =
                        (hid == ND_KEY_F11 || wp == VK_F11 ||
                         (ctrl_lalt && (hid == ND_KEY_F || wp == 'F' ||
                                        hid == ND_KEY_RETURN || wp == VK_RETURN)));
                    bool is_imm_shortcut = ctrl_lalt && (hid == ND_KEY_I || wp == 'I');
                    bool is_game_shortcut = ctrl_lalt && (hid == ND_KEY_G || wp == 'G');
                    bool is_hud_shortcut = ctrl_lalt && (hid == ND_KEY_H || wp == 'H');
                    bool is_mute_shortcut = ctrl_lalt && (hid == ND_KEY_M || wp == 'M');
                    bool is_disp_shortcut = ctrl_lalt && (hid == ND_KEY_D || wp == 'D') && displays.size() > 1;
                    bool is_quit_shortcut = ctrl_lalt && (hid == ND_KEY_Q || wp == 'Q');

                    if (is_fs_shortcut || is_imm_shortcut || is_game_shortcut || is_hud_shortcut ||
                        is_mute_shortcut || is_disp_shortcut || is_quit_shortcut) {
                        if (hid < swallowed_hids.size()) {
                            swallowed_hids[hid] = true;
                        }
                        if (repeat) return 0;
                        if (is_fs_shortcut) {
                            toggle_fullscreen();
                        } else if (is_imm_shortcut) {
                            set_immersive_mode(!immersive_mode.load(std::memory_order_acquire));
                            request_render();
                        } else if (is_game_shortcut) {
                            set_relative_mouse(!relative_mouse);
                            request_render();
                        } else if (is_hud_shortcut) {
                            hud_mode = (hud_mode == HudMode::Expanded) ? HudMode::Bubble : HudMode::Expanded;
                            float cw = static_cast<float>(std::max<uint32_t>(1, client_w));
                            float ch = static_cast<float>(std::max<uint32_t>(1, client_h));
                            compute_hud_layout(cw, ch);
                            hovered_hud_area = point_in_hud(mouse_client_x, mouse_client_y);
                            hovered_hud_btn = hovered_hud_area ? hit_test_hud_button(mouse_client_x, mouse_client_y) : kHudBtnNone;
                            set_status(hud_mode == HudMode::Bubble
                                           ? "HUD minimized to icon (Ctrl+Alt+H)"
                                           : "HUD expanded (Ctrl+Alt+H)");
                            request_render();
                        } else if (is_mute_shortcut) {
                            bool next_mute = !audio_muted.load();
                            audio_muted = next_mute;
                            set_status(next_mute ? "Audio Muted" : "Audio Unmuted");
                            request_render();
                        } else if (is_disp_shortcut) {
                            current_display = static_cast<uint16_t>((current_display + 1) % displays.size());
                            live_cfg.display_index = current_display;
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
                            enqueue_tcp_high(TcpMsgType::STREAM_CONFIG, std::move(cw.data()));
                        } else if (is_quit_shortcut) {
                            PostMessageW(w, WM_CLOSE, 0, 0);
                        }
                        return 0;
                    }
                }

                if (hid != ND_KEY_UNKNOWN) {
                    ByteWriter kw;
                    kw.write_u16(hid);
                    kw.write_u8(down ? 1 : 0);
                    kw.write_u16(mods);
                    enqueue_tcp_high(TcpMsgType::INPUT_KEY, std::move(kw.data()));
                }
                return 0;
            }
            case WM_DROPFILES: {
                HDROP drop = reinterpret_cast<HDROP>(wp);
                UINT count = DragQueryFileW(drop, 0xFFFFFFFFu, nullptr, 0);
                for (UINT i = 0; i < count; ++i) {
                    UINT len = DragQueryFileW(drop, i, nullptr, 0);
                    if (len > 0) {
                        std::wstring path_w(static_cast<size_t>(len) + 1, L'\0');
                        DragQueryFileW(drop, i, path_w.data(), len + 1);
                        path_w.resize(len);
                        queue_send_file(wide_to_utf8(path_w));
                    }
                }
                DragFinish(drop);
                return 0;
            }
            case WM_PAINT: {
                PAINTSTRUCT ps_paint{};
                BeginPaint(w, &ps_paint);
                render_frame();
                EndPaint(w, &ps_paint);
                return 0;
            }
            case WM_CLOSE:
                running = false;
                held_buttons_mask = 0;
                hud_pointer_down = false;
                hud_dragging = false;
                hud_down_btn = kHudBtnNone;
                if (GetCapture() == w) ReleaseCapture();
                set_immersive_mode(false, false);
                set_relative_mouse(false);
                DestroyWindow(w);
                return 0;
            case WM_DESTROY:
                held_buttons_mask = 0;
                hud_pointer_down = false;
                hud_dragging = false;
                hud_down_btn = kHudBtnNone;
                set_immersive_mode(false, false);
                set_relative_mouse(false);
                running = false;
                atomic_hwnd.store(nullptr, std::memory_order_release);
                hwnd = nullptr;
                request_render();
                PostQuitMessage(0);
                return 0;
            default:
                return DefWindowProcW(w, msg, wp, lp);
        }
    }

    static LRESULT CALLBACK wnd_proc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
        if (msg == WM_NCCREATE) {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
            auto* self = static_cast<Impl*>(cs->lpCreateParams);
            SetWindowLongPtrW(w, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
            return DefWindowProcW(w, msg, wp, lp);
        }
        auto* self = reinterpret_cast<Impl*>(GetWindowLongPtrW(w, GWLP_USERDATA));
        if (self) {
            return self->handle_msg(w, msg, wp, lp);
        }
        return DefWindowProcW(w, msg, wp, lp);
    }

    int run() {
        std::string closed_error;
        auto notify_closed = [&]() {
            if (opts.on_closed) {
                opts.on_closed(closed_error);
            }
        };

        struct HighResTimerGuard {
            HMODULE winmm = nullptr;
            unsigned int(__stdcall* end_fn)(unsigned int) = nullptr;
            bool active = false;
            HighResTimerGuard() {
                winmm = LoadLibraryW(L"winmm.dll");
                if (winmm) {
                    using MmPeriodFn = unsigned int(__stdcall*)(unsigned int);
                    auto begin_fn = reinterpret_cast<MmPeriodFn>(GetProcAddress(winmm, "timeBeginPeriod"));
                    end_fn = reinterpret_cast<MmPeriodFn>(GetProcAddress(winmm, "timeEndPeriod"));
                    if (begin_fn && begin_fn(1u) == 0u) active = true;
                }
            }
            ~HighResTimerGuard() {
                if (active && end_fn) end_fn(1u);
                if (winmm) FreeLibrary(winmm);
            }
        } timer_guard;
        (void)timer_guard;

        HRESULT com_hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        bool com_init = SUCCEEDED(com_hr);

        if (!udp_sock.bind_any(0)) {
            closed_error = "Failed to bind client UDP socket";
            std::cerr << closed_error << "\n";
            if (com_init) CoUninitialize();
            notify_closed();
            return 1;
        }
        udp_sock.configure_buffers(4 * 1024 * 1024, 4 * 1024 * 1024);

        TcpSocket sock;
        relay_bridge_token = 0;
        udp_is_relayed = false;
        host_udp_ep = Endpoint{};

        if (!opts.relay_server.empty() && !opts.remote_id.empty()) {
            auto rres = relay_connect_client(
                opts.relay_server, opts.relay_port, opts.remote_id,
                opts.relay_token, udp_sock, 6000, opts.force_relay);
            if (!rres.ok) {
                closed_error = "Relay connection failed: " + rres.error;
                std::cerr << closed_error << "\n";
                udp_sock.close();
                if (com_init) CoUninitialize();
                notify_closed();
                return 1;
            }
            sock = std::move(rres.tcp_sock);
            host_udp_ep = rres.udp_ep;
            relay_bridge_token = rres.bridge_token;
            udp_is_relayed = rres.udp_is_relayed;
        } else {
            sock = TcpSocket::connect_to(opts.host, opts.port, 5000);
            if (!sock.valid()) {
                closed_error = "Failed to connect to " + opts.host + ":" + std::to_string(opts.port);
                std::cerr << closed_error << "\n";
                udp_sock.close();
                if (com_init) CoUninitialize();
                notify_closed();
                return 1;
            }
        }

        SessionCipher cipher;
        std::string cid = load_or_create_client_id();
        uint32_t cli_caps = kCapHevc | kCapAv1 | kCapChroma444 | kCapHdr10 | kCapFec;
        if (OpusAudioDecoder::is_compiled()) cli_caps |= kCapOpus;
        HandshakeResult hs = perform_client_handshake(
            sock, opts.pin, opts.stream, get_local_hostname(), cipher, opts.encrypt,
            cid, opts.trusted_token, opts.request_pair, cli_caps);
        if (!hs.ok) {
            closed_error = "Handshake failed: " + hs.error;
            std::cerr << closed_error << "\n";
            udp_sock.close();
            if (com_init) CoUninitialize();
            notify_closed();
            return 1;
        }

        {
            std::lock_guard<std::mutex> lk(id_mu);
            peer_host_id = hs.host_id;
            peer_host_name = hs.peer_name;
        }
        session_id = hs.session_id;
        displays = hs.displays;
        current_display = opts.stream.display_index;
        live_cfg = opts.stream;
        audio_muted = (opts.stream.audio_enabled == 0);

        tcp_ch.attach(std::move(sock), cipher, opts.encrypt);
        if (!host_udp_ep.valid) {
            host_udp_ep = UdpSocket::resolve(opts.host, hs.udp_port);
        }
        udp_tx_cipher = cipher;
        udp_rx_cipher = cipher;

        for (int i = 0; i < 3; ++i) {
            std::vector<uint8_t> bind_payload = {static_cast<uint8_t>(UdpMsgType::UDP_BIND)};
            send_udp(bind_payload);
        }

        if (!opts.headless) {
            frame_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            if (!frame_event) {
                closed_error = "Failed to create client frame event";
                tcp_ch.close();
                udp_sock.close();
                if (com_init) CoUninitialize();
                notify_closed();
                return 1;
            }
        }

        running = true;
        if (!opts.send_file_path.empty()) {
            queue_send_file(opts.send_file_path);
        }

        // Gamepad client
        WinGamepadClient gamepad_client;
        std::atomic<uint32_t> raw_hid_seq{1};
        gamepad_client.on_connect = [this](const GamepadInfo& info) {
            if (!running.load()) return;
            enqueue_tcp_high(TcpMsgType::GAMEPAD_CONNECT, serialize_gamepad_info(info));
            set_status("Gamepad: " + info.name);
        };
        gamepad_client.on_disconnect = [this](uint8_t slot) {
            if (!running.load()) return;
            ByteWriter dw(4);
            dw.write_u8(slot);
            enqueue_tcp_high(TcpMsgType::GAMEPAD_DISCONNECT, std::move(dw.data()));
        };
        gamepad_client.on_state = [this](const GamepadState& gs) {
            if (!running.load()) return;
            ByteWriter sw(128);
            sw.write_u8(static_cast<uint8_t>(UdpMsgType::UDP_GAMEPAD_STATE));
            serialize_gamepad_state(gs, sw);
            send_udp(sw.data());
        };
        gamepad_client.on_raw_hid_in = [this, &raw_hid_seq](uint8_t slot, const uint8_t* usb64, size_t len) {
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
        gamepad_client.on_log = [](const std::string& m) {
            std::cout << "[RaguDesk-Gamepad] " << m << "\n";
        };
        if (!opts.headless) {
            gamepad_client.start();
        }

        // Clipboard sync (headless-safe: skip when headless)
        WinClipboard clipboard;
        if (!opts.headless) {
            clipboard.start([this](const std::string& txt) {
                if (!running.load() || txt.empty()) return;
                ByteWriter cw;
                cw.write_str32(txt);
                enqueue_tcp_low(TcpMsgType::CLIPBOARD_TEXT, std::move(cw.data()));
            });
        }

        // Dedicated video decode thread (MTA COM: owns WinMfDecoder for hardware DXVA)
        std::mutex dec_init_mu;
        std::condition_variable dec_init_cv;
        bool dec_init_done = false;
        bool dec_init_ok = false;
        std::thread decode_thread([&]() {
            HRESULT dcom_hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            bool dcom_ok = SUCCEEDED(dcom_hr);

            WinMfDecoder decoder;
            bool ok_init = decoder.init(opts.stream.video_codec);
            {
                std::lock_guard<std::mutex> lk(dec_init_mu);
                dec_init_ok = ok_init;
                dec_init_done = true;
            }
            dec_init_cv.notify_all();

            if (ok_init) {
                VideoCodec active_codec = opts.stream.video_codec;
                auto connect_ts = std::chrono::steady_clock::now();
                auto last_thumb = connect_ts;
                auto fps_start = connect_ts;
                auto last_decode_pli = connect_ts - std::chrono::seconds(1);
                bool saved_first_thumb = false;
                uint32_t fps_cnt = 0;
                uint32_t consecutive_no_output = 0;
                DecodedFrame work_frame;

                while (running.load()) {
                    ReassembledFrame rf;
                    {
                        std::unique_lock<std::mutex> lk(dec_mu);
                        dec_cv.wait(lk, [&]() {
                            return !running.load() || !dec_queue.empty();
                        });
                        if (!running.load()) break;
                        rf = std::move(dec_queue.front());
                        dec_queue.pop_front();
                    }

                    VideoCodec fcodec = video_codec_from_flags(rf.video_flags);
                    if (fcodec != active_codec) {
                        decoder.init(fcodec);
                        active_codec = fcodec;
                    }

                    if (decoder.decode(rf.data.data(), rf.data.size(), work_frame)) {
                        consecutive_no_output = 0;
                        ++fps_cnt;
                        auto t_now = std::chrono::steady_clock::now();
                        bool want_thumb = (!saved_first_thumb && t_now - connect_ts >= std::chrono::milliseconds(1500)) ||
                                          (saved_first_thumb && t_now - last_thumb >= std::chrono::seconds(15));
                        if (want_thumb && !opts.headless) {
                            saved_first_thumb = true;
                            last_thumb = t_now;
                            save_thumbnail_from_frame(work_frame, hs.host_id, opts.host);
                        }
                        {
                            std::lock_guard<std::mutex> lk(stats_mu);
                            stream_w = static_cast<uint16_t>(work_frame.width);
                            stream_h = static_cast<uint16_t>(work_frame.height);
                        }
                        {
                            std::lock_guard<std::mutex> lk(frame_mu);
                            std::swap(latest_frame, work_frame);
                            has_new_frame = true;
                            ++decoded_frames;
                        }
                        request_render();
                    } else {
                        ++consecutive_no_output;
                        bool need_more = decoder.last_decode_needed_more_input();
                        auto pli_now = std::chrono::steady_clock::now();
                        bool send_pli = (!need_more && (pli_now - last_decode_pli >= std::chrono::milliseconds(400))) ||
                                        (need_more && consecutive_no_output >= 8u &&
                                         (pli_now - last_decode_pli >= std::chrono::milliseconds(800)));
                        if (send_pli) {
                            last_decode_pli = pli_now;
                            std::vector<uint8_t> pli = {static_cast<uint8_t>(UdpMsgType::UDP_PLI)};
                            send_udp(pli);
                        }
                    }

                    auto fnow = std::chrono::steady_clock::now();
                    if (fnow - fps_start >= std::chrono::seconds(1)) {
                        double secs = std::chrono::duration<double>(fnow - fps_start).count();
                        std::lock_guard<std::mutex> lk(stats_mu);
                        client_fps = static_cast<uint32_t>(fps_cnt / std::max(0.001, secs) + 0.5);
                        fps_cnt = 0;
                        fps_start = fnow;
                    }
                }
            }

            if (dcom_ok) CoUninitialize();
        });

        {
            std::unique_lock<std::mutex> lk(dec_init_mu);
            dec_init_cv.wait(lk, [&]() { return dec_init_done; });
        }
        if (!dec_init_ok) {
            closed_error = "Failed to initialize Media Foundation video decoder";
            std::cerr << closed_error << "\n";
            running = false;
            dec_cv.notify_all();
            if (decode_thread.joinable()) decode_thread.join();
            if (!opts.headless) {
                clipboard.stop();
                gamepad_client.stop();
            }
            tcp_ch.close();
            udp_sock.close();
            if (frame_event) {
                CloseHandle(frame_event);
                frame_event = nullptr;
            }
            if (com_init) CoUninitialize();
            notify_closed();
            return 1;
        }

        // Create Win32 Window + D3D11/D2D1 if not headless
        if (!opts.headless) {
            HINSTANCE hinst = GetModuleHandleW(nullptr);
            const wchar_t* kClassName = L"RaguDeskD3D11ClientWnd";
            WNDCLASSEXW wc{};
            wc.cbSize = sizeof(wc);
            wc.style = CS_HREDRAW | CS_VREDRAW;
            wc.lpfnWndProc = Impl::wnd_proc;
            wc.hInstance = hinst;
            wc.hIcon = LoadIconW(hinst, MAKEINTRESOURCEW(IDI_APPICON));
            wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
            wc.hbrBackground = reinterpret_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
            wc.lpszClassName = kClassName;
            RegisterClassExW(&wc);

            int init_w = hs.displays.empty() ? 1280 : std::min<int>(1600, hs.displays[0].width);
            int init_h = hs.displays.empty() ? 720 : std::min<int>(900, hs.displays[0].height);
            RECT adj{0, 0, init_w, init_h};
            AdjustWindowRectEx(&adj, WS_OVERLAPPEDWINDOW, FALSE, 0);

            std::string title_u8 = "RaguDesk 2.0 \u2014 " + hs.peer_name + " (" + opts.host + ")";
            std::wstring title_w = utf8_to_wide(title_u8);
            hwnd = CreateWindowExW(
                0, kClassName, title_w.c_str(),
                WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                adj.right - adj.left, adj.bottom - adj.top,
                nullptr, nullptr, hinst, this);
            if (!hwnd || !init_d3d_and_d2d(hwnd)) {
                closed_error = "Failed to initialize Direct3D 11 / Direct2D client window";
                if (hwnd) {
                    DestroyWindow(hwnd);
                    hwnd = nullptr;
                }
                atomic_hwnd.store(nullptr, std::memory_order_release);
                running = false;
                dec_cv.notify_all();
                if (decode_thread.joinable()) decode_thread.join();
                clipboard.stop();
                gamepad_client.stop();
                tcp_ch.close();
                udp_sock.close();
                if (frame_event) {
                    CloseHandle(frame_event);
                    frame_event = nullptr;
                }
                if (com_init) CoUninitialize();
                notify_closed();
                return 1;
            }
            ShowWindow(hwnd, SW_SHOW);
            UpdateWindow(hwnd);
            SetForegroundWindow(hwnd);
            SetFocus(hwnd);
            if (opts.fullscreen) {
                toggle_fullscreen();
            }
            if (opts.immersive_mode) {
                set_immersive_mode(true, false);
            }
        }

        // Dedicated non-blocking outbound TCP priority sender thread
        std::thread tx_thread([&]() {
            while (running.load()) {
                OutTcpMsg msg;
                {
                    std::unique_lock<std::mutex> lk(tx_mu);
                    tx_cv.wait(lk, [&]() {
                        return !running.load() || !high_tx_q.empty() || !low_tx_q.empty();
                    });
                    if (!running.load()) break;
                    if (!high_tx_q.empty()) {
                        msg = std::move(high_tx_q.front());
                        high_tx_q.pop_front();
                    } else {
                        msg = std::move(low_tx_q.front());
                        low_tx_q.pop_front();
                    }
                }
                if (!tcp_ch.send_msg(msg.type, msg.payload)) {
                    running = false;
                    dec_cv.notify_all();
                    request_render();
                    break;
                }
            }
        });

        // UDP receiver thread (MTA COM: owns WinWasapiPlayback + pushes completed frames to decode_thread)
        std::thread udp_thread([&]() {
            HRESULT ucom_hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            bool ucom_ok = SUCCEEDED(ucom_hr);

            WinWasapiPlayback audio_out;
            bool audio_ok = (!opts.headless && opts.stream.audio_enabled) ? audio_out.init(48000, 2) : false;

            VideoReassembler reassembler;
            ImaAdpcmDecoder adpcm;
            OpusAudioDecoder opus_dec;
            bool opus_ok = false;
            uint32_t last_audio_seq = 0;
            std::vector<int16_t> opus_pcm;
            ImaAdpcm4chDecoder haptic_adpcm[kMaxGamepads];
            uint8_t buf[2048];
            std::vector<uint8_t> payload;
            std::vector<ReassembledFrame> completed;
            auto last_maint = std::chrono::steady_clock::now();
            auto last_bind = last_maint;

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
                if (!parse_udp_packet(raw_ptr, raw_len, session_id,
                                      udp_rx_cipher, opts.encrypt, payload) || payload.empty()) {
                    return;
                }
                auto mtype = static_cast<UdpMsgType>(payload[0]);
                auto push_completed = [&]() {
                    for (auto& rf : completed) {
                        bool is_key = (rf.video_flags & kVideoFlagKeyframe) != 0;
                        if (reassembler.waiting_for_idr() && !is_key) {
                            continue;
                        }
                        {
                            std::lock_guard<std::mutex> lk(dec_mu);
                            if (dec_queue.size() >= 2 && is_key) {
                                dec_queue.clear();
                            } else if (dec_queue.size() >= 2) {
                                dec_queue.pop_front();
                            }
                            dec_queue.push_back(std::move(rf));
                        }
                        dec_cv.notify_one();
                    }
                };
                if (mtype == UdpMsgType::UDP_VIDEO_FRAG) {
                    completed.clear();
                    reassembler.push_fragment(payload.data(), payload.size(), completed);
                    push_completed();
                } else if (mtype == UdpMsgType::UDP_VIDEO_FEC) {
                    completed.clear();
                    reassembler.push_fec_packet(payload.data(), payload.size(), completed);
                    push_completed();
                } else if (mtype == UdpMsgType::UDP_AUDIO && audio_ok && !audio_muted.load()) {
                    ByteReader ar(payload);
                    (void)ar.read_u8();
                    uint32_t aseq = ar.read_u32();
                    auto acodec = static_cast<AudioCodec>(ar.read_u8());
                    uint16_t samples = ar.read_u16();
                    (void)ar.read_u64();
                    if (ar.ok() && samples > 0) {
                        if (acodec == AudioCodec::OPUS) {
                            if (!opus_ok) opus_ok = opus_dec.init(48000, 2);
                            if (opus_ok) {
                                if (last_audio_seq > 0 && aseq > last_audio_seq + 1 &&
                                    aseq - last_audio_seq <= 4) {
                                    uint32_t miss = aseq - last_audio_seq - 1;
                                    for (uint32_t g = 0; g < miss; ++g) {
                                        if (opus_dec.decode_plc(samples, opus_pcm) && !opus_pcm.empty()) {
                                            audio_out.write_frames(opus_pcm.data(), opus_pcm.size() / 2);
                                        }
                                    }
                                }
                                if (opus_dec.decode(ar.ptr(), ar.remaining(), samples, opus_pcm) &&
                                    !opus_pcm.empty()) {
                                    audio_out.write_frames(opus_pcm.data(), opus_pcm.size() / 2);
                                }
                            }
                            last_audio_seq = aseq;
                        } else if (acodec == AudioCodec::IMA_ADPCM) {
                            auto pcm = adpcm.decode(ar.ptr(), ar.remaining(), samples);
                            if (!pcm.empty()) audio_out.write_frames(pcm.data(), pcm.size() / 2);
                            last_audio_seq = aseq;
                        } else if (acodec == AudioCodec::PCM16 && ar.remaining() >= static_cast<size_t>(samples) * 4u) {
                            audio_out.write_frames(reinterpret_cast<const int16_t*>(ar.ptr()), samples);
                            last_audio_seq = aseq;
                        }
                    }
                } else if (mtype == UdpMsgType::UDP_GAMEPAD_HID_OUT) {
                    ByteReader hr(payload.data() + 1, payload.size() - 1);
                    uint8_t slot = 0;
                    uint32_t seq = 0;
                    std::vector<uint8_t> report;
                    if (parse_gamepad_hid_out(hr, slot, seq, report) && !report.empty()) {
                        (void)seq;
                        gamepad_client.handle_raw_hid_out(slot, report.data(), report.size());
                    }
                } else if (mtype == UdpMsgType::UDP_HAPTIC_AUDIO && !opts.headless && !audio_muted.load()) {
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

            while (running.load()) {
                Endpoint src;
                int n = udp_sock.recv_from(buf, sizeof(buf), src, 3);
                if (n > 0) {
                    process_udp(n);
                    while (running.load() && (n = udp_sock.recv_from_nowait(buf, sizeof(buf), src)) > 0) {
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
            }

            if (audio_ok) audio_out.close();
            if (ucom_ok) CoUninitialize();
        });

        // TCP control receiver thread
        std::thread tcp_thread([&]() {
            FileReceiver file_rx;
            std::unordered_map<uint32_t, std::pair<std::string, uint64_t>> rx_meta;
            auto last_ping = std::chrono::steady_clock::now();
            while (running.load()) {
                auto now = std::chrono::steady_clock::now();
                if (now - last_ping >= std::chrono::seconds(1)) {
                    last_ping = now;
                    uint32_t cur_rtt = 0;
                    {
                        std::lock_guard<std::mutex> lk(stats_mu);
                        cur_rtt = rtt_us;
                    }
                    ByteWriter pw;
                    pw.write_u64(steady_now_us());
                    pw.write_u32(cur_rtt);
                    enqueue_tcp_high(TcpMsgType::PING, std::move(pw.data()));
                }
                if (!tcp_ch.poll_readable(50)) continue;

                TcpMsgType type{};
                uint8_t flags = 0;
                std::vector<uint8_t> payload;
                if (!tcp_ch.recv_msg(type, payload, flags, 2000)) {
                    running = false;
                    dec_cv.notify_all();
                    tx_cv.notify_all();
                    request_render();
                    break;
                }
                ByteReader r(payload);
                switch (type) {
                    case TcpMsgType::PONG: {
                        uint64_t ts = r.read_u64();
                        uint32_t hfps = r.read_u32();
                        uint32_t henc = r.read_u32();
                        uint32_t hkbps = r.read_u32();
                        if (r.remaining() >= 19 && r.read_u16() == 0x5632) {
                            (void)r.read_u32(); // capture_us
                            (void)r.read_u32(); // jitter_us
                            (void)r.read_u32(); // loss_permille
                            uint32_t abr_kbps = r.read_u32();
                            (void)r.read_u8();  // zero_copy
                            (void)r.read_str16();
                            if (abr_kbps > 0) hkbps = abr_kbps;
                        }
                        if (r.ok()) {
                            uint64_t now_us = steady_now_us();
                            std::lock_guard<std::mutex> lk(stats_mu);
                            rtt_us = (now_us > ts) ? static_cast<uint32_t>(now_us - ts) : 0;
                            host_fps = hfps;
                            host_encode_us = henc;
                            host_bitrate_kbps = hkbps;
                        }
                        break;
                    }
                    case TcpMsgType::CURSOR_SHAPE: {
                        CursorImage ci;
                        ci.width = r.read_u16();
                        ci.height = r.read_u16();
                        ci.hot_x = r.read_u16();
                        ci.hot_y = r.read_u16();
                        ci.visible = (r.read_u8() != 0);
                        size_t bytes = static_cast<size_t>(ci.width) * ci.height * 4u;
                        if (bytes <= 1024u * 1024u) {
                            ci.rgba.resize(bytes);
                            if (bytes > 0) r.read_bytes(ci.rgba.data(), bytes);
                            if (r.ok()) {
                                {
                                    std::lock_guard<std::mutex> lk(cursor_mu);
                                    pending_cursor = std::move(ci);
                                    has_new_cursor = true;
                                }
                                request_render();
                            }
                        }
                        break;
                    }
                    case TcpMsgType::CLIPBOARD_TEXT: {
                        std::string txt = r.read_str32();
                        if (r.ok() && !opts.headless) {
                            clipboard.set_text(txt);
                        }
                        break;
                    }
                    case TcpMsgType::FILE_OFFER: {
                        uint32_t tid = r.read_u32();
                        uint64_t sz = r.read_u64();
                        std::string fname = r.read_str16();
                        std::string dest_dir = (r.remaining() >= 2) ? r.read_str16() : "";
                        if (r.ok()) {
                            rx_meta[tid] = {fname, sz};
                            if (opts.on_file_transfer) {
                                FileTransferEvent ev{};
                                ev.transfer_id = tid;
                                ev.filename = fname;
                                ev.incoming = true;
                                ev.total_bytes = sz;
                                opts.on_file_transfer(ev);
                            }
                            file_rx.on_offer(tid, fname, sz, dest_dir,
                                [this, fname](uint32_t id, uint64_t done, uint64_t total) {
                                    if (opts.on_file_transfer) {
                                        FileTransferEvent ev{};
                                        ev.transfer_id = id;
                                        ev.filename = fname;
                                        ev.incoming = true;
                                        ev.bytes_done = done;
                                        ev.total_bytes = total;
                                        opts.on_file_transfer(ev);
                                    }
                                });
                        }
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
                        bool ok = r.ok() && file_rx.on_done(tid, digest, saved);
                        auto it = rx_meta.find(tid);
                        std::string fname = (it != rx_meta.end()) ? it->second.first : std::filesystem::path(saved).filename().string();
                        uint64_t sz = (it != rx_meta.end()) ? it->second.second : 0;
                        if (it != rx_meta.end()) rx_meta.erase(it);
                        if (opts.on_file_transfer) {
                            FileTransferEvent ev{};
                            ev.transfer_id = tid;
                            ev.filename = fname;
                            ev.full_path = saved;
                            ev.incoming = true;
                            ev.bytes_done = ok ? sz : 0;
                            ev.total_bytes = sz;
                            ev.completed = ok;
                            ev.failed = !ok;
                            opts.on_file_transfer(ev);
                        }
                        if (ok) {
                            set_status("Saved: " + std::filesystem::path(saved).filename().string());
                        }
                        break;
                    }
                    case TcpMsgType::FILE_ACK: {
                        (void)r.read_u32();
                        uint8_t ok = r.read_u8();
                        std::string p = r.read_str16();
                        if (r.ok() && ok) {
                            set_status("Uploaded -> " + p);
                        }
                        break;
                    }
                    case TcpMsgType::DISCONNECT:
                        running = false;
                        dec_cv.notify_all();
                        tx_cv.notify_all();
                        request_render();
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
                        if (r.ok()) set_status(summary);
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
                            set_status("Device paired for PIN-free login");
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

        int exit_code = 0;
        if (opts.headless) {
            auto t0 = std::chrono::steady_clock::now();
            uint64_t target = (opts.benchmark_frames > 0) ? static_cast<uint64_t>(opts.benchmark_frames) : 60;
            while (running.load()) {
                uint64_t done = 0;
                {
                    std::lock_guard<std::mutex> lk(frame_mu);
                    done = decoded_frames;
                }
                if (done >= target) break;
                if (std::chrono::steady_clock::now() - t0 > std::chrono::seconds(10)) {
                    closed_error = "Benchmark timeout waiting for frames";
                    std::cerr << closed_error << "\n";
                    exit_code = 1;
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            if (exit_code == 0) {
                double secs = std::max(0.001, std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count());
                uint64_t frames = 0;
                uint32_t rtt = 0, enc_us = 0;
                {
                    std::lock_guard<std::mutex> lk(frame_mu);
                    frames = decoded_frames;
                }
                {
                    std::lock_guard<std::mutex> lk(stats_mu);
                    rtt = rtt_us;
                    enc_us = host_encode_us;
                }
                std::cout << "[Benchmark] Decoded " << frames << " frames in " << secs
                          << "s (" << (frames / secs) << " FPS) | HostEnc=" << (enc_us / 1000.0)
                          << "ms | RTT=" << (rtt / 1000.0) << "ms" << std::endl;
            }
        } else {
            // Strict input-first GUI loop: never starve QS_INPUT with posted frame messages
            render_frame();
            while (running.load()) {
                MSG msg{};
                while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                    if (msg.message == WM_QUIT) {
                        running = false;
                        break;
                    }
                    TranslateMessage(&msg);
                    DispatchMessageW(&msg);
                }
                if (!running.load()) break;

                if (needs_render.exchange(false, std::memory_order_acq_rel)) {
                    render_frame();
                }

                HANDLE handles[1] = {frame_event};
                DWORD wr = MsgWaitForMultipleObjects(1, handles, FALSE, 250, QS_ALLINPUT);
                if (wr == WAIT_TIMEOUT) {
                    needs_render.store(true, std::memory_order_release);
                }
            }
            if (hwnd) {
                DestroyWindow(hwnd);
                MSG msg{};
                while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                    TranslateMessage(&msg);
                    DispatchMessageW(&msg);
                }
            }
        }

        // Teardown
        running = false;
        set_immersive_mode(false, false);
        tx_cv.notify_all();
        dec_cv.notify_all();
        if (frame_event) SetEvent(frame_event);
        join_uploads();
        if (!opts.headless) {
            clipboard.stop();
            gamepad_client.stop();
        }
        if (tx_thread.joinable()) tx_thread.join();
        tcp_ch.send_msg(TcpMsgType::DISCONNECT);
        tcp_ch.close();
        udp_sock.close();
        if (udp_thread.joinable()) udp_thread.join();
        if (decode_thread.joinable()) decode_thread.join();
        if (tcp_thread.joinable()) tcp_thread.join();
        if (frame_event) {
            CloseHandle(frame_event);
            frame_event = nullptr;
        }

        // Release D3D11 / D2D1 COM objects on the thread that created them
        cursor_bitmap.Reset();
        app_icon_bitmap.Reset();
        app_icon_tried = false;
        reset_hud_brushes();
        toast_font.Reset();
        hud_btn_font.Reset();
        hud_font.Reset();
        dwrite_factory.Reset();
        if (d2d_ctx) d2d_ctx->SetTarget(nullptr);
        d2d_target_bitmap.Reset();
        d2d_ctx.Reset();
        d2d_device.Reset();
        d2d_factory.Reset();
        srv_v.Reset(); tex_v.Reset();
        srv_u.Reset(); tex_u.Reset();
        srv_uv.Reset(); tex_uv.Reset();
        srv_y.Reset(); tex_y.Reset();
        rast_state.Reset();
        sampler.Reset();
        mode_cb.Reset();
        ps.Reset();
        vs.Reset();
        rtv.Reset();
        swap_chain.Reset();
        d3d_ctx.Reset();
        d3d_dev.Reset();

        if (com_init) CoUninitialize();
        notify_closed();
        return exit_code;
    }
};

WinD3D11ClientSession::WinD3D11ClientSession(WinClientConnectOptions opts)
    : impl_(std::make_unique<Impl>(std::move(opts))) {}

WinD3D11ClientSession::~WinD3D11ClientSession() {
    stop();
}

bool WinD3D11ClientSession::start_async() {
    if (running_.exchange(true)) return false;
    worker_ = std::thread([this]() {
        impl_->run();
        running_ = false;
    });
    return true;
}

int WinD3D11ClientSession::run_blocking() {
    running_ = true;
    int rc = impl_->run();
    running_ = false;
    return rc;
}

void WinD3D11ClientSession::stop() {
    impl_->stop_requested = true;
    impl_->running = false;
    impl_->tx_cv.notify_all();
    impl_->dec_cv.notify_all();
    HWND w = impl_->atomic_hwnd.load(std::memory_order_acquire);
    if (w) {
        PostMessageW(w, WM_CLOSE, 0, 0);
    }
    impl_->request_render();
    if (worker_.joinable()) {
        worker_.join();
    }
    running_ = false;
}

bool WinD3D11ClientSession::send_file(const std::string& local_path) {
    if (!running_.load() || !impl_->running.load()) return false;
    impl_->queue_send_file(local_path);
    return true;
}

void WinD3D11ClientSession::focus_window() {
    HWND w = impl_->atomic_hwnd.load(std::memory_order_acquire);
    if (w) {
        ShowWindow(w, SW_RESTORE);
        SetForegroundWindow(w);
    }
}

std::string WinD3D11ClientSession::remote_host_id() const {
    std::lock_guard<std::mutex> lk(impl_->id_mu);
    return impl_->peer_host_id;
}

std::string WinD3D11ClientSession::remote_host_name() const {
    std::lock_guard<std::mutex> lk(impl_->id_mu);
    return impl_->peer_host_name;
}

int run_win_d3d11_client(const WinClientConnectOptions& opts) {
    WinD3D11ClientSession session(opts);
    return session.run_blocking();
}

} // namespace novadesk
