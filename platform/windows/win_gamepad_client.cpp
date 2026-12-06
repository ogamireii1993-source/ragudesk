#include "win_gamepad_client.hpp"
#include "win_wasapi_audio.hpp"
#include "../../core/dualsense_hid.hpp"

#ifdef _WIN32

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <setupapi.h>
#include <hidsdi.h>
#include <hidpi.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <utility>

namespace novadesk {

namespace {

struct XINPUT_GAMEPAD_ABI {
    WORD wButtons;
    BYTE bLeftTrigger;
    BYTE bRightTrigger;
    SHORT sThumbLX;
    SHORT sThumbLY;
    SHORT sThumbRX;
    SHORT sThumbRY;
};

struct XINPUT_STATE_ABI {
    DWORD dwPacketNumber;
    XINPUT_GAMEPAD_ABI Gamepad;
};

struct XINPUT_VIBRATION_ABI {
    WORD wLeftMotorSpeed;
    WORD wRightMotorSpeed;
};

using PFN_XInputGetState = DWORD(WINAPI*)(DWORD, XINPUT_STATE_ABI*);
using PFN_XInputSetState = DWORD(WINAPI*)(DWORD, XINPUT_VIBRATION_ABI*);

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

std::wstring to_lower_w(std::wstring s) {
    for (wchar_t& ch : s) {
        if (ch >= L'A' && ch <= L'Z') {
            ch = static_cast<wchar_t>(ch - L'A' + L'a');
        }
    }
    return s;
}

bool is_supported_sony_pid(uint16_t vid, uint16_t pid) {
    if (vid != kSonyVendorId) return false;
    return pid == kDualSenseProductId ||
           pid == kDualSenseEdgeProductId ||
           pid == kDualShock4V2ProductId ||
           pid == kDualShock4V1ProductId;
}

void append_rgf1_tlv(std::vector<uint8_t>& blob,
                     uint8_t report_id,
                     const uint8_t* data,
                     size_t len) {
    if (!data || len == 0 || len > 512) return;
    if (blob.empty()) {
        blob = {'R', 'G', 'F', '1'};
    }
    if (blob.size() + 3 + len > kMaxGamepadHidDescSize) return;
    blob.push_back(report_id);
    blob.push_back(static_cast<uint8_t>(len & 0xFFu));
    blob.push_back(static_cast<uint8_t>((len >> 8) & 0xFFu));
    blob.insert(blob.end(), data, data + len);
}

bool is_valid_ps_calib_report(const uint8_t* data, size_t len) {
    if (!data || len < 35) return false;
    auto get_i16 = [data](size_t off) -> int16_t {
        return static_cast<int16_t>(
            static_cast<uint16_t>(data[off]) |
            (static_cast<uint16_t>(data[off + 1]) << 8));
    };
    const int32_t speed_plus = get_i16(19);
    const int32_t speed_minus = get_i16(21);
    if (speed_plus + speed_minus <= 0) return false;

    const size_t pairs[6][2] = {
        {7, 9}, {11, 13}, {15, 17},
        {23, 25}, {27, 29}, {31, 33},
    };
    for (const auto& p : pairs) {
        if (get_i16(p[0]) == get_i16(p[1])) return false;
    }
    return true;
}

bool read_win_hid_feature(HANDLE h,
                          uint16_t feature_buf_len,
                          uint8_t report_id,
                          size_t expected_len,
                          std::vector<uint8_t>& out) {
    out.clear();
    size_t req_len = std::max<size_t>(expected_len, feature_buf_len);
    if (req_len == 0) return false;
    std::vector<uint8_t> tmp(req_len, 0);
    tmp[0] = report_id;
    if (!::HidD_GetFeature(h, tmp.data(), static_cast<ULONG>(tmp.size()))) {
        return false;
    }
    size_t copy_len = std::min<size_t>(expected_len, tmp.size());
    out.assign(tmp.begin(), tmp.begin() + static_cast<ptrdiff_t>(copy_len));
    return !out.empty();
}

bool write_hid_overlapped(HANDLE h,
                          HANDLE ev,
                          const uint8_t* data,
                          size_t len,
                          DWORD* out_err) {
    if (out_err) *out_err = ERROR_SUCCESS;
    if (h == INVALID_HANDLE_VALUE || !ev || !data || len == 0) {
        if (out_err) *out_err = ERROR_INVALID_PARAMETER;
        return false;
    }

    ::ResetEvent(ev);
    OVERLAPPED ov{};
    ov.hEvent = ev;
    DWORD written = 0;
    BOOL ok = ::WriteFile(h, data, static_cast<DWORD>(len), &written, &ov);
    DWORD last_err = ERROR_SUCCESS;
    if (!ok) {
        last_err = ::GetLastError();
        if (last_err == ERROR_IO_PENDING) {
            DWORD w = ::WaitForSingleObject(ev, 25);
            if (w == WAIT_OBJECT_0) {
                ok = ::GetOverlappedResult(h, &ov, &written, FALSE);
                if (!ok) last_err = ::GetLastError();
            } else {
                ::CancelIoEx(h, &ov);
                ::WaitForSingleObject(ev, 20);
                ok = FALSE;
                last_err = ERROR_TIMEOUT;
            }
        }
    }

    if (ok && written == static_cast<DWORD>(len)) {
        return true;
    }

    // Fallback for Bluetooth / strict HID stacks that reject WriteFile() for output reports
    if (::HidD_SetOutputReport(h, const_cast<uint8_t*>(data), static_cast<ULONG>(len))) {
        return true;
    }
    DWORD set_err = ::GetLastError();
    if (out_err) {
        *out_err = (last_err != ERROR_SUCCESS) ? last_err : set_err;
    }
    return false;
}

bool report_buttons_or_axes_changed(const uint8_t a[64], const uint8_t b[64], bool is_ds4) {
    if (is_ds4) {
        if (std::memcmp(a + 1, b + 1, 9) != 0) return true;
        if (std::memcmp(a + 35, b + 35, 8) != 0) return true;
        return false;
    }
    if (std::memcmp(a + 1, b + 1, 6) != 0) return true;
    if (std::memcmp(a + 8, b + 8, 3) != 0) return true;
    if (std::memcmp(a + 33, b + 33, 8) != 0) return true;
    return false;
}

void build_ds4_usb_output_from_feedback_local(const GamepadFeedback& fb,
                                              uint8_t usb32[kDs4UsbOutputSize]) {
    std::memset(usb32, 0, kDs4UsbOutputSize);
    usb32[0] = 0x05;
    uint8_t flags = 0;
    if ((fb.flags & GP_FB_RUMBLE) != 0) {
        flags |= 0x01u;
        usb32[4] = static_cast<uint8_t>(fb.high_freq_rumble >> 8);
        usb32[5] = static_cast<uint8_t>(fb.low_freq_rumble >> 8);
    }
    if ((fb.flags & GP_FB_LIGHTBAR) != 0) {
        flags |= 0x02u;
        usb32[6] = fb.led_r;
        usb32[7] = fb.led_g;
        usb32[8] = fb.led_b;
    }
    usb32[1] = flags;
}

GamepadState xinput_to_gamepad_state(uint8_t slot, uint32_t seq, const XINPUT_STATE_ABI& xs) {
    GamepadState gs{};
    gs.slot = slot;
    gs.seq = seq;
    gs.battery_level = 0xFF;

    const WORD b = xs.Gamepad.wButtons;
    uint32_t btns = 0;
    if (b & 0x0001u) btns |= GP_BTN_DPAD_UP;
    if (b & 0x0002u) btns |= GP_BTN_DPAD_DOWN;
    if (b & 0x0004u) btns |= GP_BTN_DPAD_LEFT;
    if (b & 0x0008u) btns |= GP_BTN_DPAD_RIGHT;
    if (b & 0x0010u) btns |= GP_BTN_START;
    if (b & 0x0020u) btns |= GP_BTN_BACK;
    if (b & 0x0040u) btns |= GP_BTN_LS;
    if (b & 0x0080u) btns |= GP_BTN_RS;
    if (b & 0x0100u) btns |= GP_BTN_LB;
    if (b & 0x0200u) btns |= GP_BTN_RB;
    if (b & 0x0400u) btns |= GP_BTN_GUIDE;
    if (b & 0x1000u) btns |= GP_BTN_A;
    if (b & 0x2000u) btns |= GP_BTN_B;
    if (b & 0x4000u) btns |= GP_BTN_X;
    if (b & 0x8000u) btns |= GP_BTN_Y;
    gs.buttons = btns;

    gs.lt = static_cast<uint16_t>(static_cast<uint16_t>(xs.Gamepad.bLeftTrigger) * 257u);
    gs.rt = static_cast<uint16_t>(static_cast<uint16_t>(xs.Gamepad.bRightTrigger) * 257u);
    gs.lx = xs.Gamepad.sThumbLX;
    gs.ly = static_cast<int16_t>(std::clamp<int32_t>(
        -static_cast<int32_t>(xs.Gamepad.sThumbLY), -32768, 32767));
    gs.rx = xs.Gamepad.sThumbRX;
    gs.ry = static_cast<int16_t>(std::clamp<int32_t>(
        -static_cast<int32_t>(xs.Gamepad.sThumbRY), -32768, 32767));
    return gs;
}

bool xinput_state_differs(const GamepadState& a, const GamepadState& b) {
    return a.buttons != b.buttons ||
           a.lx != b.lx || a.ly != b.ly ||
           a.rx != b.rx || a.ry != b.ry ||
           a.lt != b.lt || a.rt != b.rt;
}

} // namespace

struct WinGamepadClient::HidSlot {
    uint8_t slot = 0;
    GamepadInfo info{};
    std::wstring dev_path_lower;
    bool is_ds4 = false;
    bool is_bt = false;
    uint16_t input_report_len = 64;
    uint16_t output_report_len = 48;

