#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "../../core/discovery.hpp"
#include "../../core/host_engine.hpp"
#include "../../core/net_socket.hpp"
#include "../../core/relay.hpp"
#include "../../core/session.hpp"
#include "../../core/trust_store.hpp"
#include "../common/opus_codec.hpp"
#include "resource.h"
#include "win_clipboard.hpp"
#include "win_d3d11_client.hpp"
#include "win_dxgi_capture.hpp"
#include "win_gamepad_host.hpp"
#include "win_input.hpp"
#include "win_mf_encoder.hpp"
#include "win_wasapi_audio.hpp"

#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <commdlg.h>
#include <d2d1_1.h>
#include <dwmapi.h>
#include <dwrite.h>
#include <objbase.h>
#include <shellapi.h>
#include <wincodec.h>
#include <wrl/client.h>

#include "win_style.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwctype>
#include <deque>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace {

using Microsoft::WRL::ComPtr;
namespace win_style = novadesk::win_style;

// Custom Win32 messages & timer IDs
constexpr UINT kMsgTrayIcon = WM_APP + 200;
constexpr UINT kMsgUiWakeup = WM_APP + 201;
constexpr UINT_PTR kRefreshTimerId = 1;
constexpr UINT_PTR kCaretTimerId = 2;

constexpr UINT kTrayCmdShow = 1001;
constexpr UINT kTrayCmdExit = 1002;

enum class TextFieldId : int {
    None = 0,
    Search,
    QcHost,
    QcPort,
    QcPin,
    ModalPin,
    RelayHost,
    RelayPort,
    RelayPin,
    Count
};

constexpr DWORD kDwmUseImmersiveDarkMode = 20;

// Layout constants (in DIPs)
constexpr float kTopBarH = 64.0f;
constexpr float kHostSplitW = 410.0f;
constexpr float kDrawerW = 280.0f;
constexpr float kBottomBarH = 32.0f;

// Midnight palette
inline D2D1_COLOR_F col(uint32_t rgb, float a = 1.0f) {
    return D2D1::ColorF(rgb, a);
}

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

std::string format_bytes(uint64_t b) {
    char buf[64]{};
    if (b < 1024ULL) {
        std::snprintf(buf, sizeof(buf), "%llu B", static_cast<unsigned long long>(b));
    } else if (b < 1024ULL * 1024ULL) {
        std::snprintf(buf, sizeof(buf), "%.1f KB", static_cast<double>(b) / 1024.0);
    } else if (b < 1024ULL * 1024ULL * 1024ULL) {
        std::snprintf(buf, sizeof(buf), "%.1f MB", static_cast<double>(b) / (1024.0 * 1024.0));
    } else {
        std::snprintf(buf, sizeof(buf), "%.2f GB", static_cast<double>(b) / (1024.0 * 1024.0 * 1024.0));
    }
    return buf;
}

std::wstring get_exe_dir() {
    wchar_t path[MAX_PATH * 2]{};
    DWORD len = GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path)));
    if (len == 0) return L".";
    std::filesystem::path p(std::wstring(path, len));
    return p.parent_path().wstring();
}

std::wstring resolve_asset_path(const std::wstring& rel) {
    std::filesystem::path base(get_exe_dir());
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

std::wstring resolve_bundled_driver_path(const wchar_t* pattern) {
    if (!pattern || !*pattern) return {};
    std::filesystem::path base(get_exe_dir());
    const std::filesystem::path dirs[] = {
        base / L"drivers",
        base.parent_path() / L"drivers",
    };
    for (const auto& dir : dirs) {
        std::filesystem::path mask = dir / pattern;
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileW(mask.c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            std::wstring found;
            do {
                if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
                    found = (dir / fd.cFileName).wstring();
                    break;
                }
            } while (FindNextFileW(h, &fd));
            FindClose(h);
            if (!found.empty()) return found;
        }
    }
    return {};
}

std::string lower_ascii(std::string s) {
    for (char& ch : s) {
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch - 'A' + 'a');
    }
    return s;
}

std::wstring os_key_from_name(const std::string& os_name) {
    std::string lo = lower_ascii(os_name);
    if (lo.find("win") != std::string::npos) return L"windows";
    if (lo.find("mac") != std::string::npos || lo.find("darwin") != std::string::npos) return L"macos";
    if (lo.find("linux") != std::string::npos || lo.find("ubuntu") != std::string::npos ||
        lo.find("arch") != std::string::npos || lo.find("debian") != std::string::npos ||
        lo.find("fedora") != std::string::npos) {
        return L"linux";
    }
    return L"generic";
}

bool query_autostart_enabled() {
    HKEY hkey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
                      L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
                      0, KEY_READ, &hkey) != ERROR_SUCCESS) {
        return false;
    }
    DWORD type = 0;
    DWORD size = 0;
    LSTATUS st = RegQueryValueExW(hkey, L"RaguDesk", nullptr, &type, nullptr, &size);
    RegCloseKey(hkey);
    return (st == ERROR_SUCCESS && size > 0);
}

bool set_autostart_enabled(bool enable) {
    HKEY hkey = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER,
                        L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
                        0, nullptr, 0, KEY_SET_VALUE, nullptr, &hkey, nullptr) != ERROR_SUCCESS) {
        return false;
    }
    LSTATUS st = ERROR_SUCCESS;
    if (enable) {
        wchar_t exe_path[MAX_PATH * 2]{};
        DWORD len = GetModuleFileNameW(nullptr, exe_path, static_cast<DWORD>(std::size(exe_path)));
        std::wstring cmd = L"\"" + std::wstring(exe_path, len) + L"\" --minimized";
        st = RegSetValueExW(hkey, L"RaguDesk", 0, REG_SZ,
                            reinterpret_cast<const BYTE*>(cmd.c_str()),
                            static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t)));
    } else {
        st = RegDeleteValueW(hkey, L"RaguDesk");
        if (st == ERROR_FILE_NOT_FOUND) st = ERROR_SUCCESS;
    }
    RegCloseKey(hkey);
    return st == ERROR_SUCCESS;
}

void open_url_in_browser(const wchar_t* url) {
    ShellExecuteW(nullptr, L"open", url, nullptr, nullptr, SW_SHOWNORMAL);
}

void copy_text_to_clipboard(HWND hwnd, const std::string& text) {
    std::wstring w = utf8_to_wide(text);
    if (!OpenClipboard(hwnd)) return;
    EmptyClipboard();
    size_t bytes = (w.size() + 1) * sizeof(wchar_t);
    HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (hg) {
        void* p = GlobalLock(hg);
        if (p) {
            std::memcpy(p, w.c_str(), bytes);
            GlobalUnlock(hg);
            SetClipboardData(CF_UNICODETEXT, hg);
        } else {
            GlobalFree(hg);
        }
    }
    CloseClipboard();
}

std::wstring read_text_from_clipboard(HWND hwnd) {
    if (!OpenClipboard(hwnd)) return {};
    std::wstring out;
    HANDLE h = GetClipboardData(CF_UNICODETEXT);
    if (h) {
        const auto* p = static_cast<const wchar_t*>(GlobalLock(h));
        if (p) {
            out = p;
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
    return out;
}

enum class NavPage {
    Devices = 0,
    Host = 1,
    Relay = 2,
    Transfers = 3,
    Settings = 4,
};

enum class DeviceFilter {
    All = 0,
    Online = 1,
    Lan = 2,
    Remote = 3,
};

struct DeviceCardModel {
    std::string host_id;
    std::string hostname;
    std::string os_name;
    std::string ip;
    uint16_t port = novadesk::kControlPort;
    std::string encoder;
    uint16_t width = 0;
    uint16_t height = 0;
    double rtt_ms = 0.0;
    std::vector<double> rtt_history;
    std::string mac_address;
    std::string token;
    std::string route_mode = "lan";
    bool online = false;
    bool saved = false;
};

struct UiTransferItem {
    uint32_t id = 0;
    std::string filename;
    std::string full_path;
    bool incoming = true;
    uint64_t bytes_done = 0;
    uint64_t total_bytes = 0;
    bool completed = false;
    bool failed = false;
};

enum class ActionId {
    None = 0,
    NavDevices,
    NavHost,
    NavRelay,
    NavTransfers,
    NavSettings,
    ToggleDrawer,
    ApplyPreset,
    ScanLan,
    TopQuit,
    FilterAll,
    FilterOnline,
    FilterLan,
    FilterRemote,
    QuickConnectGo,
    CardConnect,
    CardFiles,
    CardWake,
    CardRemove,
    PinModalConnect,
    PinModalCancel,
    HostToggleStart,
    HostCopyPin,
    HostRegenPin,
    HostRevokeAll,
    HostDownloadUsbip,
    HostDownloadVigem,
    RelayCopyId,
    RelayConnect,
    RelayToggleUsbip,
    DrawerCopyId,
    DrawerDropClick,
    TransferOpen,
    TransfersOpenDir,
    TransfersSendFile,
    SetFps30,
    SetFps60,
    SetFps120,
    SetBitrate8,
    SetBitrate15,
    SetBitrate35,
    SetBitrate60,
    SetCodecH264,
    SetCodecHevc,
    ToggleAudio,
    ToggleEncrypt,
    ToggleImmersive,
    ToggleAutostart,
    FocusField,
};

struct ProfileTile {
    const wchar_t* title;
    novadesk::StreamPreset preset;
};

// The Windows viewer negotiates an NV12 surface and an SDR swap chain.
// Use the shared rates, control modes and FEC, without asking for PQ or 4:4:4.
constexpr ProfileTile kProfiles[] = {
    {L"Gaming 120", novadesk::StreamPreset::GAMING_ULL},
    {L"Desktop", novadesk::StreamPreset::DESKTOP_444},
    {L"4K SDR", novadesk::StreamPreset::CINEMA_4K_HDR},
    {L"WAN Saver", novadesk::StreamPreset::WAN_SAVER},
};

novadesk::StreamConfig windows_profile(novadesk::StreamPreset preset) {
    novadesk::StreamConfig config;
    novadesk::apply_stream_preset(config, preset);
    // Preserve the Windows GUI's default codec for all four profiles.
    if (preset != novadesk::StreamPreset::CUSTOM) config.video_codec = novadesk::VideoCodec::HEVC;
    config.chroma = novadesk::ChromaFormat::YUV420;
    config.color_depth = novadesk::ColorDepth::BIT8_SDR;
    return config;
}

std::wstring profile_summary(const novadesk::StreamConfig& config) {
    return std::to_wstring(config.target_fps) + L" FPS \u00B7 " +
           std::to_wstring(config.bitrate_kbps / 1000) + L" Mbps";
}

struct HitTarget {
    D2D1_RECT_F rect{};
    ActionId action = ActionId::None;
    int index = -1;
};

struct AppState {
    HWND hwnd = nullptr;
    HINSTANCE hinst = nullptr;
    float dpi = 96.0f;
    float scale = 1.0f;
    float win_dip_w = 1320.0f;
    float win_dip_h = 780.0f;

    // Navigation & filters
    NavPage page = NavPage::Devices;
    DeviceFilter filter = DeviceFilter::All;
    bool drawer_open = false;
    novadesk::StreamPreset active_hub_preset = novadesk::StreamPreset::CUSTOM;
    std::string search_query;
    float center_scroll_y = 0.0f;
    float center_content_h = 600.0f;
    std::deque<double> host_enc_history;

    // PIN modal state
    bool pin_modal_open = false;
    DeviceCardModel pin_modal_target{};
    std::string pin_modal_error;

    // Settings
    uint16_t pref_fps = 60;
    uint32_t pref_bitrate_kbps = 15000;
    novadesk::VideoCodec pref_codec = novadesk::VideoCodec::H264;
    bool pref_audio = true;
    bool pref_encrypt = true;
    bool pref_immersive = false;
    bool pref_autostart = false;

    // Backend instances
    novadesk::DiscoveryScanner scanner;
    std::mutex hosts_mu;
    std::vector<novadesk::DiscoveredHost> discovered_hosts;

    std::unique_ptr<novadesk::HostEngine> host_engine;
    std::string host_pin;
    std::string local_rid;
    novadesk::WinGamepadDriverStatus drv_status{};
    std::wstring bundled_usbip_installer;
    std::wstring bundled_vigem_installer;
    std::chrono::steady_clock::time_point last_drv_query_ts{};
    std::atomic<bool> ui_wakeup_pending{false};

    std::unique_ptr<novadesk::WinD3D11ClientSession> active_client;
    std::string pending_send_file;

    // Transfers & status
    std::mutex tx_mu;
    std::vector<UiTransferItem> transfers;
    std::mutex status_mu;
    std::string bottom_status = "Ready";
    std::chrono::steady_clock::time_point copy_feedback_ts{};
    std::mutex send_threads_mu;
    std::vector<std::thread> send_threads;

    // USB/IP Relay tunnel state
    bool relay_usbip_listening = false;
    uint16_t relay_usbip_port = 0;

    // Pure Direct2D text fields
    std::array<std::wstring, static_cast<size_t>(TextFieldId::Count)> field_text{};
    TextFieldId focused_field = TextFieldId::None;
    size_t caret_pos = 0;
    bool select_all = false;
    bool caret_visible = true;

    // Tray icon
    NOTIFYICONDATAW nid{};
    bool tray_added = false;
    bool exiting = false;

    // Direct2D / DirectWrite / WIC
    ComPtr<ID2D1Factory1> d2d_factory;
    ComPtr<ID2D1HwndRenderTarget> rt;
    ComPtr<IDWriteFactory> dwrite;
    ComPtr<IWICImagingFactory> wic;

    ComPtr<IDWriteTextFormat> fmt_title;
    ComPtr<IDWriteTextFormat> fmt_empty_title;
    ComPtr<IDWriteTextFormat> fmt_empty_hint;
    ComPtr<IDWriteTextFormat> fmt_card_title;
    ComPtr<IDWriteTextFormat> fmt_body;
    ComPtr<IDWriteTextFormat> fmt_small;
    ComPtr<IDWriteTextFormat> fmt_mono;
    ComPtr<IDWriteTextFormat> fmt_pin;
    ComPtr<IDWriteTextFormat> fmt_modal_pin;
    ComPtr<IDWriteTextFormat> fmt_btn;
    ComPtr<IDWriteTextFormat> fmt_kicker;

    std::unordered_map<std::wstring, ComPtr<ID2D1Bitmap>> bmp_cache;
    std::vector<DeviceCardModel> visible_cards;
    std::vector<HitTarget> hits;
    int hovered_hit = -1;
    D2D1_RECT_F drop_zone_rect{};
};

void post_ui_wakeup(AppState* st) {
    if (st && st->hwnd && !st->ui_wakeup_pending.exchange(true, std::memory_order_acq_rel)) {
        PostMessageW(st->hwnd, kMsgUiWakeup, 0, 0);
    }
}

void set_bottom_status(AppState* st, const std::string& msg) {
    if (!st) return;
    {
        std::lock_guard<std::mutex> lk(st->status_mu);
        st->bottom_status = msg;
    }
    post_ui_wakeup(st);
}

std::string get_bottom_status(AppState* st) {
    if (!st) return {};
    std::lock_guard<std::mutex> lk(st->status_mu);
    return st->bottom_status;
}

void draw_text_w(AppState* st, const wchar_t* txt, IDWriteTextFormat* fmt,
                 const D2D1_RECT_F& r, ID2D1Brush* br) {
    if (!st || !st->rt || !txt || !fmt || !br) return;
    st->rt->DrawTextW(txt, static_cast<UINT32>(std::wcslen(txt)), fmt, r, br);
}

void draw_text_w(AppState* st, const std::wstring& txt, IDWriteTextFormat* fmt,
                 const D2D1_RECT_F& r, ID2D1Brush* br) {
    if (!st || !st->rt || !fmt || !br) return;
    st->rt->DrawTextW(txt.c_str(), static_cast<UINT32>(txt.size()), fmt, r, br);
}

void record_transfer_event(AppState* st, const novadesk::FileTransferEvent& ev) {
    {
        std::lock_guard<std::mutex> lk(st->tx_mu);
        bool found = false;
        for (auto& item : st->transfers) {
            if (item.id == ev.transfer_id && item.incoming == ev.incoming) {
                if (!ev.filename.empty()) item.filename = ev.filename;
                if (!ev.full_path.empty()) item.full_path = ev.full_path;
                item.bytes_done = ev.bytes_done;
                if (ev.total_bytes > 0) item.total_bytes = ev.total_bytes;
                item.completed = ev.completed;
                item.failed = ev.failed;
                found = true;
                break;
            }
        }
        if (!found) {
            UiTransferItem item;
            item.id = ev.transfer_id;
            item.filename = ev.filename;
            item.full_path = ev.full_path;
            item.incoming = ev.incoming;
            item.bytes_done = ev.bytes_done;
            item.total_bytes = ev.total_bytes;
            item.completed = ev.completed;
            item.failed = ev.failed;
            st->transfers.insert(st->transfers.begin(), std::move(item));
            if (st->transfers.size() > 32) {
                st->transfers.resize(32);
            }
        }
    }
    post_ui_wakeup(st);
}

ComPtr<ID2D1Bitmap> load_bitmap_cached(AppState* st, const std::wstring& path) {
    if (!st || !st->rt || !st->wic || path.empty()) return nullptr;
    auto it = st->bmp_cache.find(path);
    if (it != st->bmp_cache.end()) {
        return it->second;
    }

    ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(st->wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
                                                  WICDecodeMetadataCacheOnDemand, &decoder))) {
        st->bmp_cache[path] = nullptr;
        return nullptr;
    }
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, &frame))) {
        st->bmp_cache[path] = nullptr;
        return nullptr;
    }
    ComPtr<IWICFormatConverter> conv;
    if (FAILED(st->wic->CreateFormatConverter(&conv))) {
        st->bmp_cache[path] = nullptr;
        return nullptr;
    }
    if (FAILED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA,
                                WICBitmapDitherTypeNone, nullptr, 0.0,
                                WICBitmapPaletteTypeMedianCut))) {
        st->bmp_cache[path] = nullptr;
        return nullptr;
    }
    ComPtr<ID2D1Bitmap> bmp;
    if (FAILED(st->rt->CreateBitmapFromWicBitmap(conv.Get(), nullptr, &bmp))) {
        st->bmp_cache[path] = nullptr;
        return nullptr;
    }
    st->bmp_cache[path] = bmp;
    return bmp;
}

