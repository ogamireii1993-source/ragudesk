#include "win_gamepad_host.hpp"

#ifdef _WIN32

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winreg.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <iostream>
#include <utility>
#include <vector>

namespace novadesk {

namespace {

// ============================================================================
// ViGEmClient.dll Dynamic C ABI Definitions (zero import-lib dependency)
// ============================================================================

using PVIGEM_CLIENT = void*;
using PVIGEM_TARGET = void*;
using VIGEM_ERROR = ULONG;
inline constexpr VIGEM_ERROR kVigemErrorNone = 0x20000000u;

inline bool vigem_success(VIGEM_ERROR err) {
    return err == kVigemErrorNone;
}

struct XUSB_REPORT {
    USHORT wButtons;
    BYTE bLeftTrigger;
    BYTE bRightTrigger;
    SHORT sThumbLX;
    SHORT sThumbLY;
    SHORT sThumbRX;
    SHORT sThumbRY;
};

struct DS4_REPORT {
    BYTE bThumbLX;
    BYTE bThumbLY;
    BYTE bThumbRX;
    BYTE bThumbRY;
    USHORT wButtons;
    BYTE bSpecial;
    BYTE bTriggerL;
    BYTE bTriggerR;
};

struct DS4_LIGHTBAR_COLOR {
    UCHAR Red;
    UCHAR Green;
    UCHAR Blue;
};

using PFN_VIGEM_X360_NOTIFICATION = void(CALLBACK*)(
    PVIGEM_CLIENT Client,
    PVIGEM_TARGET Target,
    UCHAR LargeMotor,
    UCHAR SmallMotor,
    UCHAR LedNumber,
    LPVOID UserData);

using PFN_VIGEM_DS4_NOTIFICATION = void(CALLBACK*)(
    PVIGEM_CLIENT Client,
    PVIGEM_TARGET Target,
    UCHAR LargeMotor,
    UCHAR SmallMotor,
    DS4_LIGHTBAR_COLOR LightbarColor,
    LPVOID UserData);

using PFN_vigem_alloc = PVIGEM_CLIENT(*)();
using PFN_vigem_free = void(*)(PVIGEM_CLIENT);
using PFN_vigem_connect = VIGEM_ERROR(*)(PVIGEM_CLIENT);
using PFN_vigem_disconnect = void(*)(PVIGEM_CLIENT);
using PFN_vigem_target_x360_alloc = PVIGEM_TARGET(*)();
using PFN_vigem_target_ds4_alloc = PVIGEM_TARGET(*)();
using PFN_vigem_target_free = void(*)(PVIGEM_TARGET);
using PFN_vigem_target_add = VIGEM_ERROR(*)(PVIGEM_CLIENT, PVIGEM_TARGET);
using PFN_vigem_target_remove = VIGEM_ERROR(*)(PVIGEM_CLIENT, PVIGEM_TARGET);
using PFN_vigem_target_x360_update = VIGEM_ERROR(*)(PVIGEM_CLIENT, PVIGEM_TARGET, XUSB_REPORT);
using PFN_vigem_target_ds4_update = VIGEM_ERROR(*)(PVIGEM_CLIENT, PVIGEM_TARGET, DS4_REPORT);
using PFN_vigem_target_x360_register_notification =
    VIGEM_ERROR(*)(PVIGEM_CLIENT, PVIGEM_TARGET, PFN_VIGEM_X360_NOTIFICATION, LPVOID);
using PFN_vigem_target_x360_unregister_notification = void(*)(PVIGEM_TARGET);
using PFN_vigem_target_ds4_register_notification =
    VIGEM_ERROR(*)(PVIGEM_CLIENT, PVIGEM_TARGET, PFN_VIGEM_DS4_NOTIFICATION, LPVOID);
using PFN_vigem_target_ds4_unregister_notification = void(*)(PVIGEM_TARGET);

std::string wide_to_utf8(const std::wstring& w) {
    if (w.empty()) return {};
    int needed = ::WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()),
                                       nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out(static_cast<size_t>(needed), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()),
                          out.data(), needed, nullptr, nullptr);
    return out;
}

std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) return {};
    int needed = ::MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()),
                                       nullptr, 0);
    if (needed <= 0) return {};
    std::wstring out(static_cast<size_t>(needed), L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, s.c_str(), static_cast<int>(s.size()),
                          out.data(), needed);
    return out;
}

bool file_exists_w(const std::wstring& path) {
    DWORD attr = ::GetFileAttributesW(path.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) == 0;
}

bool registry_service_exists(const wchar_t* service_subkey) {
    HKEY hkey = nullptr;
    LONG rc = ::RegOpenKeyExW(HKEY_LOCAL_MACHINE, service_subkey, 0, KEY_READ, &hkey);
    if (rc == ERROR_SUCCESS && hkey) {
        ::RegCloseKey(hkey);
        return true;
    }
    return false;
}