    HANDLE handle = INVALID_HANDLE_VALUE;
    HANDLE stop_event = nullptr;
    std::atomic<bool> stop_flag{false};
    std::atomic<uint8_t> bt_out_seq{0};
    std::mutex write_mu;
    std::thread read_thread;

    std::mutex out_mu;
    std::condition_variable out_cv;
    std::deque<std::vector<uint8_t>> out_queue;
    std::thread write_thread;
    bool logged_first_out_ok = false;
    uint32_t out_err_count = 0;
};

struct WinGamepadClient::XInputSlot {
    uint8_t slot = 0;
    DWORD user_index = 0;
    GamepadInfo info{};
    GamepadState last_state{};
    bool has_last = false;
    uint32_t seq = 1;
    std::chrono::steady_clock::time_point last_send_ts{};
};

struct WinGamepadClient::XInputRuntime {
    HMODULE dll = nullptr;
    PFN_XInputGetState get_state = nullptr;
    PFN_XInputSetState set_state = nullptr;

    ~XInputRuntime() {
        unload();
    }

    bool ensure_loaded() {
        if (dll && get_state && set_state) return true;
        dll = ::LoadLibraryW(L"xinput1_4.dll");
        if (!dll) {
            dll = ::LoadLibraryW(L"xinput9_1_0.dll");
        }
        if (!dll) return false;

        // Ordinal 100 in xinput1_4.dll is XInputGetStateEx (also reports Xbox Guide button bit 0x0400)
        get_state = reinterpret_cast<PFN_XInputGetState>(
            ::GetProcAddress(dll, MAKEINTRESOURCEA(100)));
        if (!get_state) {
            get_state = reinterpret_cast<PFN_XInputGetState>(
                ::GetProcAddress(dll, "XInputGetState"));
        }
        set_state = reinterpret_cast<PFN_XInputSetState>(
            ::GetProcAddress(dll, "XInputSetState"));

        if (!get_state || !set_state) {
            ::FreeLibrary(dll);
            dll = nullptr;
            get_state = nullptr;
            set_state = nullptr;
            return false;
        }
        return true;
    }