void rebuild_device_cards(AppState* st) {
    std::string self_id = novadesk::load_or_create_host_id();
    std::string self_rid = st->local_rid;
    std::vector<novadesk::DiscoveredHost> disc;
    {
        std::lock_guard<std::mutex> lk(st->hosts_mu);
        disc = st->discovered_hosts;
    }
    auto saved = novadesk::list_saved_devices();

    std::unordered_map<std::string, DeviceCardModel> by_key;
    std::vector<std::string> order;

    auto key_for = [](const std::string& hid, const std::string& ip) {
        return !hid.empty() ? ("id:" + hid) : ("ip:" + ip);
    };

    for (const auto& s : saved) {
        if (!s.host_id.empty() && (s.host_id == self_id || s.host_id == self_rid)) continue;
        std::string k = key_for(s.host_id, s.ip);
        DeviceCardModel m;
        m.host_id = s.host_id;
        m.hostname = s.hostname.empty() ? s.ip : s.hostname;
        m.os_name = s.os_name;
        m.ip = s.ip;
        m.port = s.port;
        m.encoder = s.encoder;
        m.width = s.width;
        m.height = s.height;
        m.mac_address = s.mac_address;
        m.token = s.token;
        m.route_mode = s.route_mode.empty() ? "lan" : s.route_mode;
        m.online = false;
        m.saved = true;
        by_key[k] = std::move(m);
        order.push_back(k);
    }

    for (const auto& d : disc) {
        if (!d.host_id.empty() && (d.host_id == self_id || d.host_id == self_rid)) continue;
        std::string k = key_for(d.host_id, d.ip);
        auto it = by_key.find(k);
        if (it == by_key.end()) {
            // Also check IP match in case saved entry lacked host_id
            std::string ip_k = "ip:" + d.ip;
            auto it2 = by_key.find(ip_k);
            if (it2 != by_key.end()) {
                it = it2;
            }
        }
        if (it == by_key.end()) {
            DeviceCardModel m;
            m.host_id = d.host_id;
            m.hostname = d.hostname.empty() ? d.ip : d.hostname;
            m.os_name = d.os_name;
            m.ip = d.ip;
            m.port = d.tcp_port;
            m.encoder = d.encoder;
            m.width = d.width;
            m.height = d.height;
            m.rtt_ms = d.rtt_ms;
            m.rtt_history = d.rtt_history;
            m.mac_address = d.mac_address;
            m.route_mode = "lan";
            m.online = true;
            by_key[k] = std::move(m);
            order.push_back(k);
        } else {
            auto& m = it->second;
            if (!d.host_id.empty()) m.host_id = d.host_id;
            if (!d.hostname.empty()) m.hostname = d.hostname;
            if (!d.os_name.empty()) m.os_name = d.os_name;
            m.ip = d.ip;
            m.port = d.tcp_port;
            m.encoder = d.encoder;
            m.width = d.width;
            m.height = d.height;
            m.rtt_ms = d.rtt_ms;
            m.rtt_history = d.rtt_history;
            if (!d.mac_address.empty()) m.mac_address = d.mac_address;
            m.online = true;
        }
    }

    std::string q = lower_ascii(st->search_query);
    st->visible_cards.clear();
    for (const auto& k : order) {
        const auto& m = by_key[k];
        if (st->filter == DeviceFilter::Online && !m.online) continue;
        if (st->filter == DeviceFilter::Lan && m.route_mode == "remote") continue;
        if (st->filter == DeviceFilter::Remote && m.route_mode != "remote") continue;
        if (!q.empty()) {
            std::string hay = lower_ascii(m.hostname + " " + m.ip + " " + m.os_name + " " + m.host_id);
            if (hay.find(q) == std::string::npos) continue;
        }
        st->visible_cards.push_back(m);
    }
    std::stable_sort(st->visible_cards.begin(), st->visible_cards.end(),
                     [](const DeviceCardModel& a, const DeviceCardModel& b) {
                         return a.online > b.online;
                     });
}

void start_client_connection(AppState* st, const std::string& host, uint16_t port,
                             const std::string& pin, const std::string& token,
                             const std::string& host_id, const std::string& host_name,
                             const std::string& send_file_path = "",
                             const std::string& relay_spec = "",
                             const std::string& remote_id = "") {
    if (!st || (host.empty() && remote_id.empty())) return;
    if (st->active_client && st->active_client->is_running()) {
        st->active_client->stop();
        st->active_client.reset();
    }

    novadesk::WinClientConnectOptions opts;
    opts.host = host;
    opts.port = port ? port : novadesk::kControlPort;
    opts.pin = pin;
    opts.trusted_token = token;
    opts.host_id = host_id;
    opts.host_name = host_name;
    opts.encrypt = st->pref_encrypt;
    opts.request_pair = true;
    opts.immersive_mode = st->pref_immersive;
    opts.send_file_path = send_file_path;
    opts.stream = windows_profile(st->active_hub_preset);
    opts.stream.target_fps = st->pref_fps;
    opts.stream.bitrate_kbps = st->pref_bitrate_kbps;
    opts.stream.video_codec = st->pref_codec;
    opts.stream.audio_codec = novadesk::OpusAudioEncoder::is_compiled()
                                  ? novadesk::AudioCodec::OPUS
                                  : novadesk::AudioCodec::IMA_ADPCM;
    opts.stream.audio_enabled = st->pref_audio ? 1 : 0;
    opts.stream.virtual_display_mode = 0;
    if (!relay_spec.empty() && !remote_id.empty()) {
        novadesk::parse_host_port(relay_spec, novadesk::kRelayTcpPort,
                                  opts.relay_server, opts.relay_port);
        opts.remote_id = remote_id;
    }

    opts.on_status = [st](const std::string& msg) {
        set_bottom_status(st, msg);
    };
    opts.on_file_transfer = [st](const novadesk::FileTransferEvent& ev) {
        record_transfer_event(st, ev);
    };
    opts.on_closed = [st](const std::string& err) {
        set_bottom_status(st, err.empty() ? "Session disconnected" : err);
    };

    set_bottom_status(st, !opts.remote_id.empty()
                              ? ("Connecting via WAN relay to " + opts.remote_id + "...")
                              : ("Connecting to " + host + ":" + std::to_string(opts.port) + "..."));
    st->active_client = std::make_unique<novadesk::WinD3D11ClientSession>(std::move(opts));
    st->active_client->start_async();
    InvalidateRect(st->hwnd, nullptr, FALSE);
}

std::string get_field_utf8(const AppState* st, TextFieldId id);

void start_or_stop_host(AppState* st) {
    if (!st) return;
    if (st->host_engine && st->host_engine->is_running()) {
        st->host_engine->stop();
        st->host_engine.reset();
        st->relay_usbip_listening = false;
        st->relay_usbip_port = 0;
        set_bottom_status(st, "Host stopped");
        return;
    }

    auto cap = std::make_unique<novadesk::WinDxgiCapture>();
    auto enc = std::make_unique<novadesk::WinMfEncoder>();
    auto inp = std::make_unique<novadesk::WinInputInjector>();
    auto aud = std::make_unique<novadesk::WinWasapiCapture>();
    auto clip = std::make_unique<novadesk::WinClipboard>();

    auto engine = std::make_unique<novadesk::HostEngine>(
        std::move(cap), std::move(enc), std::move(inp), std::move(aud), std::move(clip));
    engine->set_audio_encoder(std::make_unique<novadesk::OpusAudioEncoder>());

    auto gamepad = std::make_unique<novadesk::WinGamepadHost>();
    gamepad->set_log_callback([st](const std::string& m) {
        set_bottom_status(st, m);
    });
    engine->set_gamepad_host(std::move(gamepad));

    engine->on_log = [st](const std::string& m) {
        set_bottom_status(st, m);
    };
    engine->on_file_transfer = [st](const novadesk::FileTransferEvent& ev) {
        record_transfer_event(st, ev);
    };

    novadesk::HostOptions hopts;
    hopts.os_name = "windows";
    hopts.pin = st->host_pin;
    hopts.default_fps = st->pref_fps;
    hopts.default_bitrate_kbps = st->pref_bitrate_kbps;
    hopts.default_codec = st->pref_codec;
    hopts.enable_audio = st->pref_audio;
    hopts.encrypt = st->pref_encrypt;
    hopts.virtual_display_mode = 0;
    {
        std::string rspec = get_field_utf8(st, TextFieldId::RelayHost);
        if (!rspec.empty() && rspec.find('/') == std::string::npos) {
            std::string lo = lower_ascii(rspec);
            if (lo.rfind("rd-", 0) != 0) {
                novadesk::parse_host_port(rspec, novadesk::kRelayTcpPort,
                                          hopts.relay_server, hopts.relay_port);
            }
        }
    }

    if (engine->start(hopts)) {
        st->host_pin = engine->pin();
        st->host_engine = std::move(engine);
        set_bottom_status(st, "Host active on port " + std::to_string(hopts.tcp_port));
    } else {
        set_bottom_status(st, "Failed to start HostEngine");
    }
}

std::string browse_open_file(HWND owner) {
    wchar_t buf[4096]{};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = owner;
    ofn.lpstrFilter = L"All Files\0*.*\0";
    ofn.lpstrFile = buf;
    ofn.nMaxFile = static_cast<DWORD>(std::size(buf));
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    ofn.lpstrTitle = L"Select File to Send";
    if (GetOpenFileNameW(&ofn)) {
        return wide_to_utf8(buf);
    }
    return {};
}

void send_file_to_active_peer(AppState* st, const std::string& path) {
    if (!st || path.empty()) return;
    if (st->active_client && st->active_client->is_running()) {
        st->active_client->send_file(path);
        set_bottom_status(st, "Sending file via client session...");
    } else if (st->host_engine && st->host_engine->is_running() && st->host_engine->stats().client_connected) {
        std::lock_guard<std::mutex> lk(st->send_threads_mu);
        st->send_threads.emplace_back([st, path]() {
            bool ok = st->host_engine && st->host_engine->send_file_to_client(path);
            set_bottom_status(st, ok ? "Sent file to connected client" : "Failed to send file");
        });
    } else {
        set_bottom_status(st, "Connect to a device or host session first to send files");
    }
}

std::string get_field_utf8(const AppState* st, TextFieldId id) {
    if (!st) return {};
    size_t idx = static_cast<size_t>(id);
    if (idx == 0 || idx >= st->field_text.size()) return {};
    return wide_to_utf8(st->field_text[idx]);
}

bool is_digit_only_field(TextFieldId id) {
    return id == TextFieldId::QcPort || id == TextFieldId::RelayPort;
}

bool is_pin_field(TextFieldId id) {
    return id == TextFieldId::ModalPin || id == TextFieldId::QcPin || id == TextFieldId::RelayPin;
}

size_t max_len_for_field(TextFieldId id) {
    if (is_digit_only_field(id)) return 5;
    if (is_pin_field(id)) return 32;
    return 128;
}

void sync_field_side_effects(AppState* st, TextFieldId id) {
    if (!st) return;
    if (id == TextFieldId::Search) {
        st->search_query = wide_to_utf8(st->field_text[static_cast<size_t>(TextFieldId::Search)]);
        st->center_scroll_y = 0.0f;
    } else if (id == TextFieldId::ModalPin) {
        st->pin_modal_error.clear();
    }
}

void focus_text_field(AppState* st, TextFieldId id) {
    if (!st) return;
    st->focused_field = id;
    size_t idx = static_cast<size_t>(id);
    st->caret_pos = (idx > 0 && idx < st->field_text.size()) ? st->field_text[idx].size() : 0;
    st->select_all = false;
    st->caret_visible = true;
}

bool ensure_d2d_resources(AppState* st) {
    if (!st->d2d_factory) {
        D2D1_FACTORY_OPTIONS fopt{};
        if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, __uuidof(ID2D1Factory1),
                                     &fopt, reinterpret_cast<void**>(st->d2d_factory.GetAddressOf())))) {
            return false;
        }
    }
    if (!st->dwrite) {
        if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                       reinterpret_cast<IUnknown**>(st->dwrite.GetAddressOf())))) {
            return false;
        }
        auto mk_fmt = [&](const wchar_t* face, DWRITE_FONT_WEIGHT w, float sz,
                          DWRITE_TEXT_ALIGNMENT ha, DWRITE_PARAGRAPH_ALIGNMENT va,
                          ComPtr<IDWriteTextFormat>& out) {
            st->dwrite->CreateTextFormat(face, nullptr, w, DWRITE_FONT_STYLE_NORMAL,
                                         DWRITE_FONT_STRETCH_NORMAL, sz, L"en-US", &out);
            if (out) {
                out->SetTextAlignment(ha);
                out->SetParagraphAlignment(va);
                DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
                ComPtr<IDWriteInlineObject> ell;
                st->dwrite->CreateEllipsisTrimmingSign(out.Get(), &ell);
                out->SetTrimming(&trim, ell.Get());
            }
        };
        mk_fmt(L"Segoe UI", DWRITE_FONT_WEIGHT_SEMI_BOLD, 18.0f, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, st->fmt_empty_title);
        mk_fmt(L"Segoe UI", DWRITE_FONT_WEIGHT_NORMAL, 13.5f, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, st->fmt_empty_hint);
        mk_fmt(L"Segoe UI", DWRITE_FONT_WEIGHT_SEMI_BOLD, 22.0f, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, st->fmt_title);
        mk_fmt(L"Segoe UI", DWRITE_FONT_WEIGHT_SEMI_BOLD, 15.0f, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, st->fmt_card_title);
        mk_fmt(L"Segoe UI", DWRITE_FONT_WEIGHT_NORMAL, 13.5f, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, st->fmt_body);
        mk_fmt(L"Segoe UI", DWRITE_FONT_WEIGHT_MEDIUM, 12.0f, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, st->fmt_small);
        mk_fmt(L"Consolas", DWRITE_FONT_WEIGHT_SEMI_BOLD, 11.0f, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, st->fmt_mono);
        mk_fmt(L"Consolas", DWRITE_FONT_WEIGHT_SEMI_BOLD, 23.0f, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, st->fmt_pin);
        mk_fmt(L"Consolas", DWRITE_FONT_WEIGHT_BOLD, 17.0f, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, st->fmt_modal_pin);
        mk_fmt(L"Segoe UI", DWRITE_FONT_WEIGHT_SEMI_BOLD, 13.0f, DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, st->fmt_btn);
        mk_fmt(L"Segoe UI", DWRITE_FONT_WEIGHT_SEMI_BOLD, 11.0f, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_CENTER, st->fmt_kicker);
    }
    if (!st->wic) {
        CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                         IID_PPV_ARGS(&st->wic));
    }
    if (!st->rt) {
        RECT rc{};
        GetClientRect(st->hwnd, &rc);
        D2D1_SIZE_U sz = D2D1::SizeU(
            std::max<UINT32>(1, static_cast<UINT32>(rc.right - rc.left)),
            std::max<UINT32>(1, static_cast<UINT32>(rc.bottom - rc.top)));
        D2D1_RENDER_TARGET_PROPERTIES rtp = D2D1::RenderTargetProperties();
        rtp.dpiX = st->dpi;
        rtp.dpiY = st->dpi;
        D2D1_HWND_RENDER_TARGET_PROPERTIES hrtp = D2D1::HwndRenderTargetProperties(st->hwnd, sz);
        if (FAILED(st->d2d_factory->CreateHwndRenderTarget(rtp, hrtp, &st->rt))) {
            return false;
        }
        st->bmp_cache.clear();
    }
    return true;
}

void draw_button(AppState* st, const D2D1_RECT_F& r, const std::wstring& text,
                 ActionId action, int idx, int style /*0=secondary,1=primary,2=danger,3=selected,4=quiet*/,
                 bool enabled = true) {
    int hit_idx = static_cast<int>(st->hits.size());
    if (enabled && action != ActionId::None) {
        st->hits.push_back({r, action, idx});
    }
    bool hovered = enabled && (st->hovered_hit == hit_idx);

    ComPtr<ID2D1SolidColorBrush> br_fill, br_bdr, br_txt;
    D2D1_COLOR_F fill_c = col(0x1C2C44, enabled ? 1.0f : 0.5f);
    D2D1_COLOR_F bdr_c = col(0xFFFFFF, 0.11f);
    D2D1_COLOR_F txt_c = col(0xDEE9FA, enabled ? 1.0f : 0.45f);

    if (style == 1) {
        fill_c = col(hovered ? 0x7CEEDB : win_style::mint, enabled ? 1.0f : 0.5f);
        bdr_c = col(0x93FFF0, 0.26f);
        txt_c = col(0x071E26);
    } else if (style == 2) {
        fill_c = col(hovered ? 0x6B212A : 0x3D1820, 1.0f);
        bdr_c = col(0xF87171, 0.35f);
        txt_c = col(0xFCA5A5, 1.0f);
    } else if (style == 3) {
        fill_c = col(win_style::mint, hovered ? 0.2f : 0.12f);
        bdr_c = col(win_style::mint, 0.32f);
        txt_c = col(0x74F1DD);
    } else if (style == 4) {
        fill_c = col(0x1C2C44, hovered ? 1.0f : 0.0f);
        bdr_c = col(win_style::line, hovered ? 1.0f : 0.0f);
        txt_c = col(hovered ? win_style::text : 0xAFC1DD);
    } else if (hovered) {
        fill_c = col(0x293D5D, 1.0f);
    }

    st->rt->CreateSolidColorBrush(fill_c, &br_fill);
    st->rt->CreateSolidColorBrush(bdr_c, &br_bdr);
    st->rt->CreateSolidColorBrush(txt_c, &br_txt);

    D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(r, 8.0f, 8.0f);
    st->rt->FillRoundedRectangle(rr, br_fill.Get());
    st->rt->DrawRoundedRectangle(rr, br_bdr.Get(), 1.0f);
    if (st->fmt_btn) {
        st->rt->DrawTextW(text.c_str(), static_cast<UINT32>(text.size()),
                          st->fmt_btn.Get(), r, br_txt.Get());
    }
}