std::wstring get_env_w(const wchar_t* name) {
    DWORD len = ::GetEnvironmentVariableW(name, nullptr, 0);
    if (len == 0) return {};
    std::wstring val(len, L'\0');
    DWORD got = ::GetEnvironmentVariableW(name, val.data(), len);
    if (got == 0) return {};
    val.resize(got);
    return val;
}

std::wstring get_exe_dir_w() {
    wchar_t buf[MAX_PATH]{};
    DWORD n = ::GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return {};
    std::wstring full(buf, n);
    size_t pos = full.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? std::wstring{} : full.substr(0, pos);
}

std::wstring find_usbip_exe_w() {
    std::vector<std::wstring> candidates;

    std::wstring pf = get_env_w(L"ProgramFiles");
    if (!pf.empty()) {
        candidates.push_back(pf + L"\\usbip-win2\\usbip.exe");
        candidates.push_back(pf + L"\\usbip\\usbip.exe");
    }
    std::wstring pf86 = get_env_w(L"ProgramFiles(x86)");
    if (!pf86.empty()) {
        candidates.push_back(pf86 + L"\\usbip-win2\\usbip.exe");
        candidates.push_back(pf86 + L"\\usbip\\usbip.exe");
    }
    std::wstring exe_dir = get_exe_dir_w();
    if (!exe_dir.empty()) {
        candidates.push_back(exe_dir + L"\\usbip.exe");
    }

    for (const auto& c : candidates) {
        if (file_exists_w(c)) return c;
    }

    wchar_t found[MAX_PATH]{};
    DWORD n = ::SearchPathW(nullptr, L"usbip.exe", nullptr, MAX_PATH, found, nullptr);
    if (n > 0 && n < MAX_PATH) {
        return std::wstring(found, n);
    }
    return {};
}

HMODULE load_vigem_dll() {
    HMODULE mod = ::LoadLibraryW(L"ViGEmClient.dll");
    if (mod) return mod;
    std::wstring exe_dir = get_exe_dir_w();
    if (!exe_dir.empty()) {
        std::wstring local_dll = exe_dir + L"\\ViGEmClient.dll";
        mod = ::LoadLibraryW(local_dll.c_str());
    }
    return mod;
}