    void unload() {
        if (dll) {
            ::FreeLibrary(dll);
            dll = nullptr;
        }
        get_state = nullptr;
        set_state = nullptr;
    }
};

struct WinGamepadClient::HapticAudioState {
    std::mutex mu;
    WinDualSenseHapticAudio audio;
    std::string last_hint;
    std::chrono::steady_clock::time_point last_open_attempt{};

    bool ensure_open(const std::string& hint = "") {
        std::lock_guard<std::mutex> lk(mu);
        if (!hint.empty()) last_hint = hint;
        if (audio.is_open()) return true;
        last_open_attempt = std::chrono::steady_clock::now();
        return audio.open(last_hint);
    }

    bool write_frames(const int16_t* pcm_4ch, size_t frames) {
        std::lock_guard<std::mutex> lk(mu);
        if (!audio.is_open()) {
            auto now = std::chrono::steady_clock::now();
            if (now - last_open_attempt < std::chrono::seconds(2)) {
                return false;
            }
            last_open_attempt = now;
            if (!audio.open(last_hint)) return false;
        }
        return audio.write_frames_4ch(pcm_4ch, frames);
    }

    void close() {
        std::lock_guard<std::mutex> lk(mu);
        audio.close();
    }
};

WinGamepadClient::WinGamepadClient()
    : xinput_(std::make_unique<XInputRuntime>()),
      haptic_audio_(std::make_unique<HapticAudioState>()) {}

WinGamepadClient::~WinGamepadClient() {
    stop();
}

void WinGamepadClient::log(const std::string& msg) const {
    if (on_log) {
        on_log(msg);
    } else {
        std::cerr << "[WinGamepadClient] " << msg << std::endl;
    }
}

int WinGamepadClient::alloc_slot_locked() const {
    for (int i = 0; i < static_cast<int>(kMaxGamepads); ++i) {
        if (!hid_slots_[static_cast<size_t>(i)] &&
            !xinput_slots_[static_cast<size_t>(i)]) {
            return i;
        }
    }
    return -1;
}

bool WinGamepadClient::start() {
    if (running_.exchange(true)) return true;

    // Initial scan_hid_devices() runs inside hid_scan_loop() on an MTA COM thread so
    // WinDualSenseHapticAudio stays in the same COM apartment as haptic_playback_loop().
    hid_scan_thread_ = std::thread(&WinGamepadClient::hid_scan_loop, this);
    xinput_thread_ = std::thread(&WinGamepadClient::xinput_poll_loop, this);
    haptic_thread_ = std::thread(&WinGamepadClient::haptic_playback_loop, this);
    return true;
}

void WinGamepadClient::stop() {
    if (!running_.exchange(false)) return;

    scan_cv_.notify_all();
    haptic_cv_.notify_all();

    if (hid_scan_thread_.joinable()) {
        hid_scan_thread_.join();
    }
    if (xinput_thread_.joinable()) {
        xinput_thread_.join();
    }

    std::array<std::shared_ptr<HidSlot>, kMaxGamepads> old_hid{};
    std::array<std::shared_ptr<XInputSlot>, kMaxGamepads> old_xinput{};
    std::vector<std::shared_ptr<HidSlot>> old_retired;
    {
        std::lock_guard<std::mutex> lk(slots_mu_);
        old_hid.swap(hid_slots_);
        old_xinput.swap(xinput_slots_);
        old_retired.swap(retired_hid_);
    }

    for (auto& hs : old_hid) {
        if (hs) teardown_hid_slot(hs, false);
    }
    for (auto& rs : old_retired) {
        if (rs) teardown_hid_slot(rs, false);
    }

    if (haptic_thread_.joinable()) {
        haptic_thread_.join();
    }
    if (haptic_audio_) {
        haptic_audio_->close();
    }
    {
        std::lock_guard<std::mutex> lk(haptic_mu_);
        haptic_queue_.clear();
    }
    if (xinput_) {
        xinput_->unload();
    }
    (void)old_xinput;
}

void WinGamepadClient::hid_scan_loop() {
    HRESULT hr = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    bool com_ok = SUCCEEDED(hr);

    scan_hid_devices();

    while (running_.load()) {
        std::unique_lock<std::mutex> lk(scan_cv_mu_);
        scan_cv_.wait_for(lk, std::chrono::milliseconds(1000),
                          [this]() { return !running_.load(); });
        if (!running_.load()) break;
        scan_hid_devices();
    }

    if (com_ok) ::CoUninitialize();
}

void WinGamepadClient::scan_hid_devices() {
    {
        std::vector<std::shared_ptr<HidSlot>> to_reap;
        {
            std::lock_guard<std::mutex> lk(slots_mu_);
            to_reap.swap(retired_hid_);
        }
        for (auto& old_hs : to_reap) {
            if (old_hs) teardown_hid_slot(old_hs, false);
        }
    }

    GUID hid_guid{};
    ::HidD_GetHidGuid(&hid_guid);

    HDEVINFO dev_info = ::SetupDiGetClassDevsW(
        &hid_guid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (dev_info == INVALID_HANDLE_VALUE) return;

    SP_DEVICE_INTERFACE_DATA if_data{};
    if_data.cbSize = sizeof(if_data);

    for (DWORD idx = 0;
         running_.load() && ::SetupDiEnumDeviceInterfaces(dev_info, nullptr, &hid_guid, idx, &if_data);
         ++idx) {
        DWORD req_size = 0;
        ::SetupDiGetDeviceInterfaceDetailW(dev_info, &if_data, nullptr, 0, &req_size, nullptr);
        if (req_size < sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W)) continue;

        std::vector<uint8_t> detail_buf(req_size, 0);
        auto* detail = reinterpret_cast<PSP_DEVICE_INTERFACE_DETAIL_DATA_W>(detail_buf.data());
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
        if (!::SetupDiGetDeviceInterfaceDetailW(dev_info, &if_data, detail, req_size, nullptr, nullptr)) {
            continue;
        }

        std::wstring dev_path(detail->DevicePath);
        std::wstring dev_path_lower = to_lower_w(dev_path);

        {
            std::lock_guard<std::mutex> lk(slots_mu_);
            bool already = false;
            for (const auto& hs : hid_slots_) {
                if (hs && hs->dev_path_lower == dev_path_lower) {
                    already = true;
                    break;
                }
            }
            if (already) continue;
        }

        HANDLE h = ::CreateFileW(
            dev_path.c_str(),
            GENERIC_READ | GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE,
            nullptr,
            OPEN_EXISTING,
            FILE_FLAG_OVERLAPPED,
            nullptr);
        if (h == INVALID_HANDLE_VALUE) continue;

        HIDD_ATTRIBUTES attrs{};
        attrs.Size = sizeof(attrs);
        if (!::HidD_GetAttributes(h, &attrs) ||
            !is_supported_sony_pid(attrs.VendorID, attrs.ProductID)) {
            ::CloseHandle(h);
            continue;
        }

        PHIDP_PREPARSED_DATA ppd = nullptr;
        HIDP_CAPS caps{};
        if (!::HidD_GetPreparsedData(h, &ppd)) {
            ::CloseHandle(h);
            continue;
        }
        NTSTATUS caps_rc = ::HidP_GetCaps(ppd, &caps);
        ::HidD_FreePreparsedData(ppd);
        if (caps_rc != HIDP_STATUS_SUCCESS ||
            caps.UsagePage != 0x0001u || caps.Usage != 0x0005u) {
            ::CloseHandle(h);
            continue;
        }

        // Guard against capturing RaguDesk's own virtual USB/IP DualSense if running locally
        wchar_t serial_w[128]{};
        if (::HidD_GetSerialNumberString(h, serial_w, sizeof(serial_w))) {
            if (std::wstring(serial_w) == L"RGDS0001") {
                ::CloseHandle(h);
                continue;
            }
        }

        wchar_t prod_w[128]{};
        std::string prod_name;
        if (::HidD_GetProductString(h, prod_w, sizeof(prod_w))) {
            prod_name = wide_to_utf8(prod_w);
        }

        GamepadType gtype = classify_gamepad_type(attrs.VendorID, attrs.ProductID);
        bool is_ds4 = (gtype == GamepadType::DUALSHOCK4);
        bool is_bt = (caps.InputReportByteLength >= 78u) ||
                     (caps.OutputReportByteLength >= 78u);
        GamepadTransport transport = is_bt ? GamepadTransport::RAW_HID_BT
                                           : GamepadTransport::RAW_HID_USB;

        GamepadInfo info{};
        info.type = gtype;
        info.transport = transport;
        info.vendor_id = attrs.VendorID;
        info.product_id = attrs.ProductID;
        info.version = attrs.VersionNumber ? attrs.VersionNumber : 0x0100u;
        info.capabilities = default_gamepad_caps(gtype, transport);
        info.name = prod_name.empty()
                        ? (is_ds4 ? "Wireless Controller" : "DualSense Wireless Controller")
                        : prod_name;

        // Read real hardware Feature Reports into "RGF1" TLV bundle (with validated factory defaults)
        std::vector<uint8_t> feat;
        uint16_t fbuf_len = caps.FeatureReportByteLength;
        bool need_fallback_id = false;
        bool has_haptic_audio = false;
        if (!is_ds4) {
            if (read_win_hid_feature(h, fbuf_len, 0x05, kDualSenseCalib05Size, feat) &&
                is_valid_ps_calib_report(feat.data(), feat.size())) {
                append_rgf1_tlv(info.hid_report_desc, 0x05, feat.data(), feat.size());
            } else {
                uint8_t def05[kDualSenseCalib05Size]{};
                dualsense_default_calibration_05(def05);
                append_rgf1_tlv(info.hid_report_desc, 0x05, def05, sizeof(def05));
            }
            if (read_win_hid_feature(h, fbuf_len, 0x09, kDualSensePairing09Size, feat) &&
                feat.size() >= 7) {
                append_rgf1_tlv(info.hid_report_desc, 0x09, feat.data(), feat.size());
            } else {
                need_fallback_id = true;
            }
            if (read_win_hid_feature(h, fbuf_len, 0x20, kDualSenseFirmware20Size, feat) &&
                feat.size() >= 46) {
                append_rgf1_tlv(info.hid_report_desc, 0x20, feat.data(), feat.size());
            } else {
                uint8_t def20[kDualSenseFirmware20Size]{};
                dualsense_default_firmware_20(def20);
                append_rgf1_tlv(info.hid_report_desc, 0x20, def20, sizeof(def20));
            }

            // Open 4ch WASAPI haptic speaker if DualSense USB audio device is present
            if (!is_bt && haptic_audio_ && haptic_audio_->ensure_open(info.name)) {
                info.capabilities |= GP_CAP_HAPTIC_AUDIO_4CH;
                has_haptic_audio = true;
            } else {
                info.capabilities = static_cast<uint16_t>(
                    info.capabilities & ~static_cast<uint16_t>(GP_CAP_HAPTIC_AUDIO_4CH));
            }
        } else {
            if (!is_bt && read_win_hid_feature(h, fbuf_len, 0x02, kDs4Calib02Size, feat) &&
                is_valid_ps_calib_report(feat.data(), feat.size())) {
                append_rgf1_tlv(info.hid_report_desc, 0x02, feat.data(), feat.size());
            } else {
                uint8_t def02[kDs4Calib02Size]{};
                ds4_default_calibration_02(def02);
                append_rgf1_tlv(info.hid_report_desc, 0x02, def02, sizeof(def02));
            }
            if (!is_bt && read_win_hid_feature(h, fbuf_len, 0x12, kDs4Mac12Size, feat) &&
                feat.size() >= 7) {
                append_rgf1_tlv(info.hid_report_desc, 0x12, feat.data(), feat.size());
            } else {
                need_fallback_id = true;
            }
            if (read_win_hid_feature(h, fbuf_len, 0xA3, kDs4FirmwareA3Size, feat) &&
                feat.size() >= 43) {
                append_rgf1_tlv(info.hid_report_desc, 0xA3, feat.data(), feat.size());
            } else {
                uint8_t defa3[kDs4FirmwareA3Size]{};
                ds4_default_firmware_a3(defa3);
                append_rgf1_tlv(info.hid_report_desc, 0xA3, defa3, sizeof(defa3));
            }
        }

        HANDLE stop_ev = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!stop_ev) {
            ::CloseHandle(h);
            continue;
        }

        auto hs = std::make_shared<HidSlot>();
        hs->dev_path_lower = std::move(dev_path_lower);
        hs->is_ds4 = is_ds4;
        hs->is_bt = is_bt;
        hs->input_report_len = caps.InputReportByteLength ? caps.InputReportByteLength : 64u;
        hs->output_report_len = caps.OutputReportByteLength
                                    ? caps.OutputReportByteLength
                                    : (is_bt ? 78u : (is_ds4 ? 32u : 48u));
        hs->handle = h;
        hs->stop_event = stop_ev;

        int slot_idx = -1;
        {
            std::lock_guard<std::mutex> lk(slots_mu_);
            bool dup = false;
            for (const auto& existing : hid_slots_) {
                if (existing && existing->dev_path_lower == hs->dev_path_lower) {
                    dup = true;
                    break;
                }
            }
            if (!dup) {
                slot_idx = alloc_slot_locked();
                if (slot_idx >= 0) {
                    if (need_fallback_id) {
                        if (!is_ds4) {
                            uint8_t def09[kDualSensePairing09Size]{};
                            dualsense_default_pairing_09(def09, static_cast<uint8_t>(slot_idx));
                            append_rgf1_tlv(info.hid_report_desc, 0x09, def09, sizeof(def09));
                        } else {
                            uint8_t def12[kDs4Mac12Size]{};
                            ds4_default_mac_12(def12, static_cast<uint8_t>(slot_idx));
                            append_rgf1_tlv(info.hid_report_desc, 0x12, def12, sizeof(def12));
                        }
                    }
                    info.slot = static_cast<uint8_t>(slot_idx);
                    hs->slot = info.slot;
                    hs->info = info;
                    hid_slots_[static_cast<size_t>(slot_idx)] = hs;
                }
            }
        }

        if (slot_idx < 0) {
            ::CloseHandle(stop_ev);
            ::CloseHandle(h);
            continue;
        }

        log("Attached Windows raw HID Sony controller on slot " + std::to_string(hs->slot) +
            " (" + info.name + ", " + (is_bt ? "Bluetooth" : "USB") +
            ", in=" + std::to_string(hs->input_report_len) +
            ", out=" + std::to_string(hs->output_report_len) +
            ", rgf1=" + std::to_string(info.hid_report_desc.size()) + "B" +
            ", haptic_4ch=" + (has_haptic_audio ? "yes" : "no") + ")");
        if (on_connect) on_connect(hs->info);
        hs->read_thread = std::thread(&WinGamepadClient::hid_read_loop, this, hs);
        hs->write_thread = std::thread(&WinGamepadClient::hid_write_loop, this, hs);
    }