void draw_text_field(AppState* st, TextFieldId id, float x, float y, float w, float h,
                     const wchar_t* placeholder, const wchar_t* label = nullptr,
                     bool large_pin = false) {
    D2D1_RECT_F box = D2D1::RectF(x, y, x + w, y + h);
    int hit_idx = static_cast<int>(st->hits.size());
    st->hits.push_back({box, ActionId::FocusField, static_cast<int>(id)});

    bool focused = (st->focused_field == id);
    bool hovered = (st->hovered_hit == hit_idx);

    ComPtr<ID2D1SolidColorBrush> br_bg, br_bdr, br_lbl, br_txt, br_ph, br_sel, br_caret;
    st->rt->CreateSolidColorBrush(col(win_style::field, 1.0f), &br_bg);
    st->rt->CreateSolidColorBrush(
        focused ? col(win_style::mint, 0.92f) : col(0xFFFFFF, hovered ? 0.24f : 0.14f), &br_bdr);
    st->rt->CreateSolidColorBrush(col(win_style::secondary, 1.0f), &br_lbl);
    st->rt->CreateSolidColorBrush(col(win_style::text, 1.0f), &br_txt);
    st->rt->CreateSolidColorBrush(col(0x899FBC, 1.0f), &br_ph);
    st->rt->CreateSolidColorBrush(col(win_style::mint, 0.28f), &br_sel);
    st->rt->CreateSolidColorBrush(col(win_style::mint, 1.0f), &br_caret);

    if (label && *label && st->fmt_small) {
        st->rt->DrawTextW(label, static_cast<UINT32>(std::wcslen(label)),
                          st->fmt_small.Get(), D2D1::RectF(x, y - 16.0f, x + w, y), br_lbl.Get());
    }

    D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(box, 7.0f, 7.0f);
    st->rt->FillRoundedRectangle(rr, br_bg.Get());
    st->rt->DrawRoundedRectangle(rr, br_bdr.Get(), focused ? 1.5f : 1.0f);

    const std::wstring& val = st->field_text[static_cast<size_t>(id)];
    IDWriteTextFormat* fmt = large_pin ? st->fmt_modal_pin.Get() : st->fmt_body.Get();
    if (!fmt || !st->dwrite) return;

    float pad_l = 10.0f;
    float inner_w = std::max(8.0f, w - pad_l * 2.0f);
    D2D1_RECT_F clip_r = D2D1::RectF(x + pad_l - 2.0f, y + 2.0f, x + w - pad_l + 2.0f, y + h - 2.0f);
    st->rt->PushAxisAlignedClip(clip_r, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

    ComPtr<IDWriteTextLayout> layout;
    if (!val.empty()) {
        st->dwrite->CreateTextLayout(val.c_str(), static_cast<UINT32>(val.size()),
                                     fmt, inner_w, h, &layout);
        if (layout) {
            layout->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            DWRITE_TRIMMING no_trim{DWRITE_TRIMMING_GRANULARITY_NONE, 0, 0};
            layout->SetTrimming(&no_trim, nullptr);
        }
    }

    if (focused && st->select_all && !val.empty() && layout) {
        DWRITE_TEXT_METRICS tm{};
        if (SUCCEEDED(layout->GetMetrics(&tm))) {
            D2D1_RECT_F sel_r = D2D1::RectF(x + pad_l, y + 5.0f,
                                            std::min(x + w - pad_l, x + pad_l + tm.widthIncludingTrailingWhitespace),
                                            y + h - 5.0f);
            st->rt->FillRectangle(sel_r, br_sel.Get());
        }
    }

    if (val.empty()) {
        if (placeholder && *placeholder) {
            D2D1_RECT_F tr = D2D1::RectF(x + pad_l, y, x + w - pad_l, y + h);
            st->rt->DrawTextW(placeholder, static_cast<UINT32>(std::wcslen(placeholder)),
                              st->fmt_body.Get(), tr, br_ph.Get());
        }
    } else if (layout) {
        st->rt->DrawTextLayout(D2D1::Point2F(x + pad_l, y), layout.Get(), br_txt.Get());
    }

    if (focused && st->caret_visible) {
        float cx = x + pad_l;
        if (layout && !val.empty()) {
            size_t pos = std::min(st->caret_pos, val.size());
            FLOAT hx = 0.0f, hy = 0.0f;
            DWRITE_HIT_TEST_METRICS htm{};
            if (pos > 0 && pos == val.size()) {
                if (SUCCEEDED(layout->HitTestTextPosition(static_cast<UINT32>(pos - 1), TRUE, &hx, &hy, &htm))) {
                    cx += hx;
                }
            } else if (SUCCEEDED(layout->HitTestTextPosition(static_cast<UINT32>(pos), FALSE, &hx, &hy, &htm))) {
                cx += hx;
            }
        }
        cx = std::clamp(cx, x + pad_l, x + w - pad_l);
        st->rt->DrawLine(D2D1::Point2F(cx, y + 6.0f), D2D1::Point2F(cx, y + h - 6.0f),
                         br_caret.Get(), 1.5f);
    }

    st->rt->PopAxisAlignedClip();
}

// D2D clips do not constrain custom Win32 hit testing.
void clip_hits(AppState* st, size_t first, float top, float bottom) {
    for (size_t i = first; i < st->hits.size(); ++i) {
        auto& r = st->hits[i].rect;
        r.top = std::max(r.top, top);
        r.bottom = std::min(r.bottom, bottom);
    }
}

void draw_pin_keys(AppState* st, float x, float y, float width,
                   ID2D1Brush* fill, ID2D1Brush* line, ID2D1Brush* text) {
    std::string pin = st->host_engine && st->host_engine->is_running() ? st->host_engine->pin() : st->host_pin;
    if (pin.size() < 6) pin.assign(6, '-');
    constexpr float gap = 7, group_gap = 6;
    const float key_w = (width - 5 * gap - group_gap) / 6;
    for (int k = 0; k < 6; ++k) {
        const float left = x + k * (key_w + gap) + (k >= 3 ? group_gap : 0);
        const auto box = D2D1::RoundedRect(D2D1::RectF(left, y, left + key_w, y + 46), 8, 8);
        st->rt->FillRoundedRectangle(box, fill);
        st->rt->DrawRoundedRectangle(box, line, 1);
        wchar_t digit = static_cast<wchar_t>(pin[static_cast<size_t>(k)]);
        st->rt->DrawTextW(&digit, 1, st->fmt_pin.Get(), box.rect, text);
    }
}

template <typename Samples>
void draw_history(AppState* st, const Samples& samples, const D2D1_RECT_F& box, ID2D1Brush* brush) {
    if (samples.size() < 2) return;
    const double peak = std::max(1.0, *std::max_element(samples.begin(), samples.end()));
    auto point = [&](size_t i) {
        const float t = static_cast<float>(i) / static_cast<float>(samples.size() - 1);
        const float value = static_cast<float>(std::clamp(samples[i] / peak, 0.0, 1.0));
        return D2D1::Point2F(box.left + t * (box.right - box.left), box.bottom - value * (box.bottom - box.top));
    };
    for (size_t i = 1; i < samples.size(); ++i) {
        st->rt->DrawLine(point(i - 1), point(i), brush, 1.6f);
    }
}

// Cover the preview without stretching a captured desktop to fit a wide tile.
void draw_preview(AppState* st, ID2D1Bitmap* image, const D2D1_RECT_F& box, float opacity) {
    if (!image) return;
    const auto size = image->GetSize();
    if (size.width <= 0 || size.height <= 0) return;
    const float width = box.right - box.left, height = box.bottom - box.top;
    const float scale = std::max(width / size.width, height / size.height);
    ComPtr<ID2D1BitmapBrush> brush;
    if (FAILED(st->rt->CreateBitmapBrush(image, &brush))) return;
    brush->SetOpacity(opacity);
    brush->SetTransform(D2D1::Matrix3x2F::Scale(scale, scale) *
                        D2D1::Matrix3x2F::Translation(box.left + (width - size.width * scale) / 2,
                                                     box.top + (height - size.height * scale) / 2));
    st->rt->FillRoundedRectangle(D2D1::RoundedRect(box, 10, 10), brush.Get());
}

float draw_quick_connect(AppState* st, float cx0, float y, float cw,
                         ID2D1Brush* surface, ID2D1Brush* line, ID2D1Brush* text) {
    const bool compact = cw < 564;
    const auto qcr = D2D1::RectF(cx0, y, cx0 + cw, y + (compact ? 142 : 98));
    const auto qc_panel = D2D1::RoundedRect(qcr, 15, 15);
    st->rt->FillRoundedRectangle(qc_panel, surface);
    st->rt->DrawRoundedRectangle(qc_panel, line, 1);
    const float qx = qcr.left + 16, qy = qcr.top + 46;
    draw_text_w(st, L"Quick connect", st->fmt_title.Get(),
                D2D1::RectF(qx, y + 9, qcr.right - 16, y + 38), text);
    constexpr float port_w = 72, pin_w = 88, btn_w = 108, field_h = 36, gap_x = 8;
    const float host_w = cw - 32 - gap_x - port_w - (compact ? 0 : 2 * gap_x + pin_w + btn_w);
    draw_text_field(st, TextFieldId::QcHost, qx, qy, host_w, field_h, L"Host IP or remote ID");
    const float port_x = qx + host_w + gap_x;
    draw_text_field(st, TextFieldId::QcPort, port_x, qy, port_w, field_h, L"Port");
    const float pin_x = compact ? qx : port_x + port_w + gap_x;
    const float pin_y = qy + (compact ? field_h + gap_x : 0);
    const float conn_x = qcr.right - 16 - btn_w;
    draw_text_field(st, TextFieldId::QcPin, pin_x, pin_y, conn_x - pin_x - gap_x, field_h, L"PIN");
    draw_button(st, D2D1::RectF(conn_x, pin_y, conn_x + btn_w, pin_y + field_h),
                L"Connect  \u2197", ActionId::QuickConnectGo, -1, 1);
    return qcr.bottom;
}

void render_ui(AppState* st) {
    if (!ensure_d2d_resources(st)) return;

    rebuild_device_cards(st);
    st->hits.clear();

    const float W = st->win_dip_w;
    const float H = st->win_dip_h;
    const float body_top = kTopBarH;
    const float body_h = std::max(200.0f, H - kTopBarH - kBottomBarH);
    const float main_w = st->drawer_open ? std::max(520.0f, W - kDrawerW) : W;
    const float drawer_x = W - kDrawerW;

    st->rt->BeginDraw();
    st->rt->Clear(col(win_style::canvas, 1.0f));

    ComPtr<ID2D1SolidColorBrush> br_sidebar, br_surface, br_card_hi, br_hair, br_error,
        br_mint, br_mint_bg, br_iris, br_iris_bg, br_txt, br_sec, br_muted, br_pill, br_deep;
    st->rt->CreateSolidColorBrush(col(win_style::panel, 1.0f), &br_sidebar);
    st->rt->CreateSolidColorBrush(col(win_style::card, 1.0f), &br_surface);
    st->rt->CreateSolidColorBrush(col(0x1A2B45, 1.0f), &br_card_hi);
    st->rt->CreateSolidColorBrush(col(win_style::line), &br_hair);
    st->rt->CreateSolidColorBrush(col(win_style::error, 1.0f), &br_error);
    st->rt->CreateSolidColorBrush(col(win_style::mint, 1.0f), &br_mint);
    st->rt->CreateSolidColorBrush(col(0x113C40, 0.95f), &br_mint_bg);
    st->rt->CreateSolidColorBrush(col(win_style::iris, 1.0f), &br_iris);
    st->rt->CreateSolidColorBrush(col(win_style::iris, 0.16f), &br_iris_bg);
    st->rt->CreateSolidColorBrush(col(win_style::text, 1.0f), &br_txt);
    st->rt->CreateSolidColorBrush(col(win_style::secondary, 1.0f), &br_sec);
    st->rt->CreateSolidColorBrush(col(0x93A6C3, 1.0f), &br_muted);
    st->rt->CreateSolidColorBrush(col(0x1B2A42, 1.0f), &br_pill);
    st->rt->CreateSolidColorBrush(col(win_style::field, 1.0f), &br_deep);

    size_t tx_count = 0;
    {
        std::lock_guard<std::mutex> lk(st->tx_mu);
        tx_count = st->transfers.size();
    }
    const auto online = std::count_if(st->visible_cards.begin(), st->visible_cards.end(),
                                      [](const DeviceCardModel& c) { return c.online; });
    const bool host_running = st->host_engine && st->host_engine->is_running();
    const bool copied_recently = std::chrono::steady_clock::now() - st->copy_feedback_ts < std::chrono::seconds(2);

    // =========================================================================
    // 1. TOP NAVIGATION
    // =========================================================================
    st->rt->FillRectangle(D2D1::RectF(0, 0, W, kTopBarH), br_sidebar.Get());
    st->rt->DrawLine(D2D1::Point2F(0, kTopBarH), D2D1::Point2F(W, kTopBarH), br_hair.Get(), 1.0f);

    // The brand is a second route back to Overview.
    st->hits.push_back({D2D1::RectF(12, 8, 184, 56), ActionId::NavDevices, -1});
    if (auto icon = load_bitmap_cached(st, resolve_asset_path(L"ragudesk-icon.png"))) {
        st->rt->DrawBitmap(icon.Get(), D2D1::RectF(16, 10, 60, 54), 1.0f,
                           D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    } else {
        win_style::draw_mark(st->rt.Get(), D2D1::RectF(16, 10, 60, 54), br_iris.Get(),
                             br_mint.Get(), br_sidebar.Get());
    }
    draw_text_w(st, L"RaguDesk", st->fmt_title.Get(), D2D1::RectF(68, 0, 182, kTopBarH), br_txt.Get());

    struct TopNavDef {
        NavPage p;
        ActionId act;
        std::wstring title;
        float w;
        bool is_drawer;
    };
    std::wstring tx_lbl = tx_count > 0 ? (L"Transfers (" + std::to_wstring(tx_count) + L")") : L"Transfers";
    const std::array<TopNavDef, 5> top_navs = {{
        {NavPage::Devices, ActionId::NavDevices, L"Overview", 96.0f, false},
        {NavPage::Host, ActionId::NavHost, L"Host Studio", 104.0f, false},
        {NavPage::Relay, ActionId::NavRelay, L"WAN Relay", 96.0f, false},
        {NavPage::Transfers, ActionId::ToggleDrawer, tx_lbl, tx_count > 0 ? 112.0f : 92.0f, true},
        {NavPage::Settings, ActionId::NavSettings, L"Settings", 86.0f, false},
    }};
    float quit_w = 36.0f;
    float nx = W - 14.0f - quit_w;
    draw_button(st, D2D1::RectF(nx, 14.0f, nx + quit_w, 50.0f), L"\u00D7", ActionId::TopQuit, -1, 0);
    for (int i = static_cast<int>(top_navs.size()) - 1; i >= 0; --i) {
        const auto& nv = top_navs[static_cast<size_t>(i)];
        nx -= (nv.w + 6.0f);
        D2D1_RECT_F nr = D2D1::RectF(nx, 14.0f, nx + nv.w, 50.0f);
        const bool active = st->page == nv.p || (nv.is_drawer && st->drawer_open);
        draw_button(st, nr, nv.title, nv.act, -1, active ? 3 : 4);
        if (nv.p == NavPage::Host) {
            st->rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(nr.right - 9.0f, nr.top + 8.0f), 3.2f, 3.2f),
                                host_running ? br_mint.Get() : br_muted.Get());
        }
    }

    // =========================================================================
    // 2. OPTIONAL RIGHT FILE TRANSFERS DRAWER (280px, hidden by default)
    // =========================================================================
    if (st->drawer_open) {
        st->rt->FillRectangle(D2D1::RectF(drawer_x, body_top, W, body_top + body_h), br_sidebar.Get());
        st->rt->DrawLine(D2D1::Point2F(drawer_x, body_top), D2D1::Point2F(drawer_x, body_top + body_h), br_hair.Get(), 1.0f);
        draw_text_w(st, L"File Transfers", st->fmt_card_title.Get(),
                          D2D1::RectF(drawer_x + 16.0f, body_top + 14.0f, W - 48.0f, body_top + 38.0f), br_txt.Get());
        draw_button(st, D2D1::RectF(W - 116, body_top + 14, W - 48, body_top + 38),
                    L"View all", ActionId::NavTransfers, -1, 4);
        draw_button(st, D2D1::RectF(W - 40.0f, body_top + 14.0f, W - 14.0f, body_top + 38.0f),
                    L"\u00D7", ActionId::ToggleDrawer, -1, 0);

        const float rid_card_h = 84.0f;
        const float drop_h = 88.0f;
        const float rid_card_y = body_top + body_h - rid_card_h - 14.0f;
        const float drop_y = rid_card_y - drop_h - 12.0f;

        {
            std::lock_guard<std::mutex> lk(st->tx_mu);
            float ty = body_top + 48.0f;
            if (st->transfers.empty()) {
                draw_text_w(st, L"No active transfers.\nDrop a file below to send.", st->fmt_small.Get(),
                            D2D1::RectF(drawer_x + 16.0f, ty, W - 16.0f, ty + 48.0f), br_muted.Get());
            } else {
                for (size_t i = 0; i < st->transfers.size() && ty + 62.0f <= drop_y - 8.0f; ++i) {
                    const auto& t = st->transfers[i];
                    D2D1_RECT_F tr = D2D1::RectF(drawer_x + 14.0f, ty, W - 14.0f, ty + 58.0f);
                    st->rt->FillRoundedRectangle(D2D1::RoundedRect(tr, 9.0f, 9.0f), br_surface.Get());
                    st->rt->DrawRoundedRectangle(D2D1::RoundedRect(tr, 9.0f, 9.0f), br_hair.Get(), 1.0f);

                    std::wstring fn = utf8_to_wide((t.incoming ? "\xE2\x86\x93 " : "\xE2\x86\x91 ") + t.filename);
                    st->rt->DrawTextW(fn.c_str(), static_cast<UINT32>(fn.size()), st->fmt_small.Get(),
                                      D2D1::RectF(tr.left + 10.0f, tr.top + 6.0f, tr.right - 10.0f, tr.top + 24.0f),
                                      br_txt.Get());

                    double frac = (t.total_bytes > 0)
                        ? std::clamp(static_cast<double>(t.bytes_done) / static_cast<double>(t.total_bytes), 0.0, 1.0)
                        : (t.completed ? 1.0 : 0.0);
                    std::string meta = t.failed
                        ? "Failed"
                        : (t.completed ? ("100% \u00B7 " + format_bytes(t.total_bytes))
                                       : (std::to_string(static_cast<int>(frac * 100.0)) + "% \u00B7 " + format_bytes(t.total_bytes)));
                    std::wstring wmeta = utf8_to_wide(meta);
                    st->rt->DrawTextW(wmeta.c_str(), static_cast<UINT32>(wmeta.size()), st->fmt_mono.Get(),
                                      D2D1::RectF(tr.left + 10.0f, tr.top + 24.0f, tr.right - 64.0f, tr.top + 40.0f),
                                      t.failed ? br_error.Get() : (t.completed ? br_mint.Get() : br_sec.Get()));

                    if (t.completed && !t.full_path.empty()) {
                        draw_button(st, D2D1::RectF(tr.right - 56.0f, tr.top + 22.0f, tr.right - 8.0f, tr.top + 42.0f),
                                    L"Open", ActionId::TransferOpen, static_cast<int>(i), 0);
                    }

                    D2D1_RECT_F bar_bg = D2D1::RectF(tr.left + 10.0f, tr.bottom - 10.0f, tr.right - 10.0f, tr.bottom - 6.0f);
                    st->rt->FillRoundedRectangle(D2D1::RoundedRect(bar_bg, 2.0f, 2.0f), br_pill.Get());
                    if (frac > 0.01) {
                        D2D1_RECT_F bar_fg = D2D1::RectF(bar_bg.left, bar_bg.top,
                                                         bar_bg.left + static_cast<float>((bar_bg.right - bar_bg.left) * frac),
                                                         bar_bg.bottom);
                        st->rt->FillRoundedRectangle(D2D1::RoundedRect(bar_fg, 2.0f, 2.0f),
                                                     t.failed ? br_error.Get() : br_mint.Get());
                    }
                    ty += 64.0f;
                }
            }
        }

        st->drop_zone_rect = D2D1::RectF(drawer_x + 14.0f, drop_y, W - 14.0f, drop_y + drop_h);
        {
            ComPtr<ID2D1SolidColorBrush> br_dz_bg, br_dz_bdr;
            st->rt->CreateSolidColorBrush(col(win_style::field, 1.0f), &br_dz_bg);
            st->rt->CreateSolidColorBrush(col(win_style::mint, 0.55f), &br_dz_bdr);
            D2D1_STROKE_STYLE_PROPERTIES ssp = D2D1::StrokeStyleProperties();
            ssp.dashStyle = D2D1_DASH_STYLE_DASH;
            ComPtr<ID2D1StrokeStyle> dash_style;
            st->d2d_factory->CreateStrokeStyle(ssp, nullptr, 0, &dash_style);
            D2D1_ROUNDED_RECT drr = D2D1::RoundedRect(st->drop_zone_rect, 11.0f, 11.0f);
            st->rt->FillRoundedRectangle(drr, br_dz_bg.Get());
            st->rt->DrawRoundedRectangle(drr, br_dz_bdr.Get(), 1.5f, dash_style.Get());
            st->hits.push_back({st->drop_zone_rect, ActionId::DrawerDropClick, -1});
            draw_text_w(st, L"Drop file here\nor click to send", st->fmt_btn.Get(),
                        st->drop_zone_rect, br_sec.Get());
        }

        D2D1_RECT_F rid_r = D2D1::RectF(drawer_x + 14.0f, rid_card_y, W - 14.0f, rid_card_y + rid_card_h);
        st->rt->FillRoundedRectangle(D2D1::RoundedRect(rid_r, 11.0f, 11.0f), br_surface.Get());
        st->rt->DrawRoundedRectangle(D2D1::RoundedRect(rid_r, 11.0f, 11.0f), br_hair.Get(), 1.0f);
        draw_text_w(st, L"YOUR REMOTE ID", st->fmt_kicker.Get(),
                          D2D1::RectF(rid_r.left + 12.0f, rid_r.top + 8.0f, rid_r.right - 12.0f, rid_r.top + 24.0f),
                          br_muted.Get());
        std::wstring wrid = utf8_to_wide(st->local_rid);
        st->rt->DrawTextW(wrid.c_str(), static_cast<UINT32>(wrid.size()), st->fmt_mono.Get(),
                          D2D1::RectF(rid_r.left + 12.0f, rid_r.top + 24.0f, rid_r.right - 12.0f, rid_r.top + 44.0f),
                          br_txt.Get());
        draw_button(st, D2D1::RectF(rid_r.left + 12.0f, rid_r.bottom - 34.0f, rid_r.right - 12.0f, rid_r.bottom - 10.0f),
                    copied_recently ? L"Copied!" : L"Copy Remote ID", ActionId::DrawerCopyId, -1, 0);
    }

    // =========================================================================
    // 3. MAIN WORKSPACE
    // =========================================================================

    if (st->page == NavPage::Devices) {
        // Keep Quick connect usable even with the transfer drawer open.
        const float lw = std::clamp(main_w * 0.36f, 352.0f, kHostSplitW);
        st->rt->PushAxisAlignedClip(D2D1::RectF(0, body_top, lw, body_top + body_h),
                                    D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        st->rt->FillRectangle(D2D1::RectF(0, body_top, lw, body_top + body_h), br_sidebar.Get());
        st->rt->DrawLine(D2D1::Point2F(lw - 0.5f, body_top), D2D1::Point2F(lw - 0.5f, body_top + body_h), br_hair.Get(), 1.0f);

        const float lx = 20.0f;
        const float lcw = lw - 2.0f * lx;
        float ly = body_top + 18.0f;
        draw_text_w(st, L"This computer", st->fmt_title.Get(),
                    D2D1::RectF(lx, ly, lw - lx - 145, ly + 30), br_txt.Get());
        D2D1_RECT_F sw_r = D2D1::RectF(lw - lx - 44, ly + 4, lw - lx, ly + 26);
        st->hits.push_back({sw_r, ActionId::HostToggleStart, -1});
        st->rt->FillRoundedRectangle(D2D1::RoundedRect(sw_r, 11.0f, 11.0f),
                                     host_running ? br_mint.Get() : br_pill.Get());
        float knob_x = host_running ? (sw_r.right - 11.0f) : (sw_r.left + 11.0f);
        st->rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(knob_x, (sw_r.top + sw_r.bottom) * 0.5f), 8.0f, 8.0f),
                            host_running ? br_deep.Get() : br_txt.Get());

        D2D1_RECT_F hp_r = D2D1::RectF(sw_r.left - 94, ly + 3, sw_r.left - 10, ly + 27);
        st->rt->FillRoundedRectangle(D2D1::RoundedRect(hp_r, 11.0f, 11.0f),
                                     host_running ? br_mint_bg.Get() : br_pill.Get());
        st->rt->DrawRoundedRectangle(D2D1::RoundedRect(hp_r, 11.0f, 11.0f),
                                     host_running ? br_mint.Get() : br_hair.Get(), 1.0f);
        std::wstring hpill_txt = host_running ? L"Host live" : L"Offline";
        st->rt->DrawTextW(hpill_txt.c_str(), static_cast<UINT32>(hpill_txt.size()), st->fmt_btn.Get(),
                          hp_r, host_running ? br_mint.Get() : br_sec.Get());
        ly += 42.0f;

        const float preview_h = std::clamp(body_h - 472.0f, 44.0f, 146.0f);
        D2D1_RECT_F pvw = D2D1::RectF(lx, ly, lx + lcw, ly + preview_h);
        st->rt->FillRoundedRectangle(D2D1::RoundedRect(pvw, 10.0f, 10.0f), br_deep.Get());
        ComPtr<ID2D1Bitmap> win_prev = load_bitmap_cached(st, resolve_asset_path(L"devices\\preview-windows.png"));
        draw_preview(st, win_prev.Get(), pvw, 1.0f);
        st->rt->DrawRoundedRectangle(D2D1::RoundedRect(pvw, 10.0f, 10.0f), br_hair.Get(), 1.0f);
        D2D1_RECT_F b_os = D2D1::RectF(pvw.left + 8.0f, pvw.top + 8.0f, pvw.left + 124.0f, pvw.top + 28.0f);
        st->rt->FillRoundedRectangle(D2D1::RoundedRect(b_os, 7.0f, 7.0f), br_deep.Get());
        st->rt->DrawRoundedRectangle(D2D1::RoundedRect(b_os, 7.0f, 7.0f), br_hair.Get(), 1.0f);
        draw_text_w(st, L"Windows \u00B7 DXGI", st->fmt_small.Get(),
                          D2D1::RectF(b_os.left + 8.0f, b_os.top, b_os.right - 4.0f, b_os.bottom), br_txt.Get());
        D2D1_RECT_F b_hw = D2D1::RectF(pvw.right - 104.0f, pvw.bottom - 28.0f, pvw.right - 8.0f, pvw.bottom - 8.0f);
        st->rt->FillRoundedRectangle(D2D1::RoundedRect(b_hw, 9.0f, 9.0f), br_mint_bg.Get());
        st->rt->DrawRoundedRectangle(D2D1::RoundedRect(b_hw, 9.0f, 9.0f), br_mint.Get(), 1.0f);
        draw_text_w(st, L"MF encoder", st->fmt_btn.Get(), b_hw, br_mint.Get());
        ly += preview_h + 12.0f;

        auto ips = novadesk::get_local_lan_ips();
        std::string lan_ip = ips.empty() ? "127.0.0.1" : ips[0];
        D2D1_RECT_F lrid_r = D2D1::RectF(lx, ly, lx + lcw, ly + 60.0f);
        st->rt->FillRoundedRectangle(D2D1::RoundedRect(lrid_r, 10.0f, 10.0f), br_surface.Get());
        st->rt->DrawRoundedRectangle(D2D1::RoundedRect(lrid_r, 10.0f, 10.0f), br_hair.Get(), 1.0f);
        std::wstring lrid_k = utf8_to_wide("REMOTE ID \u00B7 " + lan_ip);
        st->rt->DrawTextW(lrid_k.c_str(), static_cast<UINT32>(lrid_k.size()), st->fmt_kicker.Get(),
                          D2D1::RectF(lrid_r.left + 12.0f, lrid_r.top + 6.0f, lrid_r.right - 82.0f, lrid_r.top + 22.0f),
                          br_muted.Get());
        std::wstring lrid_v = utf8_to_wide(st->local_rid);
        st->rt->DrawTextW(lrid_v.c_str(), static_cast<UINT32>(lrid_v.size()), st->fmt_modal_pin.Get(),
                          D2D1::RectF(lrid_r.left + 12.0f, lrid_r.top + 22.0f, lrid_r.right - 82.0f, lrid_r.bottom - 6.0f),
                          br_txt.Get());
        draw_button(st, D2D1::RectF(lrid_r.right - 74.0f, lrid_r.top + 11.0f, lrid_r.right - 10.0f, lrid_r.bottom - 11.0f),
                    copied_recently ? L"Copied!" : L"Copy", ActionId::DrawerCopyId, -1, 0);
        ly += 70.0f;

        D2D1_RECT_F hpin_r = D2D1::RectF(lx, ly, lx + lcw, ly + 100.0f);
        st->rt->FillRoundedRectangle(D2D1::RoundedRect(hpin_r, 12.0f, 12.0f), br_surface.Get());
        ComPtr<ID2D1SolidColorBrush> br_pin_bdr;
        st->rt->CreateSolidColorBrush(col(win_style::iris, 0.36f), &br_pin_bdr);
        st->rt->DrawRoundedRectangle(D2D1::RoundedRect(hpin_r, 12.0f, 12.0f), br_pin_bdr.Get(), 1.0f);
        draw_text_w(st, L"ACCESS PIN", st->fmt_kicker.Get(),
                          D2D1::RectF(hpin_r.left + 12.0f, hpin_r.top + 9.0f, hpin_r.left + 130.0f, hpin_r.top + 26.0f),
                          br_muted.Get());
        draw_button(st, D2D1::RectF(hpin_r.right - 146.0f, hpin_r.top + 7.0f, hpin_r.right - 86.0f, hpin_r.top + 31.0f),
                    L"Copy", ActionId::HostCopyPin, -1, 0);
        draw_button(st, D2D1::RectF(hpin_r.right - 80.0f, hpin_r.top + 7.0f, hpin_r.right - 10.0f, hpin_r.top + 31.0f),
                    L"New PIN", ActionId::HostRegenPin, -1, 0);

        draw_pin_keys(st, hpin_r.left + 12, hpin_r.top + 42, lcw - 24,
                      br_deep.Get(), br_hair.Get(), br_txt.Get());
        ly += 108.0f;

        D2D1_RECT_F wv_r = D2D1::RectF(lx, ly, lx + lcw, ly + 88.0f);
        st->rt->FillRoundedRectangle(D2D1::RoundedRect(wv_r, 10.0f, 10.0f), br_surface.Get());
        st->rt->DrawRoundedRectangle(D2D1::RoundedRect(wv_r, 10.0f, 10.0f), br_hair.Get(), 1.0f);
        D2D1_RECT_F pp_r = D2D1::RectF(wv_r.left + 10.0f, wv_r.top + 8.0f, wv_r.right - 10.0f, wv_r.top + 32.0f);
        st->rt->FillRoundedRectangle(D2D1::RoundedRect(pp_r, 7.0f, 7.0f), br_deep.Get());
        st->rt->DrawRoundedRectangle(D2D1::RoundedRect(pp_r, 7.0f, 7.0f), br_hair.Get(), 1.0f);
        std::wstring path = L"DXGI  \u2192  Media Foundation";
        if (st->pref_audio) path += novadesk::OpusAudioEncoder::is_compiled() ? L"  \u00B7  Opus" : L"  \u00B7  ADPCM";
        draw_text_w(st, path, st->fmt_mono.Get(),
                    D2D1::RectF(pp_r.left + 8, pp_r.top, pp_r.right - 8, pp_r.bottom), br_sec.Get());

        draw_history(st, st->host_enc_history, D2D1::RectF(wv_r.left + 12, wv_r.top + 39,
                     wv_r.right - 12, wv_r.top + 58), br_mint.Get());
        std::string tel_txt = "Standby \u00B7 DXGI Ready";
        if (host_running) {
            auto hst = st->host_engine->stats();
            if (hst.client_connected) {
                char tb[96]{};
                std::snprintf(tb, sizeof(tb), "%u FPS \u00B7 %.1f ms \u00B7 %.1f Mbps",
                              hst.current_fps, hst.encode_us / 1000.0, hst.bitrate_kbps / 1000.0);
                tel_txt = tb;
            } else {
                tel_txt = "Host Live \u00B7 Listening :47989";
            }
        }
        std::wstring wtel = utf8_to_wide(tel_txt);
        st->rt->DrawTextW(wtel.c_str(), static_cast<UINT32>(wtel.size()), st->fmt_mono.Get(),
                          D2D1::RectF(wv_r.left + 10.0f, wv_r.bottom - 24.0f, wv_r.right - 88.0f, wv_r.bottom - 4.0f),
                          br_sec.Get());
        draw_button(st, D2D1::RectF(wv_r.right - 82.0f, wv_r.bottom - 25.0f, wv_r.right - 10.0f, wv_r.bottom - 5.0f),
                    L"Studio \u2192", ActionId::NavHost, -1, 0);
        ly += 96.0f;

        float tw = (lcw - 8.0f) * 0.5f;
        float th = std::clamp((body_h - (ly - body_top) - 28.0f) * 0.5f, 43.0f, 58.0f);
        for (int ti = 0; ti < static_cast<int>(std::size(kProfiles)); ++ti) {
            float tx = lx + static_cast<float>(ti % 2) * (tw + 8.0f);
            float ty = ly + static_cast<float>(ti / 2) * (th + 7.0f);
            D2D1_RECT_F tr = D2D1::RectF(tx, ty, tx + tw, ty + th);
            int hidx = static_cast<int>(st->hits.size());
            st->hits.push_back({tr, ActionId::ApplyPreset, ti});
            const auto& tile = kProfiles[ti];
            const bool active = st->active_hub_preset == tile.preset;
            bool hovered = (st->hovered_hit == hidx);
            if (active) {
                ComPtr<ID2D1SolidColorBrush> br_tbg, br_tbdr;
                st->rt->CreateSolidColorBrush(col(win_style::mint, 0.16f), &br_tbg);
                st->rt->CreateSolidColorBrush(col(win_style::mint, 0.52f), &br_tbdr);
                st->rt->FillRoundedRectangle(D2D1::RoundedRect(tr, 9.0f, 9.0f), br_tbg.Get());
                st->rt->DrawRoundedRectangle(D2D1::RoundedRect(tr, 9.0f, 9.0f), br_tbdr.Get(), 1.0f);
            } else {
                st->rt->FillRoundedRectangle(D2D1::RoundedRect(tr, 9.0f, 9.0f),
                                             hovered ? br_card_hi.Get() : br_surface.Get());
                st->rt->DrawRoundedRectangle(D2D1::RoundedRect(tr, 9.0f, 9.0f), br_hair.Get(), 1.0f);
            }
            const float mid = (tr.top + tr.bottom) * 0.5f;
            draw_text_w(st, tile.title, st->fmt_card_title.Get(),
                        D2D1::RectF(tr.left + 12, mid - 19, tr.right - 8, mid + 1),
                        active ? br_mint.Get() : br_txt.Get());
            draw_text_w(st, profile_summary(windows_profile(tile.preset)), st->fmt_small.Get(),
                        D2D1::RectF(tr.left + 12, mid + 1, tr.right - 8, mid + 19), br_sec.Get());
        }
        st->rt->PopAxisAlignedClip();

        // Quick connect and discovery tools stay visible while the device grid scrolls.
        const float pad_x = main_w < 900 ? 16.0f : 24.0f;
        const float cx0 = lw + pad_x;
        const float cw = main_w - lw - pad_x * 2.0f;
        float y = draw_quick_connect(st, cx0, body_top + 20, cw, br_surface.Get(),
                                     br_hair.Get(), br_txt.Get()) + 22;
        draw_text_w(st, L"Remote devices", st->fmt_title.Get(),
                    D2D1::RectF(cx0, y, cx0 + 172, y + 34), br_txt.Get());
        const auto count_box = D2D1::RectF(cx0 + 176, y + 5, cx0 + 260, y + 29);
        st->rt->FillRoundedRectangle(D2D1::RoundedRect(count_box, 12, 12),
                                     online ? br_mint_bg.Get() : br_pill.Get());
        draw_text_w(st, std::to_wstring(online) + L" online", st->fmt_btn.Get(), count_box,
                    online ? br_mint.Get() : br_sec.Get());
        draw_button(st, D2D1::RectF(cx0 + cw - 74, y, cx0 + cw, y + 34), L"Scan", ActionId::ScanLan, -1, 0);
        y += 46;

        struct FilterDef { DeviceFilter filter; ActionId action; const wchar_t* title; float width; };
        constexpr FilterDef filters[] = {
            {DeviceFilter::All, ActionId::FilterAll, L"All", 46},
            {DeviceFilter::Online, ActionId::FilterOnline, L"Online", 66},
            {DeviceFilter::Lan, ActionId::FilterLan, L"LAN", 54},
            {DeviceFilter::Remote, ActionId::FilterRemote, L"Remote", 74},
        };
        float fx = cx0;
        for (const auto& f : filters) {
            draw_button(st, D2D1::RectF(fx, y, fx + f.width, y + 32), f.title,
                        f.action, -1, st->filter == f.filter ? 3 : 4);
            fx += f.width + 4;
        }
        const float srch_w = std::min(220.0f, cx0 + cw - fx - 8);
        draw_text_field(st, TextFieldId::Search, cx0 + cw - srch_w, y, srch_w, 32, L"Search devices");
        y += 48;

        const float grid_top = y;
        const float grid_h = body_top + body_h - grid_top;
        const float gap = 16, card_h = 248;
        const size_t columns = cw >= 1064 ? 3 : (cw >= 616 ? 2 : 1);
        const size_t rows = (st->visible_cards.size() + columns - 1) / columns;
        const float grid_content = static_cast<float>(rows) * (card_h + gap);
        const float scroll_max = std::max(0.0f, grid_content - grid_h);
        st->center_content_h = body_h + scroll_max;
        st->center_scroll_y = std::clamp(st->center_scroll_y, 0.0f, scroll_max);
        y -= st->center_scroll_y;
        st->rt->PushAxisAlignedClip(D2D1::RectF(lw, grid_top, main_w, body_top + body_h),
                                    D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        const size_t first_card_hit = st->hits.size();
        if (st->visible_cards.empty()) {
            const bool filtered = st->filter != DeviceFilter::All || !st->search_query.empty();
            auto illustration = load_bitmap_cached(st, resolve_asset_path(L"devices\\discovery.png"));
            const float art_h = illustration ? std::clamp(grid_h - 94.0f, 0.0f, 124.0f) : 0.0f;
            const float art_w = art_h * 320.0f / 124.0f;
            const float mid_x = cx0 + cw * 0.5f;
            const float art_y = grid_top + std::max(0.0f, (grid_h - art_h - 92) * 0.42f);
            if (art_h > 0) {
                st->rt->DrawBitmap(illustration.Get(), D2D1::RectF(mid_x - art_w / 2, art_y,
                    mid_x + art_w / 2, art_y + art_h), 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
            }
            const float title_y = art_y + art_h + 12;
            draw_text_w(st, filtered ? L"No matching devices" : L"No devices yet", st->fmt_empty_title.Get(),
                        D2D1::RectF(cx0, title_y, cx0 + cw, title_y + 26), br_txt.Get());
            draw_text_w(st, filtered ? L"Try another search or select All."
                                     : L"Turn on hosting on another computer or use Quick connect above.",
                        st->fmt_empty_hint.Get(), D2D1::RectF(cx0 + 12, title_y + 26, cx0 + cw - 12, title_y + 68),
                        br_sec.Get());
        } else {
            const float card_w = (cw + gap) / static_cast<float>(columns) - gap;
            for (size_t i = 0; i < st->visible_cards.size(); ++i) {
                const auto& c = st->visible_cards[i];
                size_t col_i = i % columns;
                size_t row_i = i / columns;
                float card_x = cx0 + static_cast<float>(col_i) * (card_w + gap);
                float card_y = y + static_cast<float>(row_i) * (card_h + gap);

                if (card_y + card_h <= grid_top) continue;
                if (card_y >= body_top + body_h) break;
                D2D1_RECT_F cr = D2D1::RectF(card_x, card_y, card_x + card_w, card_y + card_h);
                st->rt->FillRoundedRectangle(D2D1::RoundedRect(cr, 13.0f, 13.0f), br_surface.Get());
                st->rt->DrawRoundedRectangle(D2D1::RoundedRect(cr, 13.0f, 13.0f), br_hair.Get(), 1.0f);

                std::wstring os_key = os_key_from_name(c.os_name);
                std::wstring thumb_path;
                if (!c.host_id.empty() && novadesk::has_device_thumbnail(c.host_id)) {
                    thumb_path = utf8_to_wide(novadesk::device_thumbnail_path(c.host_id));
                } else if (!c.ip.empty() && novadesk::has_device_thumbnail(c.ip)) {
                    thumb_path = utf8_to_wide(novadesk::device_thumbnail_path(c.ip));
                } else {
                    thumb_path = resolve_asset_path(L"devices\\" + (c.online ? (L"preview-" + os_key + L".png") : L"preview-offline.png"));
                }
                ComPtr<ID2D1Bitmap> preview_bmp = load_bitmap_cached(st, thumb_path);
                D2D1_RECT_F prev_r = D2D1::RectF(cr.left + 1.0f, cr.top + 1.0f, cr.right - 1.0f, cr.top + 108.0f);
                draw_preview(st, preview_bmp.Get(), prev_r, c.online ? 1.0f : 0.45f);

                D2D1_RECT_F badge_r = D2D1::RectF(cr.left + 10.0f, cr.top + 10.0f, cr.left + 106.0f, cr.top + 30.0f);
                if (c.online && c.route_mode == "remote") {
                    st->rt->FillRoundedRectangle(D2D1::RoundedRect(badge_r, 10.0f, 10.0f), br_iris_bg.Get());
                    st->rt->DrawRoundedRectangle(D2D1::RoundedRect(badge_r, 10.0f, 10.0f), br_iris.Get(), 1.0f);
                    draw_text_w(st, L"Remote P2P", st->fmt_btn.Get(), badge_r, br_iris.Get());
                } else if (c.online) {
                    st->rt->FillRoundedRectangle(D2D1::RoundedRect(badge_r, 10.0f, 10.0f), br_mint_bg.Get());
                    st->rt->DrawRoundedRectangle(D2D1::RoundedRect(badge_r, 10.0f, 10.0f), br_mint.Get(), 1.0f);
                    draw_text_w(st, L"LAN \u00B7 Direct", st->fmt_btn.Get(), badge_r, br_mint.Get());
                } else {
                    st->rt->FillRoundedRectangle(D2D1::RoundedRect(badge_r, 10.0f, 10.0f), br_pill.Get());
                    st->rt->DrawRoundedRectangle(D2D1::RoundedRect(badge_r, 10.0f, 10.0f), br_hair.Get(), 1.0f);
                    draw_text_w(st, L"Offline", st->fmt_btn.Get(), badge_r, br_sec.Get());
                }

                std::wstring os_ico_path = resolve_asset_path(L"devices\\os-" + os_key + L".png");
                ComPtr<ID2D1Bitmap> os_bmp = load_bitmap_cached(st, os_ico_path);
                float info_y = cr.top + 116.0f;
                if (os_bmp) {
                    st->rt->DrawBitmap(os_bmp.Get(), D2D1::RectF(cr.left + 12.0f, info_y + 2.0f, cr.left + 32.0f, info_y + 22.0f),
                                       1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                }
                std::wstring hname = utf8_to_wide(c.hostname);
                st->rt->DrawTextW(hname.c_str(), static_cast<UINT32>(hname.size()), st->fmt_card_title.Get(),
                                  D2D1::RectF(cr.left + 40.0f, info_y, cr.right - 12.0f, info_y + 22.0f), br_txt.Get());

                std::string sub_str = c.ip + ":" + std::to_string(c.port);
                if (c.width > 0 && c.height > 0) {
                    sub_str += " \u00B7 " + std::to_string(c.width) + "x" + std::to_string(c.height);
                }
                if (!c.encoder.empty()) sub_str += " \u00B7 " + c.encoder;
                std::wstring wsub = utf8_to_wide(sub_str);
                st->rt->DrawTextW(wsub.c_str(), static_cast<UINT32>(wsub.size()), st->fmt_small.Get(),
                                  D2D1::RectF(cr.left + 12.0f, info_y + 24.0f, cr.right - 12.0f, info_y + 42.0f), br_sec.Get());

                float sp_y = info_y + 46.0f;
                if (c.online) {
                    wchar_t rtt_buf[48]{};
                    std::swprintf(rtt_buf, std::size(rtt_buf), L"RTT %.1f ms", c.rtt_ms);
                    st->rt->DrawTextW(rtt_buf, static_cast<UINT32>(std::wcslen(rtt_buf)), st->fmt_mono.Get(),
                                      D2D1::RectF(cr.left + 12.0f, sp_y, cr.left + 110.0f, sp_y + 24.0f), br_mint.Get());

                    draw_history(st, c.rtt_history, D2D1::RectF(cr.left + 112, sp_y + 2,
                                 cr.right - 14, sp_y + 22), br_mint.Get());
                } else {
                    std::wstring mac_w = utf8_to_wide(c.mac_address.empty()
                        ? "Saved device"
                        : ("Wake-on-LAN \u00B7 " + c.mac_address));
                    st->rt->DrawTextW(mac_w.c_str(), static_cast<UINT32>(mac_w.size()), st->fmt_mono.Get(),
                                      D2D1::RectF(cr.left + 12.0f, sp_y, cr.right - 12.0f, sp_y + 24.0f), br_muted.Get());
                }

                float by0 = cr.bottom - 38.0f;
                float by1 = cr.bottom - 10.0f;
                if (c.online) {
                    float w_conn = (card_w - 30.0f) * 0.62f;
                    draw_button(st, D2D1::RectF(cr.left + 12.0f, by0, cr.left + 12.0f + w_conn, by1),
                                L"Connect", ActionId::CardConnect, static_cast<int>(i), 1);
                    draw_button(st, D2D1::RectF(cr.left + 18.0f + w_conn, by0, cr.right - 12.0f, by1),
                                L"Files", ActionId::CardFiles, static_cast<int>(i), 0);
                } else {
                    float rm_w = 30.0f;
                    float wake_w = card_w - 30.0f - rm_w;
                    draw_button(st, D2D1::RectF(cr.left + 12.0f, by0, cr.left + 12.0f + wake_w, by1),
                                L"Wake PC", ActionId::CardWake, static_cast<int>(i), 0, !c.mac_address.empty());
                    draw_button(st, D2D1::RectF(cr.right - 12.0f - rm_w, by0, cr.right - 12.0f, by1),
                                L"\u00D7", ActionId::CardRemove, static_cast<int>(i), 2, c.saved);
                }
            }
        }
        clip_hits(st, first_card_hit, grid_top, body_top + body_h);
        if (scroll_max > 0 && grid_h > 0) {
            const float bar_h = std::max(24.0f, grid_h * grid_h / grid_content);
            const float top = grid_top + (grid_h - bar_h) * st->center_scroll_y / scroll_max;
            const auto bar = D2D1::RectF(main_w - 9, top, main_w - 5, top + bar_h);
            st->rt->FillRoundedRectangle(D2D1::RoundedRect(bar, 2, 2), br_hair.Get());
        }
        st->rt->PopAxisAlignedClip();
    } else {
        st->rt->PushAxisAlignedClip(D2D1::RectF(0, body_top, main_w, body_top + body_h),
                                    D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);

        const size_t first_page_hit = st->hits.size();
        const float pad_x = 24.0f;
        const float cx0 = pad_x;
        const float cw = std::max(320.0f, main_w - pad_x * 2.0f);
        float y = body_top + 18.0f - st->center_scroll_y;

        if (st->page == NavPage::Host) {
            draw_text_w(st, L"Host Studio", st->fmt_title.Get(),
                              D2D1::RectF(cx0, y, cx0 + 240.0f, y + 32.0f), br_txt.Get());
            draw_button(st, D2D1::RectF(cx0 + cw - 132.0f, y, cx0 + cw, y + 32.0f),
                        host_running ? L"Stop Host" : L"Start Host",
                        ActionId::HostToggleStart, -1, host_running ? 2 : 1);
            y += 42.0f;

            // 4-Stage Visual Pipeline Flow Card
            D2D1_RECT_F pl_r = D2D1::RectF(cx0, y, cx0 + cw, y + 66.0f);
            st->rt->FillRoundedRectangle(D2D1::RoundedRect(pl_r, 12.0f, 12.0f), br_surface.Get());
            st->rt->DrawRoundedRectangle(D2D1::RoundedRect(pl_r, 12.0f, 12.0f), br_hair.Get(), 1.0f);
            struct PipeStageDef { const wchar_t* k; const wchar_t* v; int tone; };
            const std::array<PipeStageDef, 4> stages = {{
                {L"CAPTURE",     L"DXGI",  0},
                {L"PIXELS",   L"BT.709",            0},
                {L"ENCODER",  L"Media Foundation",  1},
                {L"AUDIO",    !st->pref_audio ? L"Off" :
                              (novadesk::OpusAudioEncoder::is_compiled() ? L"Opus" : L"ADPCM"), 2},
            }};
            float gap_arr = 22.0f;
            float sw = (cw - 24.0f - 3.0f * gap_arr) * 0.25f;
            for (int si = 0; si < 4; ++si) {
                float sx = pl_r.left + 12.0f + static_cast<float>(si) * (sw + gap_arr);
                D2D1_RECT_F sr = D2D1::RectF(sx, pl_r.top + 10.0f, sx + sw, pl_r.bottom - 10.0f);
                if (stages[static_cast<size_t>(si)].tone == 1) {
                    ComPtr<ID2D1SolidColorBrush> br_sc, br_scb;
                    st->rt->CreateSolidColorBrush(col(win_style::iris, 0.10f), &br_sc);
                    st->rt->CreateSolidColorBrush(col(win_style::mint, 0.50f), &br_scb);
                    st->rt->FillRoundedRectangle(D2D1::RoundedRect(sr, 8.0f, 8.0f), br_sc.Get());
                    st->rt->DrawRoundedRectangle(D2D1::RoundedRect(sr, 8.0f, 8.0f), br_scb.Get(), 1.0f);
                } else if (stages[static_cast<size_t>(si)].tone == 2) {
                    st->rt->FillRoundedRectangle(D2D1::RoundedRect(sr, 8.0f, 8.0f), br_mint_bg.Get());
                    st->rt->DrawRoundedRectangle(D2D1::RoundedRect(sr, 8.0f, 8.0f), br_mint.Get(), 1.0f);
                } else {
                    st->rt->FillRoundedRectangle(D2D1::RoundedRect(sr, 8.0f, 8.0f), br_card_hi.Get());
                    st->rt->DrawRoundedRectangle(D2D1::RoundedRect(sr, 8.0f, 8.0f), br_hair.Get(), 1.0f);
                }
                const auto& stg = stages[static_cast<size_t>(si)];
                st->rt->DrawTextW(stg.k, static_cast<UINT32>(std::wcslen(stg.k)), st->fmt_kicker.Get(),
                                  D2D1::RectF(sr.left + 10.0f, sr.top + 5.0f, sr.right - 8.0f, sr.top + 20.0f),
                                  br_muted.Get());
                st->rt->DrawTextW(stg.v, static_cast<UINT32>(std::wcslen(stg.v)), st->fmt_mono.Get(),
                                  D2D1::RectF(sr.left + 10.0f, sr.top + 21.0f, sr.right - 8.0f, sr.bottom - 5.0f),
                                  stg.tone == 2 ? br_mint.Get() : br_txt.Get());
                if (si < 3) {
                    draw_text_w(st, L"\u2192", st->fmt_card_title.Get(),
                                      D2D1::RectF(sr.right + 2.0f, sr.top, sr.right + gap_arr - 2.0f, sr.bottom),
                                      br_iris.Get());
                }
            }
            y += 78.0f;

            D2D1_RECT_F pin_r = D2D1::RectF(cx0, y, cx0 + cw, y + 108.0f);
            st->rt->FillRoundedRectangle(D2D1::RoundedRect(pin_r, 13.0f, 13.0f), br_surface.Get());
            ComPtr<ID2D1SolidColorBrush> br_pin_bdr;
            st->rt->CreateSolidColorBrush(col(win_style::iris, 0.45f), &br_pin_bdr);
            st->rt->DrawRoundedRectangle(D2D1::RoundedRect(pin_r, 13.0f, 13.0f), br_pin_bdr.Get(), 1.0f);
            draw_text_w(st, L"SESSION ACCESS PIN", st->fmt_kicker.Get(),
                              D2D1::RectF(pin_r.left + 16.0f, pin_r.top + 10.0f, pin_r.right - 16.0f, pin_r.top + 26.0f),
                              br_muted.Get());

            draw_pin_keys(st, pin_r.left + 16, pin_r.top + 36, 320,
                          br_deep.Get(), br_hair.Get(), br_txt.Get());
            draw_button(st, D2D1::RectF(pin_r.right - 210.0f, pin_r.top + 44.0f, pin_r.right - 116.0f, pin_r.top + 76.0f),
                        L"Copy PIN", ActionId::HostCopyPin, -1, 0);
            draw_button(st, D2D1::RectF(pin_r.right - 108.0f, pin_r.top + 44.0f, pin_r.right - 16.0f, pin_r.top + 76.0f),
                        L"Regenerate", ActionId::HostRegenPin, -1, 0);
            y += 122.0f;

            D2D1_RECT_F net_r = D2D1::RectF(cx0, y, cx0 + cw, y + 114.0f);
            st->rt->FillRoundedRectangle(D2D1::RoundedRect(net_r, 13.0f, 13.0f), br_surface.Get());
            st->rt->DrawRoundedRectangle(D2D1::RoundedRect(net_r, 13.0f, 13.0f), br_hair.Get(), 1.0f);
            auto ips = novadesk::get_local_lan_ips();
            std::string ip_line = "LAN IPs: ";
            if (ips.empty()) ip_line += "127.0.0.1";
            else {
                for (size_t i = 0; i < ips.size(); ++i) {
                    if (i) ip_line += ", ";
                    ip_line += ips[i];
                }
            }
            ip_line += "   |   Remote ID: " + st->local_rid;
            std::wstring wip = utf8_to_wide(ip_line);
            draw_text_w(st, L"NETWORK & TELEMETRY", st->fmt_kicker.Get(),
                              D2D1::RectF(net_r.left + 16.0f, net_r.top + 10.0f, net_r.right - 16.0f, net_r.top + 26.0f),
                              br_muted.Get());
            st->rt->DrawTextW(wip.c_str(), static_cast<UINT32>(wip.size()), st->fmt_mono.Get(),
                              D2D1::RectF(net_r.left + 16.0f, net_r.top + 32.0f, net_r.right - 16.0f, net_r.top + 54.0f),
                              br_txt.Get());
            std::string stats_line = "Status: Idle";
            if (host_running) {
                auto hst = st->host_engine->stats();
                if (hst.client_connected) {
                    char sb[192]{};
                    std::snprintf(sb, sizeof(sb),
                                  "Client: %s  |  %u FPS  |  Cap %.1fms  |  Enc %.1fms (%s)  |  %.1f Mbps",
                                  hst.client_addr.c_str(), hst.current_fps,
                                  hst.capture_us / 1000.0, hst.encode_us / 1000.0,
                                  hst.encoder_name.c_str(), hst.bitrate_kbps / 1000.0);
                    stats_line = sb;
                } else {
                    stats_line = "Listening on TCP 47989 / UDP 47990 \u00B7 Waiting for client...";
                }
            }
            std::wstring wst = utf8_to_wide(stats_line);
            st->rt->DrawTextW(wst.c_str(), static_cast<UINT32>(wst.size()), st->fmt_small.Get(),
                              D2D1::RectF(net_r.left + 16.0f, net_r.top + 62.0f, net_r.right - 16.0f, net_r.bottom - 12.0f),
                              host_running ? br_mint.Get() : br_sec.Get());
            y += 128.0f;

            D2D1_RECT_F drv_r = D2D1::RectF(cx0, y, cx0 + cw, y + 140.0f);
            st->rt->FillRoundedRectangle(D2D1::RoundedRect(drv_r, 13.0f, 13.0f), br_surface.Get());
            st->rt->DrawRoundedRectangle(D2D1::RoundedRect(drv_r, 13.0f, 13.0f), br_hair.Get(), 1.0f);
            draw_text_w(st, L"GAMEPAD & USB DRIVERS", st->fmt_kicker.Get(),
                              D2D1::RectF(drv_r.left + 16.0f, drv_r.top + 10.0f, drv_r.right - 16.0f, drv_r.top + 26.0f),
                              br_muted.Get());

            float r1y = drv_r.top + 36.0f;
            draw_text_w(st, L"usbip-win2 (DualSense Full Features)", st->fmt_body.Get(),
                              D2D1::RectF(drv_r.left + 16.0f, r1y, drv_r.right - 250.0f, r1y + 28.0f), br_txt.Get());
            D2D1_RECT_F b1r = D2D1::RectF(drv_r.right - 240.0f, r1y + 2.0f, drv_r.right - 140.0f, r1y + 26.0f);
            st->rt->FillRoundedRectangle(D2D1::RoundedRect(b1r, 10.0f, 10.0f),
                                         st->drv_status.usbip_win2_installed ? br_mint_bg.Get() : br_pill.Get());
            st->rt->DrawTextW(st->drv_status.usbip_win2_installed ? L"Installed" : L"Not Installed",
                              st->drv_status.usbip_win2_installed ? 9 : 13, st->fmt_btn.Get(), b1r,
                              st->drv_status.usbip_win2_installed ? br_mint.Get() : br_sec.Get());
            const wchar_t* usbip_btn_lbl = !st->bundled_usbip_installer.empty()
                ? (st->drv_status.usbip_win2_installed ? L"Reinstall" : L"Install")
                : L"Get Driver";
            int usbip_btn_style = (!st->bundled_usbip_installer.empty() && !st->drv_status.usbip_win2_installed) ? 1 : 0;
            draw_button(st, D2D1::RectF(drv_r.right - 130.0f, r1y, drv_r.right - 16.0f, r1y + 28.0f),
                        usbip_btn_lbl, ActionId::HostDownloadUsbip, -1, usbip_btn_style);

            float r2y = drv_r.top + 78.0f;
            draw_text_w(st, L"ViGEmBus (Xbox / DS4 Virtual Pad)", st->fmt_body.Get(),
                        D2D1::RectF(drv_r.left + 16.0f, r2y, drv_r.right - 250.0f, r2y + 28.0f), br_txt.Get());
            D2D1_RECT_F b2r = D2D1::RectF(drv_r.right - 240.0f, r2y + 2.0f, drv_r.right - 140.0f, r2y + 26.0f);
            st->rt->FillRoundedRectangle(D2D1::RoundedRect(b2r, 10.0f, 10.0f),
                                         st->drv_status.vigem_installed ? br_mint_bg.Get() : br_pill.Get());
            draw_text_w(st, st->drv_status.vigem_installed ? L"Installed" : L"Not Installed",
                        st->fmt_btn.Get(), b2r,
                        st->drv_status.vigem_installed ? br_mint.Get() : br_sec.Get());
            const wchar_t* vigem_btn_lbl = !st->bundled_vigem_installer.empty()
                ? (st->drv_status.vigem_installed ? L"Reinstall" : L"Install")
                : L"Get Driver";
            int vigem_btn_style = (!st->bundled_vigem_installer.empty() && !st->drv_status.vigem_installed) ? 1 : 0;
            draw_button(st, D2D1::RectF(drv_r.right - 130.0f, r2y, drv_r.right - 16.0f, r2y + 28.0f),
                        vigem_btn_lbl, ActionId::HostDownloadVigem, -1, vigem_btn_style);
            y += 154.0f;

            auto trusted = novadesk::list_trusted_clients();
            D2D1_RECT_F tr_r = D2D1::RectF(cx0, y, cx0 + cw, y + 96.0f);
            st->rt->FillRoundedRectangle(D2D1::RoundedRect(tr_r, 13.0f, 13.0f), br_surface.Get());
            st->rt->DrawRoundedRectangle(D2D1::RoundedRect(tr_r, 13.0f, 13.0f), br_hair.Get(), 1.0f);
            std::wstring tr_hdr = L"PAIRED CLIENTS (" + std::to_wstring(trusted.size()) + L")";
            st->rt->DrawTextW(tr_hdr.c_str(), static_cast<UINT32>(tr_hdr.size()), st->fmt_kicker.Get(),
                              D2D1::RectF(tr_r.left + 16.0f, tr_r.top + 10.0f, tr_r.right - 130.0f, tr_r.top + 28.0f),
                              br_muted.Get());
            draw_button(st, D2D1::RectF(tr_r.right - 116.0f, tr_r.top + 12.0f, tr_r.right - 16.0f, tr_r.top + 40.0f),
                        L"Revoke All", ActionId::HostRevokeAll, -1, 2, !trusted.empty());
            std::string names;
            for (size_t i = 0; i < trusted.size() && i < 4; ++i) {
                if (i) names += " \u00B7 ";
                names += trusted[i].client_name.empty() ? trusted[i].client_id : trusted[i].client_name;
            }
            if (names.empty()) names = "No paired devices yet. Clients that connect with PIN will appear here.";
            std::wstring wnames = utf8_to_wide(names);
            st->rt->DrawTextW(wnames.c_str(), static_cast<UINT32>(wnames.size()), st->fmt_small.Get(),
                              D2D1::RectF(tr_r.left + 16.0f, tr_r.top + 44.0f, tr_r.right - 16.0f, tr_r.bottom - 10.0f),
                              br_sec.Get());
            y += 110.0f;
        } else if (st->page == NavPage::Relay) {
            draw_text_w(st, L"Remote Relay & USB/IP", st->fmt_title.Get(),
                              D2D1::RectF(cx0, y, cx0 + cw, y + 32.0f), br_txt.Get());
            y += 46.0f;

            D2D1_RECT_F id_r = D2D1::RectF(cx0, y, cx0 + cw, y + 86.0f);
            st->rt->FillRoundedRectangle(D2D1::RoundedRect(id_r, 13.0f, 13.0f), br_surface.Get());
            st->rt->DrawRoundedRectangle(D2D1::RoundedRect(id_r, 13.0f, 13.0f), br_hair.Get(), 1.0f);
            draw_text_w(st, L"LOCAL REMOTE ID", st->fmt_kicker.Get(),
                              D2D1::RectF(id_r.left + 16.0f, id_r.top + 10.0f, id_r.right - 130.0f, id_r.top + 26.0f),
                              br_muted.Get());
            std::wstring relay_rid = utf8_to_wide(st->local_rid);
            st->rt->DrawTextW(relay_rid.c_str(), static_cast<UINT32>(relay_rid.size()), st->fmt_pin.Get(),
                              D2D1::RectF(id_r.left + 16.0f, id_r.top + 32.0f, id_r.left + 210.0f, id_r.top + 68.0f),
                              br_txt.Get());
            draw_button(st, D2D1::RectF(id_r.right - 116.0f, id_r.top + 28.0f, id_r.right - 16.0f, id_r.top + 60.0f),
                        L"Copy ID", ActionId::RelayCopyId, -1, 0);
            y += 100.0f;

            D2D1_RECT_F rc_r = D2D1::RectF(cx0, y, cx0 + cw, y + 112.0f);
            st->rt->FillRoundedRectangle(D2D1::RoundedRect(rc_r, 13.0f, 13.0f), br_surface.Get());
            st->rt->DrawRoundedRectangle(D2D1::RoundedRect(rc_r, 13.0f, 13.0f), br_hair.Get(), 1.0f);
            draw_text_w(st, L"WAN / RELAY DIRECT CONNECT", st->fmt_kicker.Get(),
                              D2D1::RectF(rc_r.left + 16.0f, rc_r.top + 10.0f, rc_r.right - 16.0f, rc_r.top + 26.0f),
                              br_muted.Get());
            float rx0 = rc_r.left + 16.0f;
            float ry0 = rc_r.top + 54.0f;
            float r_pin_w = 110.0f;
            float r_port_w = 80.0f;
            float r_btn_w = 114.0f;
            float r_host_w = std::max(120.0f, cw - 32.0f - r_pin_w - r_port_w - r_btn_w - 30.0f);

            draw_text_field(st, TextFieldId::RelayHost, rx0, ry0, r_host_w, 32.0f,
                            L"WAN IP / Relay Host", L"Target IP / Relay Endpoint");
            float rx1 = rx0 + r_host_w + 10.0f;
            draw_text_field(st, TextFieldId::RelayPort, rx1, ry0, r_port_w, 32.0f,
                            L"47989", L"Port");
            float rx2 = rx1 + r_port_w + 10.0f;
            draw_text_field(st, TextFieldId::RelayPin, rx2, ry0, r_pin_w, 32.0f,
                            L"6-digit PIN", L"PIN");
            draw_button(st, D2D1::RectF(rx2 + r_pin_w + 10.0f, ry0, rx2 + r_pin_w + 10.0f + r_btn_w, ry0 + 32.0f),
                        L"Connect", ActionId::RelayConnect, -1, 1);
            y += 126.0f;

            D2D1_RECT_F ur_r = D2D1::RectF(cx0, y, cx0 + cw, y + 102.0f);
            st->rt->FillRoundedRectangle(D2D1::RoundedRect(ur_r, 13.0f, 13.0f), br_surface.Get());
            st->rt->DrawRoundedRectangle(D2D1::RoundedRect(ur_r, 13.0f, 13.0f), br_hair.Get(), 1.0f);
            draw_text_w(st, L"ENCRYPTED USB/IP TUNNEL BRIDGE", st->fmt_kicker.Get(),
                              D2D1::RectF(ur_r.left + 16.0f, ur_r.top + 10.0f, ur_r.right - 16.0f, ur_r.top + 26.0f),
                              br_muted.Get());
            std::wstring uinfo = st->relay_usbip_listening
                ? (L"Listening on 127.0.0.1:" + std::to_wstring(st->relay_usbip_port) +
                   L" \u00B7 Channels: " + std::to_wstring(st->host_engine ? st->host_engine->usbip_tunnel().active_channel_count() : 0))
                : L"Tunnel idle. Start Host to expose encrypted USB/IP forwarding on 127.0.0.1:3240.";
            st->rt->DrawTextW(uinfo.c_str(), static_cast<UINT32>(uinfo.size()), st->fmt_small.Get(),
                              D2D1::RectF(ur_r.left + 16.0f, ur_r.top + 38.0f, ur_r.right - 170.0f, ur_r.bottom - 14.0f),
                              st->relay_usbip_listening ? br_mint.Get() : br_sec.Get());
            draw_button(st, D2D1::RectF(ur_r.right - 156.0f, ur_r.top + 42.0f, ur_r.right - 16.0f, ur_r.top + 74.0f),
                        st->relay_usbip_listening ? L"Stop Tunnel" : L"Start Listener",
                        ActionId::RelayToggleUsbip, -1, st->relay_usbip_listening ? 2 : 0, host_running);
            y += 116.0f;
        } else if (st->page == NavPage::Transfers) {
            draw_text_w(st, L"File Transfers", st->fmt_title.Get(),
                              D2D1::RectF(cx0, y, cx0 + 220.0f, y + 32.0f), br_txt.Get());
            draw_button(st, D2D1::RectF(cx0 + cw - 252.0f, y, cx0 + cw - 122.0f, y + 32.0f),
                        L"Open Downloads", ActionId::TransfersOpenDir, -1, 0);
            draw_button(st, D2D1::RectF(cx0 + cw - 114.0f, y, cx0 + cw, y + 32.0f),
                        L"Send File...", ActionId::TransfersSendFile, -1, 1);
            y += 48.0f;

            std::lock_guard<std::mutex> lk(st->tx_mu);
            if (st->transfers.empty()) {
                D2D1_RECT_F er = D2D1::RectF(cx0, y, cx0 + cw, y + 100.0f);
                st->rt->FillRoundedRectangle(D2D1::RoundedRect(er, 13.0f, 13.0f), br_surface.Get());
                st->rt->DrawRoundedRectangle(D2D1::RoundedRect(er, 13.0f, 13.0f), br_hair.Get(), 1.0f);
                draw_text_w(st, L"No transfers yet. Drop files onto the Transfers drawer or click Send File...",
                            st->fmt_btn.Get(), er, br_sec.Get());
                y += 116.0f;
            } else {
                for (size_t i = 0; i < st->transfers.size(); ++i) {
                    const auto& t = st->transfers[i];
                    D2D1_RECT_F tr = D2D1::RectF(cx0, y, cx0 + cw, y + 60.0f);
                    st->rt->FillRoundedRectangle(D2D1::RoundedRect(tr, 11.0f, 11.0f), br_surface.Get());
                    st->rt->DrawRoundedRectangle(D2D1::RoundedRect(tr, 11.0f, 11.0f), br_hair.Get(), 1.0f);
                    std::wstring fn = utf8_to_wide((t.incoming ? "Incoming: " : "Outgoing: ") + t.filename);
                    st->rt->DrawTextW(fn.c_str(), static_cast<UINT32>(fn.size()), st->fmt_body.Get(),
                                      D2D1::RectF(tr.left + 14.0f, tr.top + 8.0f, tr.right - 120.0f, tr.top + 30.0f),
                                      br_txt.Get());
                    std::string meta = t.failed ? "Failed" : (format_bytes(t.bytes_done) + " / " + format_bytes(t.total_bytes));
                    std::wstring wm = utf8_to_wide(meta);
                    st->rt->DrawTextW(wm.c_str(), static_cast<UINT32>(wm.size()), st->fmt_mono.Get(),
                                      D2D1::RectF(tr.left + 14.0f, tr.top + 30.0f, tr.right - 120.0f, tr.bottom - 8.0f),
                                      t.completed ? br_mint.Get() : br_sec.Get());
                    if (t.completed && !t.full_path.empty()) {
                        draw_button(st, D2D1::RectF(tr.right - 96.0f, tr.top + 14.0f, tr.right - 14.0f, tr.bottom - 14.0f),
                                    L"Show File", ActionId::TransferOpen, static_cast<int>(i), 0);
                    }
                    y += 68.0f;
                }
            }
        } else if (st->page == NavPage::Settings) {
            draw_text_w(st, L"Settings", st->fmt_title.Get(),
                              D2D1::RectF(cx0, y, cx0 + 200.0f, y + 32.0f), br_txt.Get());
            y += 46.0f;

            D2D1_RECT_F sr = D2D1::RectF(cx0, y, cx0 + cw, y + 340.0f);
            st->rt->FillRoundedRectangle(D2D1::RoundedRect(sr, 13.0f, 13.0f), br_surface.Get());
            st->rt->DrawRoundedRectangle(D2D1::RoundedRect(sr, 13.0f, 13.0f), br_hair.Get(), 1.0f);

            auto row_label = [&](float ry, const wchar_t* lbl) {
                st->rt->DrawTextW(lbl, static_cast<UINT32>(std::wcslen(lbl)), st->fmt_body.Get(),
                                  D2D1::RectF(sr.left + 18.0f, ry, sr.left + 190.0f, ry + 30.0f), br_sec.Get());
            };
            float rx = sr.left + 200.0f;
            float ry = sr.top + 18.0f;

            row_label(ry, L"Target FPS");
            draw_button(st, D2D1::RectF(rx, ry, rx + 68.0f, ry + 30.0f), L"30 FPS", ActionId::SetFps30, -1, st->pref_fps == 30 ? 3 : 0);
            draw_button(st, D2D1::RectF(rx + 76.0f, ry, rx + 144.0f, ry + 30.0f), L"60 FPS", ActionId::SetFps60, -1, st->pref_fps == 60 ? 3 : 0);
            draw_button(st, D2D1::RectF(rx + 152.0f, ry, rx + 226.0f, ry + 30.0f), L"120 FPS", ActionId::SetFps120, -1, st->pref_fps == 120 ? 3 : 0);
            ry += 44.0f;

            row_label(ry, L"Stream Bitrate");
            draw_button(st, D2D1::RectF(rx, ry, rx + 68.0f, ry + 30.0f), L"8 Mbps", ActionId::SetBitrate8, -1, st->pref_bitrate_kbps == 8000 ? 3 : 0);
            draw_button(st, D2D1::RectF(rx + 76.0f, ry, rx + 148.0f, ry + 30.0f), L"15 Mbps", ActionId::SetBitrate15, -1, st->pref_bitrate_kbps == 15000 ? 3 : 0);
            draw_button(st, D2D1::RectF(rx + 156.0f, ry, rx + 228.0f, ry + 30.0f), L"35 Mbps", ActionId::SetBitrate35, -1, st->pref_bitrate_kbps == 35000 ? 3 : 0);
            draw_button(st, D2D1::RectF(rx + 236.0f, ry, rx + 308.0f, ry + 30.0f), L"60 Mbps", ActionId::SetBitrate60, -1, st->pref_bitrate_kbps == 60000 ? 3 : 0);
            ry += 44.0f;

        // Codec
        row_label(ry, L"Video Codec");
        draw_button(st, D2D1::RectF(rx, ry, rx + 102.0f, ry + 30.0f), L"H.264 HW", ActionId::SetCodecH264, -1,
                    st->pref_codec == novadesk::VideoCodec::H264 ? 3 : 0);
        draw_button(st, D2D1::RectF(rx + 110.0f, ry, rx + 212.0f, ry + 30.0f), L"HEVC HW", ActionId::SetCodecHevc, -1,
                    st->pref_codec == novadesk::VideoCodec::HEVC ? 3 : 0);
        ry += 44.0f;

        // Audio
        row_label(ry, L"Remote Audio");
        draw_button(st, D2D1::RectF(rx, ry, rx + 130.0f, ry + 30.0f),
                    st->pref_audio ? L"Enabled" : L"Disabled", ActionId::ToggleAudio, -1, st->pref_audio ? 3 : 0);
        ry += 44.0f;

        // Encryption
        row_label(ry, L"E2EE Encryption");
        draw_button(st, D2D1::RectF(rx, ry, rx + 180.0f, ry + 30.0f),
                    st->pref_encrypt ? L"ChaCha20-Poly1305" : L"Disabled",
                    ActionId::ToggleEncrypt, -1, st->pref_encrypt ? 3 : 2);
        ry += 44.0f;

        // Immersive Mode
        row_label(ry, L"Immersive Mode");
        draw_button(st, D2D1::RectF(rx, ry, rx + 190.0f, ry + 30.0f),
                    st->pref_immersive ? L"Enabled (Alt+Tab/Win)" : L"Disabled",
                    ActionId::ToggleImmersive, -1, st->pref_immersive ? 3 : 0);
        ry += 44.0f;

        // Autostart
        row_label(ry, L"Autostart with Windows");
        draw_button(st, D2D1::RectF(rx, ry, rx + 130.0f, ry + 30.0f),
                    st->pref_autostart ? L"Enabled" : L"Disabled",
                    ActionId::ToggleAutostart, -1, st->pref_autostart ? 3 : 0);

        y += 356.0f;

        // Session shortcuts & floating HUD quick reference
        D2D1_RECT_F scr = D2D1::RectF(cx0, y, cx0 + cw, y + 197.0f);
        st->rt->FillRoundedRectangle(D2D1::RoundedRect(scr, 13.0f, 13.0f), br_surface.Get());
        st->rt->DrawRoundedRectangle(D2D1::RoundedRect(scr, 13.0f, 13.0f), br_hair.Get(), 1.0f);
        draw_text_w(st, L"SESSION SHORTCUTS & FLOATING HUD", st->fmt_kicker.Get(),
                          D2D1::RectF(scr.left + 18.0f, scr.top + 12.0f, scr.right - 18.0f, scr.top + 30.0f),
                          br_muted.Get());

        struct ShortcutRow {
            const wchar_t* keys;
            const wchar_t* desc;
        };
        const ShortcutRow kShortcuts[6] = {
            {L"F11 / Ctrl+Alt+F / Ctrl+Alt+Enter", L"Toggle Fullscreen"},
            {L"Ctrl+Alt+I", L"Toggle Immersive Mode (Alt+Tab, Win -> Remote)"},
            {L"Ctrl+Alt+H", L"Compress / Expand HUD Pill (Favicon)"},
            {L"Drag HUD or Favicon", L"Move Anywhere on Screen"},
            {L"Ctrl+Alt+G", L"Toggle Game Mode (Raw Mouse)"},
            {L"Ctrl+Alt+M / Ctrl+Alt+Q", L"Mute Audio / Disconnect"},
        };
            float sy = scr.top + 38.0f;
            for (const auto& sc : kShortcuts) {
                st->rt->DrawTextW(sc.keys, static_cast<UINT32>(std::wcslen(sc.keys)), st->fmt_mono.Get(),
                                  D2D1::RectF(scr.left + 18.0f, sy, scr.left + 266.0f, sy + 22.0f),
                                  br_iris.Get());
                st->rt->DrawTextW(sc.desc, static_cast<UINT32>(std::wcslen(sc.desc)), st->fmt_small.Get(),
                                  D2D1::RectF(scr.left + 274.0f, sy, scr.right - 18.0f, sy + 22.0f),
                                  br_sec.Get());
                sy += 25.0f;
            }
            y += 213.0f;
        }

        st->center_content_h = std::max(body_h, (y - body_top + st->center_scroll_y) + 24.0f);
        clip_hits(st, first_page_hit, body_top, body_top + body_h);
        st->rt->PopAxisAlignedClip();
    }

    // =========================================================================
    // 4. OPTIONAL PIN MODAL OVERLAY (when connecting to unpaired device)
    // =========================================================================
    if (st->pin_modal_open) {
        // Block background hits while the modal is open
        st->hits.clear();

        ComPtr<ID2D1SolidColorBrush> br_scrim;
        st->rt->CreateSolidColorBrush(col(0x05070B, 0.72f), &br_scrim);
        st->rt->FillRectangle(D2D1::RectF(0, 0, W, H), br_scrim.Get());

        D2D1_RECT_F mr = D2D1::RectF((W - 360.0f) * 0.5f, (H - 204.0f) * 0.5f,
                                     (W + 360.0f) * 0.5f, (H + 204.0f) * 0.5f);
        st->rt->FillRoundedRectangle(D2D1::RoundedRect(mr, 14.0f, 14.0f), br_surface.Get());
        ComPtr<ID2D1SolidColorBrush> br_mbdr, br_err;
        st->rt->CreateSolidColorBrush(col(win_style::mint, 0.55f), &br_mbdr);
        st->rt->CreateSolidColorBrush(col(0xF87171, 1.0f), &br_err);
        st->rt->DrawRoundedRectangle(D2D1::RoundedRect(mr, 14.0f, 14.0f), br_mbdr.Get(), 1.2f);

        std::wstring mtitle = utf8_to_wide("Pair with " + st->pin_modal_target.hostname);
        st->rt->DrawTextW(mtitle.c_str(), static_cast<UINT32>(mtitle.size()), st->fmt_card_title.Get(),
                          D2D1::RectF(mr.left + 20.0f, mr.top + 16.0f, mr.right - 20.0f, mr.top + 42.0f),
                          br_txt.Get());
        std::wstring msub = utf8_to_wide(st->pin_modal_target.ip + ":" + std::to_string(st->pin_modal_target.port));
        st->rt->DrawTextW(msub.c_str(), static_cast<UINT32>(msub.size()), st->fmt_small.Get(),
                          D2D1::RectF(mr.left + 20.0f, mr.top + 42.0f, mr.right - 20.0f, mr.top + 60.0f),
                          br_sec.Get());

        draw_text_field(st, TextFieldId::ModalPin, mr.left + 20.0f, mr.top + 74.0f, 320.0f, 38.0f,
                        L"Enter 6-digit PIN", nullptr, true);

        if (!st->pin_modal_error.empty()) {
            std::wstring werr = utf8_to_wide(st->pin_modal_error);
            st->rt->DrawTextW(werr.c_str(), static_cast<UINT32>(werr.size()), st->fmt_small.Get(),
                              D2D1::RectF(mr.left + 20.0f, mr.top + 118.0f, mr.right - 20.0f, mr.top + 140.0f),
                              br_err.Get());
        } else {
            draw_text_w(st, L"Type the 6-digit code shown on the remote host", st->fmt_small.Get(),
                              D2D1::RectF(mr.left + 20.0f, mr.top + 118.0f, mr.right - 20.0f, mr.top + 140.0f),
                              br_muted.Get());
        }

        draw_button(st, D2D1::RectF(mr.left + 20.0f, mr.bottom - 50.0f, mr.left + 172.0f, mr.bottom - 18.0f),
                    L"Cancel", ActionId::PinModalCancel, -1, 0);
        draw_button(st, D2D1::RectF(mr.right - 172.0f, mr.bottom - 50.0f, mr.right - 20.0f, mr.bottom - 18.0f),
                    L"Connect", ActionId::PinModalConnect, -1, 1);
    }

    // =========================================================================
    // 5. BOTTOM TELEMETRY BAR
    // =========================================================================
    D2D1_RECT_F bbar = D2D1::RectF(0, H - kBottomBarH, W, H);
    st->rt->FillRectangle(bbar, br_sidebar.Get());
    st->rt->DrawLine(D2D1::Point2F(0, H - kBottomBarH), D2D1::Point2F(W, H - kBottomBarH), br_hair.Get(), 1.0f);
    st->rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(18.0f, H - kBottomBarH * 0.5f), 3.5f, 3.5f),
                        host_running ? br_mint.Get() : br_muted.Get());
    std::string bar_left = get_bottom_status(st);
    std::wstring wleft = utf8_to_wide(bar_left);
    st->rt->DrawTextW(wleft.c_str(), static_cast<UINT32>(wleft.size()), st->fmt_mono.Get(),
                      D2D1::RectF(28.0f, H - kBottomBarH, W * 0.45f, H), br_sec.Get());
    draw_text_w(st, st->pref_encrypt ? L"Encryption enabled" : L"Encryption off",
                st->fmt_btn.Get(), D2D1::RectF(W * 0.46f, H - kBottomBarH, W * 0.70f, H),
                st->pref_encrypt ? br_sec.Get() : br_error.Get());
    std::wstring wright = std::to_wstring(online) + L" online \u00B7 v2.0";
    ComPtr<IDWriteTextLayout> rlay;
    if (st->dwrite && SUCCEEDED(st->dwrite->CreateTextLayout(
            wright.c_str(), static_cast<UINT32>(wright.size()), st->fmt_mono.Get(), 200.0f, kBottomBarH, &rlay))) {
        rlay->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
        st->rt->DrawTextLayout(D2D1::Point2F(W - 214.0f, H - kBottomBarH), rlay.Get(), br_muted.Get());
    }

    HRESULT hr = st->rt->EndDraw();
    if (hr == D2DERR_RECREATE_TARGET) {
        st->rt.Reset();
        st->bmp_cache.clear();
    }
}