bool run_hidden_process(const std::wstring& cmdline, DWORD timeout_ms, DWORD& out_exit_code) {
    out_exit_code = 1;
    std::wstring mutable_cmd = cmdline;
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;

    PROCESS_INFORMATION pi{};
    if (!::CreateProcessW(nullptr, mutable_cmd.data(), nullptr, nullptr, FALSE,
                          CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        return false;
    }

    DWORD wait_rc = ::WaitForSingleObject(pi.hProcess, timeout_ms);
    bool ok = false;
    if (wait_rc == WAIT_OBJECT_0) {
        if (::GetExitCodeProcess(pi.hProcess, &out_exit_code)) {
            ok = (out_exit_code == 0);
        }
    } else {
        ::TerminateProcess(pi.hProcess, 1);
    }

    ::CloseHandle(pi.hThread);
    ::CloseHandle(pi.hProcess);
    return ok;
}

bool is_rgf1_bundle(const std::vector<uint8_t>& blob) {
    return blob.size() >= 4 &&
           blob[0] == 'R' && blob[1] == 'G' &&
           blob[2] == 'F' && blob[3] == '1';
}

bool parse_ds4_usb_input_to_state_local(const uint8_t usb64[kDs4UsbInputSize], GamepadState& out) {
    if (!usb64 || usb64[0] != 0x01u) return false;
    auto axis_u8_to_i16 = [](uint8_t v) -> int16_t {
        if (v == 0x80u) return 0;
        int32_t scaled = (static_cast<int32_t>(v) * 257) - 32768;
        return static_cast<int16_t>(std::clamp<int32_t>(scaled, -32768, 32767));
    };

    out.lx = axis_u8_to_i16(usb64[1]);
    out.ly = axis_u8_to_i16(usb64[2]);
    out.rx = axis_u8_to_i16(usb64[3]);
    out.ry = axis_u8_to_i16(usb64[4]);
    out.lt = static_cast<uint16_t>(static_cast<uint16_t>(usb64[8]) * 257u);
    out.rt = static_cast<uint16_t>(static_cast<uint16_t>(usb64[9]) * 257u);
    out.seq = static_cast<uint32_t>(usb64[7] >> 2);

    uint32_t btns = 0;
    uint8_t hat = usb64[5] & 0x0Fu;
    if (hat == 0 || hat == 1 || hat == 7) btns |= GP_BTN_DPAD_UP;
    if (hat == 1 || hat == 2 || hat == 3) btns |= GP_BTN_DPAD_RIGHT;
    if (hat == 3 || hat == 4 || hat == 5) btns |= GP_BTN_DPAD_DOWN;
    if (hat == 5 || hat == 6 || hat == 7) btns |= GP_BTN_DPAD_LEFT;

    if (usb64[5] & 0x10u) btns |= GP_BTN_X;
    if (usb64[5] & 0x20u) btns |= GP_BTN_A;
    if (usb64[5] & 0x40u) btns |= GP_BTN_B;
    if (usb64[5] & 0x80u) btns |= GP_BTN_Y;

    if (usb64[6] & 0x01u) btns |= GP_BTN_LB;
    if (usb64[6] & 0x02u) btns |= GP_BTN_RB;
    if (usb64[6] & 0x10u) btns |= GP_BTN_BACK;
    if (usb64[6] & 0x20u) btns |= GP_BTN_START;
    if (usb64[6] & 0x40u) btns |= GP_BTN_LS;
    if (usb64[6] & 0x80u) btns |= GP_BTN_RS;

    if (usb64[7] & 0x01u) btns |= GP_BTN_GUIDE;
    if (usb64[7] & 0x02u) btns |= GP_BTN_TOUCHPAD;
    out.buttons = btns;
    return true;
}

XUSB_REPORT build_xusb_report(const GamepadState& st) {
    XUSB_REPORT rep{};
    USHORT b = 0;
    if (st.buttons & GP_BTN_DPAD_UP) b |= 0x0001u;
    if (st.buttons & GP_BTN_DPAD_DOWN) b |= 0x0002u;
    if (st.buttons & GP_BTN_DPAD_LEFT) b |= 0x0004u;
    if (st.buttons & GP_BTN_DPAD_RIGHT) b |= 0x0008u;
    if (st.buttons & GP_BTN_START) b |= 0x0010u;
    if (st.buttons & GP_BTN_BACK) b |= 0x0020u;
    if (st.buttons & GP_BTN_LS) b |= 0x0040u;
    if (st.buttons & GP_BTN_RS) b |= 0x0080u;
    if (st.buttons & GP_BTN_LB) b |= 0x0100u;
    if (st.buttons & GP_BTN_RB) b |= 0x0200u;
    if (st.buttons & GP_BTN_GUIDE) b |= 0x0400u;
    if (st.buttons & GP_BTN_A) b |= 0x1000u;
    if (st.buttons & GP_BTN_B) b |= 0x2000u;
    if (st.buttons & GP_BTN_X) b |= 0x4000u;
    if (st.buttons & GP_BTN_Y) b |= 0x8000u;

    rep.wButtons = b;
    rep.bLeftTrigger = static_cast<BYTE>(st.lt >> 8);
    rep.bRightTrigger = static_cast<BYTE>(st.rt >> 8);
    rep.sThumbLX = st.lx;
    rep.sThumbLY = static_cast<SHORT>(std::clamp<int32_t>(-static_cast<int32_t>(st.ly), -32768, 32767));
    rep.sThumbRX = st.rx;
    rep.sThumbRY = static_cast<SHORT>(std::clamp<int32_t>(-static_cast<int32_t>(st.ry), -32768, 32767));
    return rep;
}

DS4_REPORT build_ds4_report(const GamepadState& st) {
    DS4_REPORT rep{};
    auto axis_i16_to_u8 = [](int16_t v) -> BYTE {
        return static_cast<BYTE>((static_cast<int32_t>(v) + 32768) >> 8);
    };

    rep.bThumbLX = axis_i16_to_u8(st.lx);
    rep.bThumbLY = axis_i16_to_u8(st.ly);
    rep.bThumbRX = axis_i16_to_u8(st.rx);
    rep.bThumbRY = axis_i16_to_u8(st.ry);
    rep.bTriggerL = static_cast<BYTE>(st.lt >> 8);
    rep.bTriggerR = static_cast<BYTE>(st.rt >> 8);

    bool up = (st.buttons & GP_BTN_DPAD_UP) != 0;
    bool down = (st.buttons & GP_BTN_DPAD_DOWN) != 0;
    bool left = (st.buttons & GP_BTN_DPAD_LEFT) != 0;
    bool right = (st.buttons & GP_BTN_DPAD_RIGHT) != 0;
    USHORT hat = 8;
    if (up && right) hat = 1;
    else if (right && down) hat = 3;
    else if (down && left) hat = 5;
    else if (left && up) hat = 7;
    else if (up) hat = 0;
    else if (right) hat = 2;
    else if (down) hat = 4;
    else if (left) hat = 6;

    USHORT w = hat;
    if (st.buttons & GP_BTN_X) w |= (1u << 4);
    if (st.buttons & GP_BTN_A) w |= (1u << 5);
    if (st.buttons & GP_BTN_B) w |= (1u << 6);
    if (st.buttons & GP_BTN_Y) w |= (1u << 7);
    if (st.buttons & GP_BTN_LB) w |= (1u << 8);
    if (st.buttons & GP_BTN_RB) w |= (1u << 9);
    if (st.lt > 0x1000u) w |= (1u << 10);
    if (st.rt > 0x1000u) w |= (1u << 11);
    if (st.buttons & GP_BTN_BACK) w |= (1u << 12);
    if (st.buttons & GP_BTN_START) w |= (1u << 13);
    if (st.buttons & GP_BTN_LS) w |= (1u << 14);
    if (st.buttons & GP_BTN_RS) w |= (1u << 15);
    rep.wButtons = w;

    BYTE spec = 0;
    if (st.buttons & GP_BTN_GUIDE) spec |= 0x01u;
    if (st.buttons & GP_BTN_TOUCHPAD) spec |= 0x02u;
    rep.bSpecial = spec;
    return rep;
}

} // namespace