    ::SetupDiDestroyDeviceInfoList(dev_info);
}

void WinGamepadClient::hid_read_loop(std::shared_ptr<HidSlot> hs) {
    HANDLE read_ev = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!read_ev) return;

    std::vector<uint8_t> raw(std::max<size_t>(hs->input_report_len, 128u), 0);
    uint8_t usb64[64]{};
    uint8_t last_sent[64]{};
    bool has_last = false;
    auto last_emit_ts = std::chrono::steady_clock::now();
    bool disconnected_by_hw = false;

    while (running_.load() && !hs->stop_flag.load()) {
        ::ResetEvent(read_ev);
        OVERLAPPED ov{};
        ov.hEvent = read_ev;
        DWORD bytes_read = 0;

        BOOL ok = ::ReadFile(hs->handle, raw.data(),
                             static_cast<DWORD>(hs->input_report_len),
                             &bytes_read, &ov);
        if (!ok) {
            DWORD err = ::GetLastError();
            if (err == ERROR_IO_PENDING) {
                HANDLE waits[2] = {hs->stop_event, read_ev};
                DWORD w = ::WaitForMultipleObjects(2, waits, FALSE, INFINITE);
                if (w == WAIT_OBJECT_0) {
                    ::CancelIoEx(hs->handle, &ov);
                    ::WaitForSingleObject(read_ev, 50);
                    break;
                }
                if (w != WAIT_OBJECT_0 + 1 ||
                    !::GetOverlappedResult(hs->handle, &ov, &bytes_read, FALSE)) {
                    disconnected_by_hw = true;
                    break;
                }
            } else {
                disconnected_by_hw = true;
                break;
            }
        }

        if (bytes_read == 0) continue;

        // Windows hidbth.sys pads ReadFile() to InputReportByteLength (78B) even for 10B basic 0x01 reports.
        size_t eff_len = static_cast<size_t>(bytes_read);
        if (hs->is_bt && raw[0] == 0x01) {
            eff_len = hs->is_ds4 ? kDs4BtBasicInputSize : kDualSenseBtBasicInputSize;
        }

        bool converted = hs->is_ds4
                             ? ds4_bt_input_to_usb(raw.data(), eff_len, usb64, false)
                             : dualsense_bt_input_to_usb(raw.data(), eff_len, usb64, false);
        if (!converted) continue;

        auto now = std::chrono::steady_clock::now();
        bool urgent = !has_last || report_buttons_or_axes_changed(usb64, last_sent, hs->is_ds4);
        if (!urgent && (now - last_emit_ts) < std::chrono::milliseconds(4)) {
            continue; // Cap idle IMU-only stream at ~250 Hz while keeping button/stick latency 0ms
        }

        std::memcpy(last_sent, usb64, sizeof(last_sent));
        has_last = true;
        last_emit_ts = now;

        if (on_raw_hid_in && running_.load() && !hs->stop_flag.load()) {
            on_raw_hid_in(hs->slot, usb64, sizeof(usb64));
        }
    }

    ::CloseHandle(read_ev);

    if (disconnected_by_hw && running_.load() && !hs->stop_flag.load()) {
        bool was_owner = false;
        {
            std::lock_guard<std::mutex> lk(slots_mu_);
            if (hid_slots_[hs->slot] == hs) {
                retired_hid_.push_back(std::move(hid_slots_[hs->slot]));
                was_owner = true;
            }
        }
        {
            std::lock_guard<std::mutex> lk(hs->write_mu);
            if (hs->handle != INVALID_HANDLE_VALUE) {
                ::CloseHandle(hs->handle);
                hs->handle = INVALID_HANDLE_VALUE;
            }
        }
        if (was_owner) {
            log("Detached raw HID controller on slot " + std::to_string(hs->slot));
            if (on_disconnect && running_.load()) on_disconnect(hs->slot);
        }
    }
}