void trigger_card_connect(AppState* st, const DeviceCardModel& card, const std::string& send_file = "") {
    if (!card.token.empty()) {
        start_client_connection(st, card.ip, card.port, "", card.token, card.host_id, card.hostname, send_file);
        return;
    }
    novadesk::SavedDevice saved;
    if ((!card.host_id.empty() && novadesk::find_saved_device(card.host_id, saved)) ||
        novadesk::find_saved_device(card.ip, saved)) {
        if (!saved.token.empty()) {
            start_client_connection(st, card.ip, card.port, "", saved.token, card.host_id, card.hostname, send_file);
            return;
        }
    }
    st->pin_modal_open = true;
    st->pin_modal_target = card;
    st->pin_modal_error.clear();
    st->pending_send_file = send_file;
    st->field_text[static_cast<size_t>(TextFieldId::ModalPin)].clear();
    focus_text_field(st, TextFieldId::ModalPin);
    SetFocus(st->hwnd);
    InvalidateRect(st->hwnd, nullptr, FALSE);
}

void execute_hit(AppState* st, const HitTarget& hit) {
    const auto previous_fps = st->pref_fps;
    const auto previous_rate = st->pref_bitrate_kbps;
    const auto previous_codec = st->pref_codec;
    switch (hit.action) {
        case ActionId::FocusField: focus_text_field(st, static_cast<TextFieldId>(hit.index)); break;
        case ActionId::NavDevices: st->page = NavPage::Devices; st->center_scroll_y = 0.0f; break;
        case ActionId::NavHost:
            st->page = NavPage::Host;
            st->center_scroll_y = 0.0f;
            st->drv_status = novadesk::WinGamepadHost::query_driver_status();
            st->last_drv_query_ts = std::chrono::steady_clock::now();
            break;
        case ActionId::NavRelay: st->page = NavPage::Relay; st->center_scroll_y = 0.0f; break;
        case ActionId::NavTransfers:
            st->page = NavPage::Transfers;
            st->drawer_open = false;
            st->center_scroll_y = 0;
            break;
        case ActionId::NavSettings: st->page = NavPage::Settings; st->center_scroll_y = 0.0f; break;
        case ActionId::ToggleDrawer:
            st->drawer_open = !st->drawer_open;
            st->center_scroll_y = 0;
            break;
        case ActionId::ApplyPreset: {
            if (hit.index < 0 || hit.index >= static_cast<int>(std::size(kProfiles))) break;
            const auto& tile = kProfiles[hit.index];
            const auto config = windows_profile(tile.preset);
            st->active_hub_preset = tile.preset;
            st->pref_fps = config.target_fps;
            st->pref_bitrate_kbps = config.bitrate_kbps;
            st->pref_codec = config.video_codec;
            const auto summary = std::wstring(tile.title) + L"  \u00B7  " + profile_summary(config);
            set_bottom_status(st, wide_to_utf8(summary + L"  \u00B7  SDR 4:2:0"));
            break;
        }
        case ActionId::ScanLan:
            st->scanner.send_probe();
            set_bottom_status(st, "Scanning LAN for RaguDesk hosts...");
            break;
        case ActionId::TopQuit:
            st->exiting = true;
            DestroyWindow(st->hwnd);
            return;

        case ActionId::FilterAll: st->filter = DeviceFilter::All; st->center_scroll_y = 0.0f; break;
        case ActionId::FilterOnline: st->filter = DeviceFilter::Online; st->center_scroll_y = 0.0f; break;
        case ActionId::FilterLan: st->filter = DeviceFilter::Lan; st->center_scroll_y = 0.0f; break;
        case ActionId::FilterRemote: st->filter = DeviceFilter::Remote; st->center_scroll_y = 0.0f; break;

        case ActionId::QuickConnectGo: {
            std::string h = get_field_utf8(st, TextFieldId::QcHost);
            std::string p_str = get_field_utf8(st, TextFieldId::QcPort);
            std::string pin = get_field_utf8(st, TextFieldId::QcPin);
            uint16_t port = static_cast<uint16_t>(p_str.empty() ? novadesk::kControlPort : std::atoi(p_str.c_str()));
            if (h.empty()) {
                set_bottom_status(st, "Enter a host address or remote ID");
                break;
            }
            if (lower_ascii(h).rfind("rd-", 0) == 0) {
                auto relay = get_field_utf8(st, TextFieldId::RelayHost);
                if (auto slash = relay.find('/'); slash != std::string::npos) relay.resize(slash);
                if (relay.empty() || lower_ascii(relay).rfind("rd-", 0) == 0) {
                    set_bottom_status(st, "Enter a relay server in WAN Relay to use a remote ID");
                    break;
                }
                start_client_connection(st, relay, port, pin, "", h, h, "", relay, h);
                break;
            }
            std::string tok;
            if (pin.empty()) {
                novadesk::SavedDevice sd;
                if (novadesk::find_saved_device(h, sd)) tok = sd.token;
            }
            start_client_connection(st, h, port, pin, tok, "", h);
            break;
        }
        case ActionId::CardConnect:
            if (hit.index >= 0 && static_cast<size_t>(hit.index) < st->visible_cards.size()) {
                trigger_card_connect(st, st->visible_cards[static_cast<size_t>(hit.index)]);
            }
            break;
        case ActionId::CardFiles:
            if (hit.index >= 0 && static_cast<size_t>(hit.index) < st->visible_cards.size()) {
                std::string fpath = browse_open_file(st->hwnd);
                if (!fpath.empty()) {
                    trigger_card_connect(st, st->visible_cards[static_cast<size_t>(hit.index)], fpath);
                }
            }
            break;
        case ActionId::CardWake:
            if (hit.index >= 0 && static_cast<size_t>(hit.index) < st->visible_cards.size()) {
                const auto& c = st->visible_cards[static_cast<size_t>(hit.index)];
                bool ok = novadesk::send_wake_on_lan(c.mac_address);
                set_bottom_status(st, ok ? ("Sent Wake-on-LAN magic packet to " + c.hostname)
                                         : "Failed to send Wake-on-LAN packet");
            }
            break;
        case ActionId::CardRemove:
            if (hit.index >= 0 && static_cast<size_t>(hit.index) < st->visible_cards.size()) {
                const auto& c = st->visible_cards[static_cast<size_t>(hit.index)];
                novadesk::remove_saved_device(c.host_id.empty() ? c.ip : c.host_id);
                set_bottom_status(st, "Removed saved device " + c.hostname);
            }
            break;
        case ActionId::PinModalCancel:
            st->pin_modal_open = false;
            st->pin_modal_error.clear();
            st->pending_send_file.clear();
            st->focused_field = TextFieldId::None;
            break;
        case ActionId::PinModalConnect: {
            std::string pin = get_field_utf8(st, TextFieldId::ModalPin);
            while (!pin.empty() && std::isspace(static_cast<unsigned char>(pin.back()))) pin.pop_back();
            while (!pin.empty() && std::isspace(static_cast<unsigned char>(pin.front()))) pin.erase(pin.begin());
            if (pin.empty()) {
                st->pin_modal_error = "Enter the 6-digit PIN shown on the host";
                focus_text_field(st, TextFieldId::ModalPin);
                break;
            }
            auto target = st->pin_modal_target;
            auto send_f = st->pending_send_file;
            st->pin_modal_open = false;
            st->pin_modal_error.clear();
            st->pending_send_file.clear();
            st->focused_field = TextFieldId::None;
            start_client_connection(st, target.ip, target.port, pin, "", target.host_id, target.hostname, send_f);
            break;
        }
        case ActionId::HostToggleStart:
            start_or_stop_host(st);
            break;
        case ActionId::HostCopyPin: {
            std::string pin = (st->host_engine && st->host_engine->is_running())
                ? st->host_engine->pin() : st->host_pin;
            copy_text_to_clipboard(st->hwnd, pin);
            set_bottom_status(st, "Host PIN copied to clipboard");
            break;
        }
        case ActionId::HostRegenPin:
            st->host_pin = novadesk::generate_random_pin();
            novadesk::save_host_pin(st->host_pin);
            if (st->host_engine && st->host_engine->is_running()) {
                st->host_engine->set_pin(st->host_pin);
            }
            set_bottom_status(st, "Generated new host PIN");
            break;
        case ActionId::HostRevokeAll:
            if (st->host_engine) st->host_engine->revoke_trusted_clients();
            else novadesk::clear_trusted_clients();
            set_bottom_status(st, "Revoked all paired clients");
            break;
        case ActionId::HostDownloadUsbip:
            if (!st->bundled_usbip_installer.empty()) {
                ShellExecuteW(st->hwnd, L"runas", st->bundled_usbip_installer.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                set_bottom_status(st, "Launching bundled usbip-win2 installer...");
            } else {
                open_url_in_browser(L"https://github.com/vadimgrn/usbip-win2/releases/latest");
            }
            break;
        case ActionId::HostDownloadVigem:
            if (!st->bundled_vigem_installer.empty()) {
                ShellExecuteW(st->hwnd, L"runas", st->bundled_vigem_installer.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                set_bottom_status(st, "Launching bundled ViGEmBus installer...");
            } else {
                open_url_in_browser(L"https://github.com/nefarius/ViGEmBus/releases/latest");
            }
            break;
        case ActionId::RelayCopyId:
        case ActionId::DrawerCopyId:
            copy_text_to_clipboard(st->hwnd, st->local_rid);
            st->copy_feedback_ts = std::chrono::steady_clock::now();
            set_bottom_status(st, "Remote ID copied to clipboard");
            break;
        case ActionId::RelayConnect: {
            std::string h = get_field_utf8(st, TextFieldId::RelayHost);
            std::string p_str = get_field_utf8(st, TextFieldId::RelayPort);
            std::string pin = get_field_utf8(st, TextFieldId::RelayPin);
            uint16_t port = static_cast<uint16_t>(p_str.empty() ? novadesk::kControlPort : std::atoi(p_str.c_str()));
            if (!h.empty()) {
                size_t slash = h.find('/');
                if (slash != std::string::npos && slash + 1 < h.size()) {
                    std::string rspec = h.substr(0, slash);
                    std::string rid = h.substr(slash + 1);
                    start_client_connection(st, rspec, port, pin, "", rid, rid, "", rspec, rid);
                } else {
                    start_client_connection(st, h, port, pin, "", "", h);
                }
            }
            break;
        }
        case ActionId::RelayToggleUsbip:
            if (st->host_engine && st->host_engine->is_running()) {
                auto& tun = st->host_engine->usbip_tunnel();
                if (st->relay_usbip_listening) {
                    tun.stop_local_listener();
                    st->relay_usbip_listening = false;
                    st->relay_usbip_port = 0;
                    set_bottom_status(st, "USB/IP tunnel listener stopped");
                } else {
                    if (tun.start_local_listener(novadesk::kDefaultUsbIpPort, novadesk::kDefaultUsbIpPort, "127.0.0.1")) {
                        st->relay_usbip_listening = true;
                        st->relay_usbip_port = tun.local_listen_port();
                        set_bottom_status(st, "USB/IP tunnel listening on 127.0.0.1:" + std::to_string(st->relay_usbip_port));
                    } else {
                        set_bottom_status(st, "Failed to bind USB/IP tunnel port 3240");
                    }
                }
            }
            break;
        case ActionId::DrawerDropClick:
        case ActionId::TransfersSendFile: {
            std::string fpath = browse_open_file(st->hwnd);
            if (!fpath.empty()) send_file_to_active_peer(st, fpath);
            break;
        }
        case ActionId::TransferOpen: {
            std::string path;
            {
                std::lock_guard<std::mutex> lk(st->tx_mu);
                if (hit.index >= 0 && static_cast<size_t>(hit.index) < st->transfers.size()) {
                    path = st->transfers[static_cast<size_t>(hit.index)].full_path;
                }
            }
            if (!path.empty()) {
                std::wstring wp = utf8_to_wide(path);
                std::wstring arg = L"/select,\"" + wp + L"\"";
                ShellExecuteW(st->hwnd, L"open", L"explorer.exe", arg.c_str(), nullptr, SW_SHOWNORMAL);
            }
            break;
        }
        case ActionId::TransfersOpenDir: {
            std::wstring wdir = utf8_to_wide(novadesk::default_downloads_dir());
            ShellExecuteW(st->hwnd, L"open", wdir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            break;
        }
        case ActionId::SetFps30: st->pref_fps = 30; break;
        case ActionId::SetFps60: st->pref_fps = 60; break;
        case ActionId::SetFps120: st->pref_fps = 120; break;
        case ActionId::SetBitrate8: st->pref_bitrate_kbps = 8000; break;
        case ActionId::SetBitrate15: st->pref_bitrate_kbps = 15000; break;
        case ActionId::SetBitrate35: st->pref_bitrate_kbps = 35000; break;
        case ActionId::SetBitrate60: st->pref_bitrate_kbps = 60000; break;
        case ActionId::SetCodecH264: st->pref_codec = novadesk::VideoCodec::H264; break;
        case ActionId::SetCodecHevc: st->pref_codec = novadesk::VideoCodec::HEVC; break;
        case ActionId::ToggleAudio: st->pref_audio = !st->pref_audio; break;
        case ActionId::ToggleEncrypt: st->pref_encrypt = !st->pref_encrypt; break;
        case ActionId::ToggleImmersive:
            st->pref_immersive = !st->pref_immersive;
            set_bottom_status(st, st->pref_immersive
                ? "Sessions will start in Immersive Mode (Alt+Tab/Win -> Remote)"
                : "Immersive Mode on connect disabled (toggle anytime with Ctrl+Alt+I)");
            break;
        case ActionId::ToggleAutostart:
            if (set_autostart_enabled(!st->pref_autostart)) {
                st->pref_autostart = !st->pref_autostart;
                set_bottom_status(st, st->pref_autostart ? "Autostart with Windows enabled" : "Autostart disabled");
            }
            break;
        case ActionId::None:
            break;
    }
    if (hit.action != ActionId::ApplyPreset &&
        (st->pref_fps != previous_fps || st->pref_bitrate_kbps != previous_rate || st->pref_codec != previous_codec)) {
        st->active_hub_preset = novadesk::StreamPreset::CUSTOM;
    }
    InvalidateRect(st->hwnd, nullptr, FALSE);
}

void add_tray_icon(AppState* st) {
    if (st->tray_added) return;
    st->nid = {};
    st->nid.cbSize = sizeof(NOTIFYICONDATAW);
    st->nid.hWnd = st->hwnd;
    st->nid.uID = 1;
    st->nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    st->nid.uCallbackMessage = kMsgTrayIcon;
    st->nid.hIcon = LoadIconW(st->hinst, MAKEINTRESOURCEW(IDI_APPICON));
    std::wcsncpy(st->nid.szTip, L"RaguDesk 2.0", std::size(st->nid.szTip) - 1);
    st->tray_added = (Shell_NotifyIconW(NIM_ADD, &st->nid) != FALSE);
}

void remove_tray_icon(AppState* st) {
    if (!st->tray_added) return;
    Shell_NotifyIconW(NIM_DELETE, &st->nid);
    st->tray_added = false;
}

void show_tray_menu(AppState* st) {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    AppendMenuW(menu, MF_STRING, kTrayCmdShow, L"Show RaguDesk");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kTrayCmdExit, L"Exit");
    POINT pt{};
    GetCursorPos(&pt);
    SetForegroundWindow(st->hwnd);
    UINT cmd = TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, st->hwnd, nullptr);
    DestroyMenu(menu);
    if (cmd == kTrayCmdShow) {
        ShowWindow(st->hwnd, SW_RESTORE);
        SetForegroundWindow(st->hwnd);
    } else if (cmd == kTrayCmdExit) {
        st->exiting = true;
        DestroyWindow(st->hwnd);
    }
}

LRESULT CALLBACK main_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* st = reinterpret_cast<AppState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        st = static_cast<AppState*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(st));
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
    if (!st) return DefWindowProcW(hwnd, msg, wp, lp);

    switch (msg) {
        case WM_CREATE: {
            st->hwnd = hwnd;
            st->dpi = static_cast<float>(GetDpiForWindow(hwnd));
            if (st->dpi <= 0.0f) st->dpi = 96.0f;
            st->scale = st->dpi / 96.0f;

            BOOL dark = TRUE;
            DwmSetWindowAttribute(hwnd, kDwmUseImmersiveDarkMode, &dark, sizeof(dark));
            DragAcceptFiles(hwnd, TRUE);

            st->bundled_usbip_installer = resolve_bundled_driver_path(L"USBip-*.exe");
            st->bundled_vigem_installer = resolve_bundled_driver_path(L"ViGEmBus_*.exe");

            add_tray_icon(st);
            SetTimer(hwnd, kRefreshTimerId, 1000, nullptr);
            SetTimer(hwnd, kCaretTimerId, 500, nullptr);
            return 0;
        }
        case WM_ACTIVATE: {
            if (LOWORD(wp) != WA_INACTIVE && st->page == NavPage::Host) {
                st->drv_status = novadesk::WinGamepadHost::query_driver_status();
                st->last_drv_query_ts = std::chrono::steady_clock::now();
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }
        case WM_GETMINMAXINFO: {
            auto* mmi = reinterpret_cast<MINMAXINFO*>(lp);
            mmi->ptMinTrackSize.x = static_cast<LONG>(std::lround(1120.0f * st->scale));
            mmi->ptMinTrackSize.y = static_cast<LONG>(std::lround(660.0f * st->scale));
            return 0;
        }
        case WM_DPICHANGED: {
            st->dpi = static_cast<float>(HIWORD(wp));
            if (st->dpi <= 0.0f) st->dpi = 96.0f;
            st->scale = st->dpi / 96.0f;
            if (st->rt) st->rt->SetDpi(st->dpi, st->dpi);
            auto* suggested = reinterpret_cast<RECT*>(lp);
            SetWindowPos(hwnd, nullptr, suggested->left, suggested->top,
                         suggested->right - suggested->left,
                         suggested->bottom - suggested->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            return 0;
        }
        case WM_SIZE: {
            UINT w = LOWORD(lp);
            UINT h = HIWORD(lp);
            if (w > 0 && h > 0 && wp != SIZE_MINIMIZED) {
                st->win_dip_w = static_cast<float>(w) / st->scale;
                st->win_dip_h = static_cast<float>(h) / st->scale;
                if (st->rt) {
                    st->rt->Resize(D2D1::SizeU(w, h));
                }
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }
        case WM_MOUSEMOVE: {
            float dx = static_cast<float>(GET_X_LPARAM(lp)) / st->scale;
            float dy = static_cast<float>(GET_Y_LPARAM(lp)) / st->scale;
            int found = -1;
            for (int i = static_cast<int>(st->hits.size()) - 1; i >= 0; --i) {
                const auto& r = st->hits[static_cast<size_t>(i)].rect;
                if (dx >= r.left && dx <= r.right && dy >= r.top && dy <= r.bottom) {
                    found = i;
                    break;
                }
            }
            if (found != st->hovered_hit) {
                st->hovered_hit = found;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }
        case WM_SETCURSOR: {
            if (LOWORD(lp) == HTCLIENT && st->hovered_hit >= 0 &&
                static_cast<size_t>(st->hovered_hit) < st->hits.size()) {
                bool is_input = (st->hits[static_cast<size_t>(st->hovered_hit)].action == ActionId::FocusField);
                SetCursor(LoadCursorW(nullptr, is_input ? IDC_IBEAM : IDC_HAND));
                return TRUE;
            }
            return DefWindowProcW(hwnd, msg, wp, lp);
        }
        case WM_LBUTTONDOWN: {
            SetFocus(hwnd);
            float dx = static_cast<float>(GET_X_LPARAM(lp)) / st->scale;
            float dy = static_cast<float>(GET_Y_LPARAM(lp)) / st->scale;
            for (int i = static_cast<int>(st->hits.size()) - 1; i >= 0; --i) {
                const auto& hit = st->hits[static_cast<size_t>(i)];
                if (dx >= hit.rect.left && dx <= hit.rect.right &&
                    dy >= hit.rect.top && dy <= hit.rect.bottom) {
                    if (hit.action != ActionId::PinModalCancel && hit.action != ActionId::PinModalConnect) {
                        st->focused_field = TextFieldId::None;
                    }
                    execute_hit(st, hit);
                    return 0;
                }
            }
            if (st->pin_modal_open) {
                focus_text_field(st, TextFieldId::ModalPin);
            } else {
                st->focused_field = TextFieldId::None;
            }
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        case WM_KEYDOWN: {
            if (st->pin_modal_open) {
                if (wp == VK_ESCAPE) {
                    execute_hit(st, {D2D1_RECT_F{}, ActionId::PinModalCancel, -1});
                    return 0;
                }
                if (wp == VK_RETURN) {
                    execute_hit(st, {D2D1_RECT_F{}, ActionId::PinModalConnect, -1});
                    return 0;
                }
                if (st->focused_field != TextFieldId::ModalPin) {
                    focus_text_field(st, TextFieldId::ModalPin);
                }
            }

            if (st->focused_field == TextFieldId::None) {
                return 0;
            }

            if (wp == VK_RETURN) {
                if (st->focused_field == TextFieldId::QcHost ||
                    st->focused_field == TextFieldId::QcPort ||
                    st->focused_field == TextFieldId::QcPin) {
                    execute_hit(st, {D2D1_RECT_F{}, ActionId::QuickConnectGo, -1});
                    return 0;
                }
                if (st->focused_field == TextFieldId::RelayHost ||
                    st->focused_field == TextFieldId::RelayPort ||
                    st->focused_field == TextFieldId::RelayPin) {
                    execute_hit(st, {D2D1_RECT_F{}, ActionId::RelayConnect, -1});
                    return 0;
                }
                return 0;
            }
            if (wp == VK_TAB) {
                if (st->focused_field == TextFieldId::QcHost) focus_text_field(st, TextFieldId::QcPort);
                else if (st->focused_field == TextFieldId::QcPort) focus_text_field(st, TextFieldId::QcPin);
                else if (st->focused_field == TextFieldId::QcPin) focus_text_field(st, TextFieldId::QcHost);
                else if (st->focused_field == TextFieldId::RelayHost) focus_text_field(st, TextFieldId::RelayPort);
                else if (st->focused_field == TextFieldId::RelayPort) focus_text_field(st, TextFieldId::RelayPin);
                else if (st->focused_field == TextFieldId::RelayPin) focus_text_field(st, TextFieldId::RelayHost);
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }

            auto& val = st->field_text[static_cast<size_t>(st->focused_field)];
            st->caret_pos = std::min(st->caret_pos, val.size());
            bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;

            if (ctrl && (wp == 'A' || wp == 'a')) {
                st->select_all = !val.empty();
                st->caret_pos = val.size();
                st->caret_visible = true;
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (ctrl && (wp == 'C' || wp == 'c')) {
                if (!val.empty()) copy_text_to_clipboard(hwnd, wide_to_utf8(val));
                return 0;
            }
            if (ctrl && (wp == 'V' || wp == 'v')) {
                std::wstring clip = read_text_from_clipboard(hwnd);
                std::wstring filtered;
                size_t limit = max_len_for_field(st->focused_field);
                for (wchar_t ch : clip) {
                    if (ch == L'\r' || ch == L'\n') continue;
                    if (is_digit_only_field(st->focused_field) && !std::iswdigit(ch)) continue;
                    if (is_pin_field(st->focused_field) && std::iswspace(ch)) continue;
                    filtered.push_back(ch);
                }
                if (st->select_all) {
                    val.clear();
                    st->caret_pos = 0;
                    st->select_all = false;
                }
                for (wchar_t ch : filtered) {
                    if (val.size() >= limit) break;
                    val.insert(st->caret_pos, 1, ch);
                    ++st->caret_pos;
                }
                sync_field_side_effects(st, st->focused_field);
                st->caret_visible = true;
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }

            if (wp == VK_BACK) {
                if (st->select_all) {
                    val.clear();
                    st->caret_pos = 0;
                    st->select_all = false;
                } else if (st->caret_pos > 0 && !val.empty()) {
                    val.erase(st->caret_pos - 1, 1);
                    --st->caret_pos;
                }
                sync_field_side_effects(st, st->focused_field);
                st->caret_visible = true;
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (wp == VK_DELETE) {
                if (st->select_all) {
                    val.clear();
                    st->caret_pos = 0;
                    st->select_all = false;
                } else if (st->caret_pos < val.size()) {
                    val.erase(st->caret_pos, 1);
                }
                sync_field_side_effects(st, st->focused_field);
                st->caret_visible = true;
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (wp == VK_LEFT) {
                if (st->select_all) {
                    st->caret_pos = 0;
                    st->select_all = false;
                } else if (st->caret_pos > 0) {
                    --st->caret_pos;
                }
                st->caret_visible = true;
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (wp == VK_RIGHT) {
                if (st->select_all) {
                    st->caret_pos = val.size();
                    st->select_all = false;
                } else if (st->caret_pos < val.size()) {
                    ++st->caret_pos;
                }
                st->caret_visible = true;
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (wp == VK_HOME) {
                st->caret_pos = 0;
                st->select_all = false;
                st->caret_visible = true;
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (wp == VK_END) {
                st->caret_pos = val.size();
                st->select_all = false;
                st->caret_visible = true;
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            return 0;
        }
        case WM_CHAR: {
            wchar_t ch = static_cast<wchar_t>(wp);
            if (ch < 0x20) return 0; // Control chars handled in WM_KEYDOWN
            if (st->pin_modal_open && st->focused_field != TextFieldId::ModalPin) {
                focus_text_field(st, TextFieldId::ModalPin);
            }
            if (st->focused_field == TextFieldId::None) return 0;
            if (is_digit_only_field(st->focused_field) && !std::iswdigit(ch)) return 0;
            if (is_pin_field(st->focused_field) && std::iswspace(ch)) return 0;

            auto& val = st->field_text[static_cast<size_t>(st->focused_field)];
            st->caret_pos = std::min(st->caret_pos, val.size());
            if (st->select_all) {
                val.clear();
                st->caret_pos = 0;
                st->select_all = false;
            }
            if (val.size() < max_len_for_field(st->focused_field)) {
                val.insert(st->caret_pos, 1, ch);
                ++st->caret_pos;
                sync_field_side_effects(st, st->focused_field);
            }
            st->caret_visible = true;
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        case WM_MOUSEWHEEL: {
            if (st->pin_modal_open) return 0;
            float delta = static_cast<float>(GET_WHEEL_DELTA_WPARAM(wp)) / static_cast<float>(WHEEL_DELTA);
            float body_h = std::max(200.0f, st->win_dip_h - kTopBarH - kBottomBarH);
            float max_scroll = std::max(0.0f, st->center_content_h - body_h);
            st->center_scroll_y = std::clamp(st->center_scroll_y - delta * 42.0f, 0.0f, max_scroll);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        case WM_DROPFILES: {
            HDROP drop = reinterpret_cast<HDROP>(wp);
            UINT count = DragQueryFileW(drop, 0xFFFFFFFFu, nullptr, 0);
            for (UINT i = 0; i < count; ++i) {
                UINT len = DragQueryFileW(drop, i, nullptr, 0);
                if (len > 0) {
                    std::wstring p(static_cast<size_t>(len) + 1, L'\0');
                    DragQueryFileW(drop, i, p.data(), len + 1);
                    p.resize(len);
                    send_file_to_active_peer(st, wide_to_utf8(p));
                }
            }
            DragFinish(drop);
            return 0;
        }
        case kMsgTrayIcon: {
            if (lp == WM_LBUTTONDBLCLK) {
                ShowWindow(hwnd, SW_RESTORE);
                SetForegroundWindow(hwnd);
            } else if (lp == WM_RBUTTONUP || lp == WM_CONTEXTMENU) {
                show_tray_menu(st);
            }
            return 0;
        }
        case kMsgUiWakeup:
        case WM_TIMER: {
            if (msg == kMsgUiWakeup) {
                st->ui_wakeup_pending.store(false, std::memory_order_release);
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (wp == kCaretTimerId) {
                if (st->focused_field == TextFieldId::None) return 0;
                st->caret_visible = !st->caret_visible;
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            if (wp == kRefreshTimerId) {
                auto now = std::chrono::steady_clock::now();
                if (st->page == NavPage::Host &&
                    (now - st->last_drv_query_ts >= std::chrono::seconds(5))) {
                    st->drv_status = novadesk::WinGamepadHost::query_driver_status();
                    st->last_drv_query_ts = now;
                }
                if (st->host_engine && st->host_engine->is_running()) {
                    auto hst = st->host_engine->stats();
                    if (hst.client_connected) {
                        st->host_enc_history.push_back(hst.encode_us / 1000.0);
                        while (st->host_enc_history.size() > 28) st->host_enc_history.pop_front();
                    } else {
                        st->host_enc_history.clear();
                    }
                } else {
                    st->host_enc_history.clear();
                }
                if (st->active_client && st->active_client->is_running() && GetForegroundWindow() != hwnd) {
                    return 0;
                }
            }
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            BeginPaint(hwnd, &ps);
            render_ui(st);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_CLOSE: {
            if (!st->exiting && st->host_engine && st->host_engine->is_running()) {
                ShowWindow(hwnd, SW_HIDE);
                return 0;
            }
            DestroyWindow(hwnd);
            return 0;
        }
        case WM_DESTROY: {
            KillTimer(hwnd, kRefreshTimerId);
            KillTimer(hwnd, kCaretTimerId);
            remove_tray_icon(st);
            st->scanner.stop();
            if (st->active_client) {
                st->active_client->stop();
                st->active_client.reset();
            }
            if (st->host_engine) {
                st->host_engine->stop();
                st->host_engine.reset();
            }
            {
                std::vector<std::thread> threads;
                {
                    std::lock_guard<std::mutex> lk(st->send_threads_mu);
                    threads.swap(st->send_threads);
                }
                for (auto& t : threads) {
                    if (t.joinable()) t.join();
                }
            }
            st->bmp_cache.clear();
            st->rt.Reset();
            st->wic.Reset();
            st->dwrite.Reset();
            st->d2d_factory.Reset();
            PostQuitMessage(0);
            return 0;
        }
        default:
            return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE hPrevInstance, PWSTR lpCmdLine, int nCmdShow) {
    (void)hPrevInstance;
    HRESULT com_hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    bool com_init = SUCCEEDED(com_hr);

    bool start_minimized = (lpCmdLine && std::wcsstr(lpCmdLine, L"--minimized") != nullptr);

    AppState state;
    state.hinst = hInstance;
    state.field_text[static_cast<size_t>(TextFieldId::QcPort)] = L"47989";
    state.field_text[static_cast<size_t>(TextFieldId::RelayPort)] = L"47989";
    state.host_pin = novadesk::load_or_create_host_pin();
    state.local_rid = novadesk::local_remote_id();
    state.pref_autostart = query_autostart_enabled();
    state.drv_status = novadesk::WinGamepadHost::query_driver_status();

    state.scanner.start([&state](const std::vector<novadesk::DiscoveredHost>& hosts) {
        {
            std::lock_guard<std::mutex> lk(state.hosts_mu);
            state.discovered_hosts = hosts;
        }
        post_ui_wakeup(&state);
    });

    const wchar_t* kWndClass = L"RaguDeskMainWindowClass";
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = main_wnd_proc;
    wc.hInstance = hInstance;
    wc.hIcon = LoadIconW(hInstance, MAKEINTRESOURCEW(IDI_APPICON));
    wc.hIconSm = LoadIconW(hInstance, MAKEINTRESOURCEW(IDI_APPICON));
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = CreateSolidBrush(RGB(0x09, 0x0E, 0x19));
    wc.lpszClassName = kWndClass;
    RegisterClassExW(&wc);

    UINT sys_dpi = GetDpiForSystem();
    if (sys_dpi == 0) sys_dpi = 96;
    int init_w = MulDiv(1320, static_cast<int>(sys_dpi), 96);
    int init_h = MulDiv(780, static_cast<int>(sys_dpi), 96);
    RECT wr{0, 0, init_w, init_h};
    AdjustWindowRectExForDpi(&wr, WS_OVERLAPPEDWINDOW, FALSE, 0, sys_dpi);

    HWND hwnd = CreateWindowExW(
        0, kWndClass, L"RaguDesk 2.0",
        WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT,
        wr.right - wr.left, wr.bottom - wr.top,
        nullptr, nullptr, hInstance, &state);
    if (!hwnd) {
        state.scanner.stop();
        if (com_init) CoUninitialize();
        return 1;
    }

    if (start_minimized) {
        ShowWindow(hwnd, SW_HIDE);
    } else {
        ShowWindow(hwnd, nCmdShow);
        UpdateWindow(hwnd);
    }

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    if (wc.hbrBackground) DeleteObject(wc.hbrBackground);
    if (com_init) CoUninitialize();
    return static_cast<int>(msg.wParam);
}