struct WinGamepadHost::VigemRuntime {
    std::mutex mu;
    HMODULE dll = nullptr;
    PVIGEM_CLIENT client = nullptr;
    bool connected = false;

    PFN_vigem_alloc alloc = nullptr;
    PFN_vigem_free free_fn = nullptr;
    PFN_vigem_connect connect = nullptr;
    PFN_vigem_disconnect disconnect = nullptr;
    PFN_vigem_target_x360_alloc target_x360_alloc = nullptr;
    PFN_vigem_target_ds4_alloc target_ds4_alloc = nullptr;
    PFN_vigem_target_free target_free = nullptr;
    PFN_vigem_target_add target_add = nullptr;
    PFN_vigem_target_remove target_remove = nullptr;
    PFN_vigem_target_x360_update target_x360_update = nullptr;
    PFN_vigem_target_ds4_update target_ds4_update = nullptr;
    PFN_vigem_target_x360_register_notification target_x360_reg = nullptr;
    PFN_vigem_target_x360_unregister_notification target_x360_unreg = nullptr;
    PFN_vigem_target_ds4_register_notification target_ds4_reg = nullptr;
    PFN_vigem_target_ds4_unregister_notification target_ds4_unreg = nullptr;

    ~VigemRuntime() {
        shutdown();
    }

    bool load_and_connect() {
        std::lock_guard<std::mutex> lk(mu);
        if (connected && client) return true;

        if (!dll) {
            dll = load_vigem_dll();
            if (!dll) return false;

            auto resolve = [this](const char* name) -> FARPROC {
                return ::GetProcAddress(dll, name);
            };
            alloc = reinterpret_cast<PFN_vigem_alloc>(resolve("vigem_alloc"));
            free_fn = reinterpret_cast<PFN_vigem_free>(resolve("vigem_free"));
            connect = reinterpret_cast<PFN_vigem_connect>(resolve("vigem_connect"));
            disconnect = reinterpret_cast<PFN_vigem_disconnect>(resolve("vigem_disconnect"));
            target_x360_alloc = reinterpret_cast<PFN_vigem_target_x360_alloc>(resolve("vigem_target_x360_alloc"));
            target_ds4_alloc = reinterpret_cast<PFN_vigem_target_ds4_alloc>(resolve("vigem_target_ds4_alloc"));
            target_free = reinterpret_cast<PFN_vigem_target_free>(resolve("vigem_target_free"));
            target_add = reinterpret_cast<PFN_vigem_target_add>(resolve("vigem_target_add"));
            target_remove = reinterpret_cast<PFN_vigem_target_remove>(resolve("vigem_target_remove"));
            target_x360_update = reinterpret_cast<PFN_vigem_target_x360_update>(resolve("vigem_target_x360_update"));
            target_ds4_update = reinterpret_cast<PFN_vigem_target_ds4_update>(resolve("vigem_target_ds4_update"));
            target_x360_reg = reinterpret_cast<PFN_vigem_target_x360_register_notification>(
                resolve("vigem_target_x360_register_notification"));
            target_x360_unreg = reinterpret_cast<PFN_vigem_target_x360_unregister_notification>(
                resolve("vigem_target_x360_unregister_notification"));
            target_ds4_reg = reinterpret_cast<PFN_vigem_target_ds4_register_notification>(
                resolve("vigem_target_ds4_register_notification"));
            target_ds4_unreg = reinterpret_cast<PFN_vigem_target_ds4_unregister_notification>(
                resolve("vigem_target_ds4_unregister_notification"));

            if (!alloc || !free_fn || !connect || !disconnect ||
                !target_x360_alloc || !target_ds4_alloc || !target_free ||
                !target_add || !target_remove ||
                !target_x360_update || !target_ds4_update) {
                ::FreeLibrary(dll);
                dll = nullptr;
                return false;
            }
        }

        if (!client) {
            client = alloc();
            if (!client) return false;
        }
        if (!connected) {
            if (!vigem_success(connect(client))) {
                free_fn(client);
                client = nullptr;
                return false;
            }
            connected = true;
        }
        return true;
    }

    void shutdown() {
        std::lock_guard<std::mutex> lk(mu);
        if (client) {
            if (connected && disconnect) disconnect(client);
            if (free_fn) free_fn(client);
            client = nullptr;
            connected = false;
        }
        if (dll) {
            ::FreeLibrary(dll);
            dll = nullptr;
        }
    }
};

struct NotifyCtx {
    WinGamepadHost* host = nullptr;
    uint8_t slot = 0;
    std::atomic<bool> active{true};
};

struct WinGamepadHost::SlotState {
    uint8_t slot = 0;
    GamepadInfo info{};
    SlotBackend backend = SlotBackend::None;