void WinGamepadClient::teardown_hid_slot(const std::shared_ptr<HidSlot>& hs, bool emit_disc) {
    if (!hs) return;
    hs->stop_flag.store(true);
    if (hs->stop_event) {
        ::SetEvent(hs->stop_event);
    }
    hs->out_cv.notify_all();

    if (hs->read_thread.joinable() &&
        hs->read_thread.get_id() != std::this_thread::get_id()) {
        hs->read_thread.join();
    }
    if (hs->write_thread.joinable() &&
        hs->write_thread.get_id() != std::this_thread::get_id()) {
        hs->write_thread.join();
    }

    {
        std::lock_guard<std::mutex> lk(hs->write_mu);
        if (hs->handle != INVALID_HANDLE_VALUE) {
            ::CloseHandle(hs->handle);
            hs->handle = INVALID_HANDLE_VALUE;
        }
    }
    if (hs->stop_event) {
        ::CloseHandle(hs->stop_event);
        hs->stop_event = nullptr;
    }
    if (emit_disc && on_disconnect) {
        on_disconnect(hs->slot);
    }
}

void WinGamepadClient::hid_write_loop(std::shared_ptr<HidSlot> hs) {
    HANDLE write_ev = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!write_ev) return;

    while (running_.load() && !hs->stop_flag.load()) {
        std::vector<uint8_t> pkt;
        {
            std::unique_lock<std::mutex> lk(hs->out_mu);
            hs->out_cv.wait(lk, [this, &hs]() {
                return !running_.load() || hs->stop_flag.load() || !hs->out_queue.empty();
            });
            if (!running_.load() || hs->stop_flag.load()) break;
            if (hs->out_queue.empty()) continue;
            pkt = std::move(hs->out_queue.front());
            hs->out_queue.pop_front();
        }

        if (pkt.empty()) continue;
        DWORD err = ERROR_SUCCESS;
        bool ok = false;
        {
            std::lock_guard<std::mutex> lk(hs->write_mu);
            if (hs->handle == INVALID_HANDLE_VALUE) break;
            ok = write_hid_overlapped(hs->handle, write_ev, pkt.data(), pkt.size(), &err);
        }

        if (ok) {
            if (!hs->logged_first_out_ok) {
                hs->logged_first_out_ok = true;
                char dbg[160]{};
                if (!hs->is_ds4 && !hs->is_bt && pkt.size() >= 23 && pkt[0] == 0x02) {
                    std::snprintf(dbg, sizeof(dbg),
                                  "id=0x%02X len=%zu f0=0x%02X f1=0x%02X motors=(%u,%u) trig=(0x%02X,0x%02X)",
                                  pkt[0], pkt.size(), pkt[1], pkt[2], pkt[3], pkt[4], pkt[11], pkt[22]);
                } else if (!hs->is_ds4 && hs->is_bt && pkt.size() >= 25 && pkt[0] == 0x31) {
                    std::snprintf(dbg, sizeof(dbg),
                                  "bt id=0x%02X len=%zu f0=0x%02X f1=0x%02X motors=(%u,%u) trig=(0x%02X,0x%02X)",
                                  pkt[0], pkt.size(), pkt[3], pkt[4], pkt[5], pkt[6], pkt[13], pkt[24]);
                } else {
                    std::snprintf(dbg, sizeof(dbg), "id=0x%02X len=%zu", pkt[0], pkt.size());
                }
                log("Slot " + std::to_string(hs->slot) + " first HID output OK: " + std::string(dbg));
            }
        } else if (!hs->stop_flag.load() && running_.load()) {
            uint32_t ec = ++hs->out_err_count;
            if (ec <= 5u || (ec % 100u) == 0u) {
                log("Slot " + std::to_string(hs->slot) + " HID output failed (count=" +
                    std::to_string(ec) + ", err=" + std::to_string(err) +
                    ", len=" + std::to_string(pkt.size()) + ")");
            }
        }
    }

    ::CloseHandle(write_ev);
}

void WinGamepadClient::handle_raw_hid_out(uint8_t slot, const uint8_t* report, size_t len) {
    if (!running_.load() || slot >= kMaxGamepads || !report || len == 0) return;

    std::shared_ptr<HidSlot> hs;
    {
        std::lock_guard<std::mutex> lk(slots_mu_);
        hs = hid_slots_[slot];
    }
    if (!hs || hs->stop_flag.load()) return;

    std::vector<uint8_t> buf;
    if (!hs->is_ds4) {
        uint8_t ds_usb[kDualSenseUsbOutputSize]{};
        std::memcpy(ds_usb, report, std::min<size_t>(len, sizeof(ds_usb)));
        // DualSense firmware compatibility: some games/drivers emit HapticsSelect (0x02) with
        // non-zero motors without CompatibleVibration (0x01) or byte39 bit2; enable 0x01 safely.
        if (ds_usb[0] == 0x02 &&
            (ds_usb[1] & kDsOutFlag0HapticsSelect) != 0 &&
            (ds_usb[3] != 0 || ds_usb[4] != 0) &&
            (ds_usb[1] & kDsOutFlag0CompatibleVibration) == 0 &&
            (ds_usb[39] & 0x04u) == 0) {
            ds_usb[1] |= kDsOutFlag0CompatibleVibration;
        }

        if (!hs->is_bt) {
            size_t out_len = std::max<size_t>(hs->output_report_len, kDualSenseUsbOutputSize);
            buf.assign(out_len, 0);
            std::memcpy(buf.data(), ds_usb, sizeof(ds_usb));
        } else {
            uint8_t bt78[kDualSenseBtOutputSize]{};
            uint8_t seq = hs->bt_out_seq.fetch_add(1, std::memory_order_relaxed) & 0x0Fu;
            if (!dualsense_usb_output_to_bt(ds_usb, sizeof(ds_usb), seq, bt78)) {
                return;
            }
            size_t out_len = std::max<size_t>(hs->output_report_len, sizeof(bt78));
            buf.assign(out_len, 0);
            std::memcpy(buf.data(), bt78, sizeof(bt78));
        }
    } else {
        if (!hs->is_bt) {
            size_t out_len = std::max<size_t>(hs->output_report_len, kDs4UsbOutputSize);
            buf.assign(out_len, 0);
            std::memcpy(buf.data(), report, std::min<size_t>(len, out_len));
        } else {
            uint8_t bt78[kDs4BtOutputSize]{};
            if (!ds4_usb_output_to_bt(report, len, bt78)) {
                return;
            }
            size_t out_len = std::max<size_t>(hs->output_report_len, sizeof(bt78));
            buf.assign(out_len, 0);
            std::memcpy(buf.data(), bt78, sizeof(bt78));
        }
    }

    if (buf.empty()) return;
    {
        std::lock_guard<std::mutex> lk(hs->out_mu);
        if (hs->out_queue.size() >= 8u) {
            hs->out_queue.pop_front();
        }
        hs->out_queue.push_back(std::move(buf));
    }
    hs->out_cv.notify_one();
}