    // USB/IP DualSense
    std::unique_ptr<WinUsbIpDualSenseServer> usbip_server;

    // ViGEmBus target
    PVIGEM_TARGET vigem_target = nullptr;
    std::unique_ptr<NotifyCtx> notify_ctx;
    std::mutex state_mu;
};

// Bridge helper inside WinGamepadHost for ViGEmBus notification callbacks:
struct WinGamepadHostNotifyBridge {
    static void on_x360(WinGamepadHost* host, uint8_t slot, UCHAR large_m, UCHAR small_m) {
        if (!host) return;
        GamepadFeedback fb{};
        fb.slot = slot;
        fb.flags = GP_FB_RUMBLE;
        fb.low_freq_rumble = static_cast<uint16_t>(static_cast<uint16_t>(large_m) * 257u);
        fb.high_freq_rumble = static_cast<uint16_t>(static_cast<uint16_t>(small_m) * 257u);
        host->emit_feedback(fb);
    }
    static void on_ds4(WinGamepadHost* host,
                       uint8_t slot,
                       UCHAR large_m,
                       UCHAR small_m,
                       DS4_LIGHTBAR_COLOR color) {
        if (!host) return;
        GamepadFeedback fb{};
        fb.slot = slot;
        fb.flags = GP_FB_RUMBLE | GP_FB_LIGHTBAR;
        fb.low_freq_rumble = static_cast<uint16_t>(static_cast<uint16_t>(large_m) * 257u);
        fb.high_freq_rumble = static_cast<uint16_t>(static_cast<uint16_t>(small_m) * 257u);
        fb.led_r = color.Red;
        fb.led_g = color.Green;
        fb.led_b = color.Blue;
        host->emit_feedback(fb);
    }
};

namespace {

void CALLBACK on_vigem_x360_cb(PVIGEM_CLIENT /*client*/,
                               PVIGEM_TARGET /*target*/,
                               UCHAR large_motor,
                               UCHAR small_motor,
                               UCHAR /*led_number*/,
                               LPVOID user_data) {
    auto* ctx = static_cast<NotifyCtx*>(user_data);
    if (!ctx || !ctx->active.load()) return;
    WinGamepadHostNotifyBridge::on_x360(ctx->host, ctx->slot, large_motor, small_motor);
}

void CALLBACK on_vigem_ds4_cb(PVIGEM_CLIENT /*client*/,
                              PVIGEM_TARGET /*target*/,
                              UCHAR large_motor,
                              UCHAR small_motor,
                              DS4_LIGHTBAR_COLOR lightbar,
                              LPVOID user_data) {
    auto* ctx = static_cast<NotifyCtx*>(user_data);
    if (!ctx || !ctx->active.load()) return;
    WinGamepadHostNotifyBridge::on_ds4(ctx->host, ctx->slot, large_motor, small_motor, lightbar);
}

} // namespace

WinGamepadDriverStatus WinGamepadHost::query_driver_status() {
    WinGamepadDriverStatus st;
    std::wstring usbip_exe = find_usbip_exe_w();
    st.usbip_exe_path = wide_to_utf8(usbip_exe);

    bool has_usbip_drv =
        registry_service_exists(L"SYSTEM\\CurrentControlSet\\Services\\usbip2_ude") ||
        registry_service_exists(L"SYSTEM\\CurrentControlSet\\Services\\usbip_vhci");
    st.usbip_win2_installed = (!usbip_exe.empty() && has_usbip_drv);

    bool has_vigem_drv =
        registry_service_exists(L"SYSTEM\\CurrentControlSet\\Services\\ViGEmBus");
    HMODULE vmod = load_vigem_dll();
    bool has_vigem_dll = (vmod != nullptr);
    if (vmod) ::FreeLibrary(vmod);
    st.vigem_installed = (has_vigem_drv && has_vigem_dll);
    return st;
}

WinGamepadHost::WinGamepadHost() : vigem_(std::make_unique<VigemRuntime>()) {}

WinGamepadHost::~WinGamepadHost() {
    release_all();
    vigem_.reset();
}

void WinGamepadHost::set_log_callback(std::function<void(const std::string&)> cb) {
    std::lock_guard<std::mutex> lk(cb_mu_);
    log_cb_ = std::move(cb);
}

void WinGamepadHost::set_feedback_callback(std::function<void(const GamepadFeedback&)> cb) {
    std::lock_guard<std::mutex> lk(cb_mu_);
    feedback_cb_ = std::move(cb);
}

void WinGamepadHost::set_raw_hid_out_callback(
    std::function<void(uint8_t slot, const uint8_t* report, size_t len)> cb) {
    std::lock_guard<std::mutex> lk(cb_mu_);
    raw_hid_out_cb_ = std::move(cb);
}

void WinGamepadHost::set_haptic_audio_callback(
    std::function<void(uint8_t slot, const int16_t* pcm_4ch, size_t frames)> cb) {
    std::lock_guard<std::mutex> lk(cb_mu_);
    haptic_audio_cb_ = std::move(cb);
}