void WinGamepadClient::handle_feedback(const GamepadFeedback& fb) {
    if (!running_.load() || fb.slot >= kMaxGamepads) return;

    std::shared_ptr<HidSlot> hs;
    std::shared_ptr<XInputSlot> xs;
    {
        std::lock_guard<std::mutex> lk(slots_mu_);
        hs = hid_slots_[fb.slot];
        xs = xinput_slots_[fb.slot];
    }

    if (hs) {
        if (!hs->is_ds4) {
            uint8_t usb48[kDualSenseUsbOutputSize]{};
            build_dualsense_usb_output_from_feedback(fb, usb48);
            handle_raw_hid_out(fb.slot, usb48, sizeof(usb48));
        } else {
            uint8_t usb32[kDs4UsbOutputSize]{};
            build_ds4_usb_output_from_feedback_local(fb, usb32);
            handle_raw_hid_out(fb.slot, usb32, sizeof(usb32));
        }
        return;
    }

    if (xs && xinput_ && xinput_->set_state) {
        XINPUT_VIBRATION_ABI vib{};
        if ((fb.flags & GP_FB_RUMBLE) != 0) {
            vib.wLeftMotorSpeed = fb.low_freq_rumble;
            vib.wRightMotorSpeed = fb.high_freq_rumble;
        }
        xinput_->set_state(xs->user_index, &vib);
    }
}