void WinGamepadHost::log(const std::string& msg) const {
    std::function<void(const std::string&)> cb;
    {
        std::lock_guard<std::mutex> lk(cb_mu_);
        cb = log_cb_;
    }
    if (cb) cb(msg);
    else std::cerr << "[WinGamepadHost] " << msg << std::endl;
}

void WinGamepadHost::emit_feedback(const GamepadFeedback& fb) {
    std::function<void(const GamepadFeedback&)> cb;
    {
        std::lock_guard<std::mutex> lk(cb_mu_);
        cb = feedback_cb_;
    }
    if (cb) cb(fb);
}

void WinGamepadHost::emit_raw_hid_out(uint8_t slot, const uint8_t* data, size_t len) {
    std::function<void(uint8_t, const uint8_t*, size_t)> cb;
    {
        std::lock_guard<std::mutex> lk(cb_mu_);
        cb = raw_hid_out_cb_;
    }
    if (cb) cb(slot, data, len);
}

void WinGamepadHost::emit_haptic_audio(uint8_t slot, const int16_t* pcm_4ch, size_t frames) {
    std::function<void(uint8_t, const int16_t*, size_t)> cb;
    {
        std::lock_guard<std::mutex> lk(cb_mu_);
        cb = haptic_audio_cb_;
    }
    if (cb) cb(slot, pcm_4ch, frames);
}

bool WinGamepadHost::is_slot_connected(uint8_t slot) const {
    if (slot >= kMaxGamepads) return false;
    std::lock_guard<std::mutex> lk(slots_mu_);
    return slots_[slot] != nullptr && slots_[slot]->backend != SlotBackend::None;
}

WinGamepadHost::SlotBackend WinGamepadHost::slot_backend(uint8_t slot) const {
    if (slot >= kMaxGamepads) return SlotBackend::None;
    std::lock_guard<std::mutex> lk(slots_mu_);
    return slots_[slot] ? slots_[slot]->backend : SlotBackend::None;
}

bool WinGamepadHost::ensure_vigem_connected() {
    if (vigem_->load_and_connect()) return true;
    log("ViGEmBus / ViGEmClient.dll unavailable — install ViGEmBus driver and place ViGEmClient.dll next to executable.");
    return false;
}

bool WinGamepadHost::setup_usbip_dualsense_slot(const std::shared_ptr<SlotState>& s,
                                                const GamepadInfo& info) {
    WinGamepadDriverStatus drv = query_driver_status();
    if (!drv.usbip_win2_installed || drv.usbip_exe_path.empty()) {
        log("usbip-win2 not installed (missing usbip.exe or usbip2_ude driver) — cannot attach virtual USB DualSense for slot " +
            std::to_string(s->slot) + ".");
        return false;
    }

    auto srv = std::make_unique<WinUsbIpDualSenseServer>();
    uint8_t slot_id = s->slot;
    srv->on_log = [this](const std::string& m) { log(m); };
    srv->on_raw_hid_out = [this, slot_id](const uint8_t* usb48, size_t len) {
        emit_raw_hid_out(slot_id, usb48, len);
    };
    srv->on_haptic_audio_4ch = [this, slot_id](const int16_t* pcm_4ch, size_t frames) {
        emit_haptic_audio(slot_id, pcm_4ch, frames);
    };

    if (is_rgf1_bundle(info.hid_report_desc)) {
        srv->set_feature_bundle(info.hid_report_desc);
    }

    std::string busid = "1-" + std::to_string(static_cast<unsigned>(slot_id) + 1u);
    if (!srv->start(0, busid)) {
        return false;
    }

    uint16_t srv_port = srv->port();
    std::wstring exe_w = utf8_to_wide(drv.usbip_exe_path);
    std::wstring busid_w = utf8_to_wide(busid);
    std::wstring cmdline = L"\"" + exe_w + L"\" attach -r 127.0.0.1 -t " +
                           std::to_wstring(srv_port) + L" -b " + busid_w;

    DWORD exit_code = 1;
    if (!run_hidden_process(cmdline, 8000, exit_code)) {
        log("usbip.exe attach failed for slot " + std::to_string(slot_id) +
            " (exit=" + std::to_string(exit_code) + ", port=" + std::to_string(srv_port) +
            ", busid=" + busid + "). Falling back to ViGEmBus.");
        srv->stop();
        return false;
    }

    s->usbip_server = std::move(srv);
    s->backend = SlotBackend::UsbIpDualSense;
    log("Attached virtual USB/IP DualSense (054C:0CE6) on slot " + std::to_string(slot_id) +
        " [port=" + std::to_string(srv_port) + ", busid=" + busid + "]");
    return true;
}