void WinGamepadClient::xinput_poll_loop() {
    if (!xinput_ || !xinput_->ensure_loaded()) {
        log("XInput DLL unavailable — Xbox controller polling disabled.");
        return;
    }

    std::array<std::shared_ptr<XInputSlot>, kMaxGamepads> by_user{};

    while (running_.load()) {
        auto now = std::chrono::steady_clock::now();

        for (DWORD u = 0; u < kMaxGamepads; ++u) {
            XINPUT_STATE_ABI xs{};
            DWORD rc = xinput_->get_state(u, &xs);
            auto& cur = by_user[u];

            if (rc != ERROR_SUCCESS) {
                if (cur) {
                    uint8_t slot = cur->slot;
                    {
                        std::lock_guard<std::mutex> lk(slots_mu_);
                        if (xinput_slots_[slot] == cur) {
                            xinput_slots_[slot].reset();
                        }
                    }
                    cur.reset();
                    log("Detached XInput controller on slot " + std::to_string(slot));
                    if (on_disconnect && running_.load()) on_disconnect(slot);
                }
                continue;
            }

            if (!cur) {
                auto ns = std::make_shared<XInputSlot>();
                ns->user_index = u;
                GamepadInfo info{};
                info.type = GamepadType::XBOX360;
                info.transport = GamepadTransport::ABSTRACT;
                info.vendor_id = kXboxVendorId;
                info.product_id = kXbox360ProductId;
                info.version = 0x0100u;
                info.capabilities = default_gamepad_caps(GamepadType::XBOX360,
                                                         GamepadTransport::ABSTRACT);
                info.name = "Xbox Controller (XInput #" + std::to_string(u + 1) + ")";

                int slot_idx = -1;
                {
                    std::lock_guard<std::mutex> lk(slots_mu_);
                    slot_idx = alloc_slot_locked();
                    if (slot_idx >= 0) {
                        info.slot = static_cast<uint8_t>(slot_idx);
                        ns->slot = info.slot;
                        ns->info = info;
                        xinput_slots_[static_cast<size_t>(slot_idx)] = ns;
                    }
                }
                if (slot_idx < 0) continue;

                cur = ns;
                log("Attached XInput controller on slot " + std::to_string(cur->slot) +
                    " (user=" + std::to_string(u) + ")");
                if (on_connect && running_.load()) on_connect(cur->info);
            }

            GamepadState gs = xinput_to_gamepad_state(cur->slot, cur->seq, xs);
            bool changed = !cur->has_last || xinput_state_differs(gs, cur->last_state);
            bool keepalive = (now - cur->last_send_ts) >= std::chrono::milliseconds(200);
            if (changed || keepalive) {
                cur->seq++;
                gs.seq = cur->seq;
                cur->last_state = gs;
                cur->has_last = true;
                cur->last_send_ts = now;
                if (on_state && running_.load()) on_state(gs);
            }
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(4));
    }
}

void WinGamepadClient::push_haptic_audio_4ch(uint8_t slot,
                                             const int16_t* pcm_4ch,
                                             size_t frames) {
    if (!running_.load() || slot >= kMaxGamepads || !pcm_4ch || frames == 0) return;

    {
        std::lock_guard<std::mutex> lk(slots_mu_);
        if (!hid_slots_[slot] || hid_slots_[slot]->is_ds4) return;
    }

    std::vector<int16_t> chunk(pcm_4ch, pcm_4ch + frames * 4u);
    {
        std::lock_guard<std::mutex> lk(haptic_mu_);
        if (haptic_queue_.size() >= 24u) {
            haptic_queue_.pop_front();
        }
        haptic_queue_.push_back(std::move(chunk));
    }
    haptic_cv_.notify_one();
}

void WinGamepadClient::haptic_playback_loop() {
    HRESULT hr = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    bool com_ok = SUCCEEDED(hr);

    while (running_.load()) {
        std::vector<int16_t> chunk;
        {
            std::unique_lock<std::mutex> lk(haptic_mu_);
            haptic_cv_.wait_for(lk, std::chrono::milliseconds(100), [this]() {
                return !running_.load() || !haptic_queue_.empty();
            });
            if (!running_.load()) break;
            if (haptic_queue_.empty()) continue;
            chunk = std::move(haptic_queue_.front());
            haptic_queue_.pop_front();
        }

        if (haptic_audio_ && !chunk.empty()) {
            haptic_audio_->write_frames(chunk.data(), chunk.size() / 4u);
        }
    }

    if (haptic_audio_) {
        haptic_audio_->close();
    }
    if (com_ok) ::CoUninitialize();
}

} // namespace novadesk

#else

namespace novadesk {

struct WinGamepadClient::HidSlot {};
struct WinGamepadClient::XInputSlot {};
struct WinGamepadClient::XInputRuntime {};
struct WinGamepadClient::HapticAudioState {};

WinGamepadClient::WinGamepadClient() = default;
WinGamepadClient::~WinGamepadClient() = default;

bool WinGamepadClient::start() { return false; }
void WinGamepadClient::stop() {}
void WinGamepadClient::handle_feedback(const GamepadFeedback&) {}
void WinGamepadClient::handle_raw_hid_out(uint8_t, const uint8_t*, size_t) {}
void WinGamepadClient::push_haptic_audio_4ch(uint8_t, const int16_t*, size_t) {}

} // namespace novadesk

#endif