bool WinGamepadHost::setup_vigem_ds4_slot(const std::shared_ptr<SlotState>& s) {
    if (!ensure_vigem_connected()) return false;

    std::lock_guard<std::mutex> vlk(vigem_->mu);
    PVIGEM_TARGET tgt = vigem_->target_ds4_alloc();
    if (!tgt) return false;

    if (!vigem_success(vigem_->target_add(vigem_->client, tgt))) {
        vigem_->target_free(tgt);
        return false;
    }

    auto nctx = std::make_unique<NotifyCtx>();
    nctx->host = this;
    nctx->slot = s->slot;
    nctx->active.store(true);

    if (vigem_->target_ds4_reg) {
        (void)vigem_->target_ds4_reg(vigem_->client, tgt, on_vigem_ds4_cb, nctx.get());
    }

    s->vigem_target = tgt;
    s->notify_ctx = std::move(nctx);
    s->backend = SlotBackend::VigemDualShock4;
    log("Created ViGEmBus DualShock 4 virtual controller on slot " + std::to_string(s->slot));
    return true;
}

bool WinGamepadHost::setup_vigem_x360_slot(const std::shared_ptr<SlotState>& s) {
    if (!ensure_vigem_connected()) return false;

    std::lock_guard<std::mutex> vlk(vigem_->mu);
    PVIGEM_TARGET tgt = vigem_->target_x360_alloc();
    if (!tgt) return false;

    if (!vigem_success(vigem_->target_add(vigem_->client, tgt))) {
        vigem_->target_free(tgt);
        return false;
    }

    auto nctx = std::make_unique<NotifyCtx>();
    nctx->host = this;
    nctx->slot = s->slot;
    nctx->active.store(true);

    if (vigem_->target_x360_reg) {
        (void)vigem_->target_x360_reg(vigem_->client, tgt, on_vigem_x360_cb, nctx.get());
    }

    s->vigem_target = tgt;
    s->notify_ctx = std::move(nctx);
    s->backend = SlotBackend::VigemXbox360;
    log("Created ViGEmBus Xbox 360 virtual controller on slot " + std::to_string(s->slot));
    return true;
}

void WinGamepadHost::teardown_slot(const std::shared_ptr<SlotState>& s) {
    if (!s) return;

    if (s->usbip_server) {
        s->usbip_server->stop();
        s->usbip_server.reset();
    }

    if (s->vigem_target) {
        if (s->notify_ctx) {
            s->notify_ctx->active.store(false);
        }
        std::lock_guard<std::mutex> vlk(vigem_->mu);
        if (s->backend == SlotBackend::VigemDualShock4 && vigem_->target_ds4_unreg) {
            vigem_->target_ds4_unreg(s->vigem_target);
        } else if (s->backend == SlotBackend::VigemXbox360 && vigem_->target_x360_unreg) {
            vigem_->target_x360_unreg(s->vigem_target);
        }
        if (vigem_->client && vigem_->target_remove) {
            (void)vigem_->target_remove(vigem_->client, s->vigem_target);
        }
        if (vigem_->target_free) {
            vigem_->target_free(s->vigem_target);
        }
        s->vigem_target = nullptr;
        s->notify_ctx.reset();
    }

    s->backend = SlotBackend::None;
}

void WinGamepadHost::update_vigem_from_state(const std::shared_ptr<SlotState>& s,
                                             const GamepadState& st) {
    if (!s || !s->vigem_target) return;
    std::lock_guard<std::mutex> vlk(vigem_->mu);
    if (!vigem_->client || !s->vigem_target) return;
    if (s->backend == SlotBackend::VigemDualShock4) {
        vigem_->target_ds4_update(vigem_->client, s->vigem_target, build_ds4_report(st));
    } else if (s->backend == SlotBackend::VigemXbox360) {
        vigem_->target_x360_update(vigem_->client, s->vigem_target, build_xusb_report(st));
    }
}

void WinGamepadHost::on_gamepad_connect(const GamepadInfo& info) {
    if (info.slot >= kMaxGamepads) {
        log("Ignoring gamepad connect with invalid slot " + std::to_string(info.slot));
        return;
    }

    std::lock_guard<std::mutex> life_lk(lifecycle_mu_);
    std::shared_ptr<SlotState> prev;
    {
        std::lock_guard<std::mutex> lk(slots_mu_);
        prev = std::move(slots_[info.slot]);
    }
    if (prev) teardown_slot(prev);

    auto s = std::make_shared<SlotState>();
    s->slot = info.slot;
    s->info = info;

    bool ok = false;
    if (info.type == GamepadType::DUALSENSE || info.type == GamepadType::DUALSENSE_EDGE) {
        ok = setup_usbip_dualsense_slot(s, info);
        if (!ok) {
            log("Slot " + std::to_string(info.slot) +
                ": DualSense USB/IP unavailable — falling back to ViGEmBus DS4/X360.");
            ok = setup_vigem_ds4_slot(s);
            if (!ok) ok = setup_vigem_x360_slot(s);
        }
    } else if (info.type == GamepadType::DUALSHOCK4) {
        ok = setup_vigem_ds4_slot(s);
        if (!ok) ok = setup_vigem_x360_slot(s);
    } else {
        ok = setup_vigem_x360_slot(s);
    }

    if (!ok) {
        log("Failed to initialize virtual gamepad for slot " + std::to_string(info.slot));
        teardown_slot(s);
        return;
    }

    std::shared_ptr<SlotState> raced;
    {
        std::lock_guard<std::mutex> lk(slots_mu_);
        raced = std::move(slots_[info.slot]);
        slots_[info.slot] = s;
    }
    if (raced) teardown_slot(raced);
}

void WinGamepadHost::on_gamepad_disconnect(uint8_t slot) {
    if (slot >= kMaxGamepads) return;
    std::lock_guard<std::mutex> life_lk(lifecycle_mu_);
    std::shared_ptr<SlotState> prev;
    {
        std::lock_guard<std::mutex> lk(slots_mu_);
        prev = std::move(slots_[slot]);
    }
    if (prev) teardown_slot(prev);
}

void WinGamepadHost::on_gamepad_state(const GamepadState& state) {
    if (state.slot >= kMaxGamepads) return;
    std::shared_ptr<SlotState> s;
    {
        std::lock_guard<std::mutex> lk(slots_mu_);
        s = slots_[state.slot];
    }
    if (!s) return;

    if (s->backend == SlotBackend::UsbIpDualSense && s->usbip_server) {
        uint8_t usb64[kDualSenseUsbInputSize]{};
        build_dualsense_usb_input_from_state(state, usb64);
        s->usbip_server->push_input_report(usb64, sizeof(usb64));
    } else {
        update_vigem_from_state(s, state);
    }
}

void WinGamepadHost::on_gamepad_raw_hid_in(uint8_t slot, const uint8_t* report, size_t len) {
    if (slot >= kMaxGamepads || !report || len == 0) return;
    std::shared_ptr<SlotState> s;
    {
        std::lock_guard<std::mutex> lk(slots_mu_);
        s = slots_[slot];
    }
    if (!s) return;

    if (s->backend == SlotBackend::UsbIpDualSense && s->usbip_server) {
        s->usbip_server->push_input_report(report, len);
        return;
    }

    // Fallback when DualSense/DS4 raw HID reports arrive for a ViGEmBus slot
    GamepadState st{};
    st.slot = slot;
    if ((s->info.type == GamepadType::DUALSENSE || s->info.type == GamepadType::DUALSENSE_EDGE) &&
        len >= kDualSenseUsbInputSize && report[0] == 0x01u) {
        if (parse_dualsense_usb_input_to_state(report, st)) {
            update_vigem_from_state(s, st);
        }
    } else if (s->info.type == GamepadType::DUALSHOCK4 &&
               len >= kDs4UsbInputSize && report[0] == 0x01u) {
        if (parse_ds4_usb_input_to_state_local(report, st)) {
            update_vigem_from_state(s, st);
        }
    }
}

void WinGamepadHost::release_all() {
    std::lock_guard<std::mutex> life_lk(lifecycle_mu_);
    std::array<std::shared_ptr<SlotState>, kMaxGamepads> old_slots{};
    {
        std::lock_guard<std::mutex> lk(slots_mu_);
        old_slots.swap(slots_);
    }
    for (auto& s : old_slots) {
        if (s) teardown_slot(s);
    }
}

} // namespace novadesk

#else

// Portable stub when compiled outside Windows
namespace novadesk {

struct WinGamepadHost::VigemRuntime {};
struct WinGamepadHost::SlotState {
    SlotBackend backend = SlotBackend::None;
};

WinGamepadDriverStatus WinGamepadHost::query_driver_status() {
    return {};
}

WinGamepadHost::WinGamepadHost() = default;
WinGamepadHost::~WinGamepadHost() = default;

void WinGamepadHost::set_log_callback(std::function<void(const std::string&)> cb) {
    std::lock_guard<std::mutex> lk(cb_mu_);
    log_cb_ = std::move(cb);
}
void WinGamepadHost::set_feedback_callback(std::function<void(const GamepadFeedback&)> cb) {
    std::lock_guard<std::mutex> lk(cb_mu_);
    feedback_cb_ = std::move(cb);
}
void WinGamepadHost::set_raw_hid_out_callback(
    std::function<void(uint8_t, const uint8_t*, size_t)> cb) {
    std::lock_guard<std::mutex> lk(cb_mu_);
    raw_hid_out_cb_ = std::move(cb);
}
void WinGamepadHost::set_haptic_audio_callback(
    std::function<void(uint8_t, const int16_t*, size_t)> cb) {
    std::lock_guard<std::mutex> lk(cb_mu_);
    haptic_audio_cb_ = std::move(cb);
}
void WinGamepadHost::on_gamepad_connect(const GamepadInfo&) {}
void WinGamepadHost::on_gamepad_disconnect(uint8_t) {}
void WinGamepadHost::on_gamepad_state(const GamepadState&) {}
void WinGamepadHost::on_gamepad_raw_hid_in(uint8_t, const uint8_t*, size_t) {}
void WinGamepadHost::release_all() {}
bool WinGamepadHost::is_slot_connected(uint8_t) const { return false; }
WinGamepadHost::SlotBackend WinGamepadHost::slot_backend(uint8_t) const { return SlotBackend::None; }

} // namespace novadesk

#endif
