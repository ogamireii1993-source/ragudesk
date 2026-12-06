#include "linux_gamepad_host.hpp"

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <linux/input-event-codes.h>
#include <linux/uhid.h>
#include <linux/uinput.h>
#include <poll.h>
#include <pulse/channelmap.h>
#include <pulse/error.h>
#include <pulse/simple.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <unordered_map>
#include <vector>

namespace novadesk {

namespace {

bool run_command_capture(const std::vector<std::string>& args, std::string& stdout_out) {
    stdout_out.clear();
    if (args.empty()) return false;

    int pipefd[2]{-1, -1};
    if (::pipe2(pipefd, O_CLOEXEC) != 0) {
        return false;
    }

    pid_t pid = ::fork();
    if (pid < 0) {
        ::close(pipefd[0]);
        ::close(pipefd[1]);
        return false;
    }

    if (pid == 0) {
        ::dup2(pipefd[1], STDOUT_FILENO);
        int devnull = ::open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            ::dup2(devnull, STDERR_FILENO);
            ::close(devnull);
        }
        ::close(pipefd[0]);
        ::close(pipefd[1]);

        std::vector<char*> argv;
        argv.reserve(args.size() + 1);
        for (const auto& a : args) {
            argv.push_back(const_cast<char*>(a.c_str()));
        }
        argv.push_back(nullptr);
        ::execvp(argv[0], argv.data());
        ::_exit(127);
    }

    ::close(pipefd[1]);
    char buf[256];
    for (;;) {
        ssize_t n = ::read(pipefd[0], buf, sizeof(buf));
        if (n > 0) {
            stdout_out.append(buf, static_cast<size_t>(n));
        } else if (n == 0) {
            break;
        } else if (errno != EINTR) {
            break;
        }
    }
    ::close(pipefd[0]);

    int status = 0;
    while (::waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) return false;
    }
    while (!stdout_out.empty() &&
           (stdout_out.back() == '\n' || stdout_out.back() == '\r' || stdout_out.back() == ' ')) {
        stdout_out.pop_back();
    }
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

bool write_uhid_event_raw(int fd, const uhid_event& ev) {
    if (fd < 0) return false;
    for (int attempt = 0; attempt < 5; ++attempt) {
        ssize_t n = ::write(fd, &ev, sizeof(ev));
        if (n == static_cast<ssize_t>(sizeof(ev))) {
            return true;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            struct pollfd pfd{fd, POLLOUT, 0};
            ::poll(&pfd, 1, 20);
            continue;
        }
        return false;
    }
    return false;
}

bool validate_dualsense_calib_05(const uint8_t* data, size_t len) {
    if (!data || len < 35 || data[0] != 0x05) return false;
    int32_t speed_2x = static_cast<int32_t>(detail::get_le16s(data + 19)) +
                       static_cast<int32_t>(detail::get_le16s(data + 21));
    if (speed_2x <= 0) return false;
    for (int axis = 0; axis < 3; ++axis) {
        int32_t bias = detail::get_le16s(data + 1 + axis * 2);
        int32_t plus = detail::get_le16s(data + 7 + axis * 4);
        int32_t minus = detail::get_le16s(data + 9 + axis * 4);
        int32_t denom = (plus - bias) + (bias - minus);
        if (denom <= 0) return false;
    }
    for (int axis = 0; axis < 3; ++axis) {
        int32_t plus = detail::get_le16s(data + 23 + axis * 4);
        int32_t minus = detail::get_le16s(data + 25 + axis * 4);
        if (plus - minus <= 0) return false;
    }
    return true;
}

bool validate_ds4_calib_02(const uint8_t* data, size_t len) {
    if (!data || len < 35 || data[0] != 0x02) return false;
    int32_t speed_2x = static_cast<int32_t>(detail::get_le16s(data + 19)) +
                       static_cast<int32_t>(detail::get_le16s(data + 21));
    if (speed_2x <= 0) return false;
    for (int axis = 0; axis < 3; ++axis) {
        int32_t bias = detail::get_le16s(data + 1 + axis * 2);
        int32_t plus = detail::get_le16s(data + 7 + axis * 4);
        int32_t minus = detail::get_le16s(data + 9 + axis * 4);
        int32_t denom = (plus - bias) + (bias - minus);
        if (denom <= 0) return false;
    }
    for (int axis = 0; axis < 3; ++axis) {
        int32_t plus = detail::get_le16s(data + 23 + axis * 4);
        int32_t minus = detail::get_le16s(data + 25 + axis * 4);
        if (plus - minus <= 0) return false;
    }
    return true;
}

bool has_nonzero_mac(const uint8_t* mac6) {
    if (!mac6) return false;
    for (int i = 0; i < 6; ++i) {
        if (mac6[i] != 0) return true;
    }
    return false;
}

std::string format_mac_reversed(const uint8_t* mac_lsb_first) {
    char buf[32]{};
    std::snprintf(buf, sizeof(buf), "%02x:%02x:%02x:%02x:%02x:%02x",
                  mac_lsb_first[5], mac_lsb_first[4], mac_lsb_first[3],
                  mac_lsb_first[2], mac_lsb_first[1], mac_lsb_first[0]);
    return std::string(buf);
}

size_t dualsense_feature_default_size(uint8_t rnum) {
    switch (rnum) {
        case 0x05: return 41;
        case 0x08: return 48;
        case 0x09: return 20;
        case 0x0A: return 27;
        case 0x20: return 64;
        case 0x21: return 5;
        case 0x22: return 64;
        case 0x80: return 64;
        case 0x81: return 64;
        case 0x82: return 10;
        case 0x83: return 64;
        case 0x84: return 64;
        case 0x85: return 3;
        case 0xA0: return 2;
        case 0xE0: return 64;
        case 0xF0: return 64;
        case 0xF1: return 64;
        case 0xF2: return 16;
        case 0xF4: return 64;
        case 0xF5: return 4;
        default: return 0;
    }
}

size_t ds4_feature_default_size(uint8_t rnum) {
    switch (rnum) {
        case 0x02: return 37;
        case 0x04: return 42;
        case 0x12: return 16;
        case 0x13: return 23;
        case 0x14: return 17;
        case 0x15: return 44;
        case 0xA3: return 49;
        case 0xF0: return 64;
        case 0xF1: return 64;
        case 0xF2: return 16;
        default: return 0;
    }
}

bool setup_uinput_abs(int fd, uint16_t code, int32_t min_v, int32_t max_v,
                      int32_t fuzz = 0, int32_t flat = 0) {
    if (::ioctl(fd, UI_SET_ABSBIT, static_cast<int>(code)) < 0) return false;
    uinput_abs_setup abs_setup{};
    abs_setup.code = code;
    abs_setup.absinfo.minimum = min_v;
    abs_setup.absinfo.maximum = max_v;
    abs_setup.absinfo.fuzz = fuzz;
    abs_setup.absinfo.flat = flat;
    abs_setup.absinfo.resolution = 0;
    abs_setup.absinfo.value = (min_v < 0 && max_v > 0) ? 0 : min_v;
    return ::ioctl(fd, UI_ABS_SETUP, &abs_setup) == 0;
}

void wake_eventfd(int wake_fd) {
    if (wake_fd < 0) return;
    uint64_t one = 1;
    ssize_t r = ::write(wake_fd, &one, sizeof(one));
    (void)r;
}

const char* transport_name(GamepadTransport t) {
    switch (t) {
        case GamepadTransport::RAW_HID_USB: return "USB";
        case GamepadTransport::RAW_HID_BT:  return "BT";
        case GamepadTransport::ABSTRACT:    return "Abstract";
    }
    return "Unknown";
}

} // namespace

// ============================================================================
// DualShock 4 USB 0x01 / 0x05 Helpers
// ============================================================================

void build_ds4_usb_input_from_state(const GamepadState& state,
                                    uint8_t usb64[kDs4UsbInputSize]) {
    std::memset(usb64, 0, kDs4UsbInputSize);
    usb64[0] = 0x01;

    auto axis_i16_to_u8 = [](int16_t v) -> uint8_t {
        return static_cast<uint8_t>((static_cast<int32_t>(v) + 32768) >> 8);
    };

    usb64[1] = axis_i16_to_u8(state.lx);
    usb64[2] = axis_i16_to_u8(state.ly);
    usb64[3] = axis_i16_to_u8(state.rx);
    usb64[4] = axis_i16_to_u8(state.ry);

    bool up = (state.buttons & GP_BTN_DPAD_UP) != 0;
    bool down = (state.buttons & GP_BTN_DPAD_DOWN) != 0;
    bool left = (state.buttons & GP_BTN_DPAD_LEFT) != 0;
    bool right = (state.buttons & GP_BTN_DPAD_RIGHT) != 0;
    uint8_t hat = 8;
    if (up && right) hat = 1;
    else if (right && down) hat = 3;
    else if (down && left) hat = 5;
    else if (left && up) hat = 7;
    else if (up) hat = 0;
    else if (right) hat = 2;
    else if (down) hat = 4;
    else if (left) hat = 6;

    uint8_t b0 = hat;
    if (state.buttons & GP_BTN_X) b0 |= 0x10u; // Square
    if (state.buttons & GP_BTN_A) b0 |= 0x20u; // Cross
    if (state.buttons & GP_BTN_B) b0 |= 0x40u; // Circle
    if (state.buttons & GP_BTN_Y) b0 |= 0x80u; // Triangle
    usb64[5] = b0;

    uint8_t b1 = 0;
    if (state.buttons & GP_BTN_LB) b1 |= 0x01u;
    if (state.buttons & GP_BTN_RB) b1 |= 0x02u;
    if (state.lt > 0x1000u) b1 |= 0x04u;
    if (state.rt > 0x1000u) b1 |= 0x08u;
    if (state.buttons & GP_BTN_BACK) b1 |= 0x10u;
    if (state.buttons & GP_BTN_START) b1 |= 0x20u;
    if (state.buttons & GP_BTN_LS) b1 |= 0x40u;
    if (state.buttons & GP_BTN_RS) b1 |= 0x80u;
    usb64[6] = b1;

    uint8_t b2 = static_cast<uint8_t>((state.seq & 0x3Fu) << 2);
    if (state.buttons & GP_BTN_GUIDE) b2 |= 0x01u;
    if (state.buttons & GP_BTN_TOUCHPAD) b2 |= 0x02u;
    usb64[7] = b2;

    usb64[8] = static_cast<uint8_t>(state.lt >> 8);
    usb64[9] = static_cast<uint8_t>(state.rt >> 8);

    if ((state.flags & GP_STATE_HAS_IMU) != 0) {
        constexpr double kRadToRawGyro = 16.0 * (180.0 / 3.14159265358979323846);
        constexpr double kMs2ToRawAccel = 8192.0 / 9.80665;
        detail::put_le16(usb64 + 10, static_cast<uint16_t>((state.sensor_timestamp_us * 3u) / 16u));
        detail::put_le16s(usb64 + 13, detail::clamp_i16(state.gyro_x * kRadToRawGyro));
        detail::put_le16s(usb64 + 15, detail::clamp_i16(state.gyro_y * kRadToRawGyro));
        detail::put_le16s(usb64 + 17, detail::clamp_i16(state.gyro_z * kRadToRawGyro));
        detail::put_le16s(usb64 + 19, detail::clamp_i16(state.accel_x * kMs2ToRawAccel));
        detail::put_le16s(usb64 + 21, detail::clamp_i16(state.accel_y * kMs2ToRawAccel));
        detail::put_le16s(usb64 + 23, detail::clamp_i16(state.accel_z * kMs2ToRawAccel));
    }

    uint8_t pct = (state.battery_level == 0xFFu)
                      ? 100u
                      : std::min<uint8_t>(state.battery_level, 100u);
    uint8_t bat_lvl = std::min<uint8_t>(static_cast<uint8_t>(pct / 10u), 10u);
    usb64[30] = static_cast<uint8_t>(bat_lvl | (state.battery_charging ? 0x10u : 0x00u));

    usb64[33] = 1; // 1 touch packet
    for (int p = 0; p < 2; ++p) {
        size_t off = 35u + static_cast<size_t>(p) * 4u;
        if ((state.flags & GP_STATE_HAS_TOUCH) != 0 && state.touch[p].active != 0) {
            uint16_t tx = std::min<uint16_t>(state.touch[p].x, 1919);
            uint16_t ty = std::min<uint16_t>(state.touch[p].y, 941);
            usb64[off + 0] = static_cast<uint8_t>(state.touch[p].id & 0x7Fu);
            usb64[off + 1] = static_cast<uint8_t>(tx & 0xFFu);
            usb64[off + 2] = static_cast<uint8_t>(((tx >> 8) & 0x0Fu) | ((ty & 0x0Fu) << 4));
            usb64[off + 3] = static_cast<uint8_t>((ty >> 4) & 0xFFu);
        } else {
            usb64[off + 0] = 0x80u;
        }
    }
}

bool parse_ds4_usb_input_to_state(const uint8_t usb64[kDs4UsbInputSize],
                                  GamepadState& out) {
    if (!usb64 || usb64[0] != 0x01) return false;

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

bool parse_ds4_usb_output_to_feedback(uint8_t slot,
                                      const uint8_t* usb,
                                      size_t len,
                                      GamepadFeedback& out) {
    if (!usb || len < 6 || usb[0] != 0x05) return false;
    out = GamepadFeedback{};
    out.slot = slot;
    uint8_t f0 = usb[1];
    if ((f0 & 0x01u) != 0) {
        out.flags |= GP_FB_RUMBLE;
        out.high_freq_rumble = static_cast<uint16_t>(static_cast<uint16_t>(usb[4]) * 257u);
        out.low_freq_rumble = static_cast<uint16_t>(static_cast<uint16_t>(usb[5]) * 257u);
    }
    if ((f0 & 0x02u) != 0 && len >= 9) {
        out.flags |= GP_FB_LIGHTBAR;
        out.led_r = usb[6];
        out.led_g = usb[7];
        out.led_b = usb[8];
    }
    return out.flags != GP_FB_NONE;
}

size_t normalize_dualsense_uhid_output_size(bool is_ds4,
                                            const uint8_t* data,
                                            size_t len) {
    if (!is_ds4 && data && len > kDualSenseUsbOutputSize && data[0] == 0x02) {
        bool trailing_zero = true;
        for (size_t i = kDualSenseUsbOutputSize; i < len; ++i) {
            if (data[i] != 0) {
                trailing_zero = false;
                break;
            }
        }
        if (trailing_zero) {
            return kDualSenseUsbOutputSize;
        }
    }
    return len;
}

// ============================================================================
// LinuxGamepadHost::SlotState
// ============================================================================

struct LinuxGamepadHost::SlotState {
    uint8_t slot = 0;
    GamepadInfo info{};
    SlotBackend backend = SlotBackend::None;
    bool is_ds4 = false;

    int fd = -1;
    int wake_fd = -1;
    std::atomic<bool> stop_flag{false};
    std::mutex write_mu;
    std::thread io_thread;

    // DualSense feature report cache
    uint8_t ds_calib_05[kDualSenseCalib05Size]{};
    uint8_t ds_pair_09[kDualSensePairing09Size]{};
    uint8_t ds_fw_20[kDualSenseFirmware20Size]{};

    // DualShock 4 feature report cache
    uint8_t ds4_calib_02[kDs4Calib02Size]{};
    uint8_t ds4_mac_12[kDs4Mac12Size]{};
    uint8_t ds4_fw_a3[kDs4FirmwareA3Size]{};

    std::unordered_map<uint8_t, std::vector<uint8_t>> extra_features;

    // Last USB input report (for UHID_GET_REPORT input queries)
    std::mutex last_input_mu;
    std::array<uint8_t, 64> last_usb_input{};
    bool has_last_input = false;

    // 4-channel PipeWire / PulseAudio virtual DualSense haptics sink
    std::atomic<int> pactl_module_id{-1};
    std::thread haptic_thread;

    // One-time diagnostic flags for UHID output reports per slot
    std::atomic<bool> logged_first_uhid_out{false};
    std::atomic<bool> logged_first_trigger_out{false};
    std::atomic<bool> logged_first_rumble_out{false};
};

// ============================================================================
// LinuxGamepadHost Implementation
// ============================================================================

LinuxGamepadHost::LinuxGamepadHost() = default;

LinuxGamepadHost::~LinuxGamepadHost() {
    release_all();
}

void LinuxGamepadHost::set_log_callback(std::function<void(const std::string&)> cb) {
    std::lock_guard<std::mutex> lk(cb_mu_);
    log_cb_ = std::move(cb);
}

void LinuxGamepadHost::set_uhid_needed_callback(std::function<void()> cb) {
    std::lock_guard<std::mutex> lk(cb_mu_);
    uhid_needed_cb_ = std::move(cb);
}

void LinuxGamepadHost::set_feedback_callback(std::function<void(const GamepadFeedback&)> cb) {
    std::lock_guard<std::mutex> lk(cb_mu_);
    feedback_cb_ = std::move(cb);
}

void LinuxGamepadHost::set_raw_hid_out_callback(
    std::function<void(uint8_t slot, const uint8_t* report, size_t len)> cb) {
    std::lock_guard<std::mutex> lk(cb_mu_);
    raw_hid_out_cb_ = std::move(cb);
}

void LinuxGamepadHost::set_haptic_audio_callback(
    std::function<void(uint8_t slot, const int16_t* pcm_4ch, size_t frames)> cb) {
    std::lock_guard<std::mutex> lk(cb_mu_);
    haptic_audio_cb_ = std::move(cb);
}

void LinuxGamepadHost::log(const std::string& msg) const {
    std::function<void(const std::string&)> cb;
    {
        std::lock_guard<std::mutex> lk(cb_mu_);
        cb = log_cb_;
    }
    if (cb) {
        cb(msg);
    } else {
        std::cerr << "[LinuxGamepadHost] " << msg << std::endl;
    }
}

void LinuxGamepadHost::emit_uhid_needed() const {
    std::function<void()> cb;
    {
        std::lock_guard<std::mutex> lk(cb_mu_);
        cb = uhid_needed_cb_;
    }
    if (cb) cb();
}

void LinuxGamepadHost::emit_feedback(const GamepadFeedback& fb) {
    std::function<void(const GamepadFeedback&)> cb;
    {
        std::lock_guard<std::mutex> lk(cb_mu_);
        cb = feedback_cb_;
    }
    if (cb) cb(fb);
}

void LinuxGamepadHost::emit_raw_hid_out(uint8_t slot, const uint8_t* data, size_t len) {
    std::function<void(uint8_t, const uint8_t*, size_t)> cb;
    {
        std::lock_guard<std::mutex> lk(cb_mu_);
        cb = raw_hid_out_cb_;
    }
    if (cb) cb(slot, data, len);
}

void LinuxGamepadHost::emit_haptic_audio(uint8_t slot, const int16_t* pcm_4ch, size_t frames) {
    std::function<void(uint8_t, const int16_t*, size_t)> cb;
    {
        std::lock_guard<std::mutex> lk(cb_mu_);
        cb = haptic_audio_cb_;
    }
    if (cb) cb(slot, pcm_4ch, frames);
}

bool LinuxGamepadHost::has_uhid_access() const {
    return ::access("/dev/uhid", R_OK | W_OK) == 0;
}

bool LinuxGamepadHost::is_slot_connected(uint8_t slot) const {
    if (slot >= kMaxGamepads) return false;
    std::lock_guard<std::mutex> lk(slots_mu_);
    return slots_[slot] != nullptr && slots_[slot]->backend != SlotBackend::None;
}

LinuxGamepadHost::SlotBackend LinuxGamepadHost::slot_backend(uint8_t slot) const {
    if (slot >= kMaxGamepads) return SlotBackend::None;
    std::lock_guard<std::mutex> lk(slots_mu_);
    return slots_[slot] ? slots_[slot]->backend : SlotBackend::None;
}

bool LinuxGamepadHost::has_haptic_audio_sink(uint8_t slot) const {
    if (slot >= kMaxGamepads) return false;
    std::lock_guard<std::mutex> lk(slots_mu_);
    return slots_[slot] && slots_[slot]->pactl_module_id.load() >= 0;
}

void LinuxGamepadHost::on_gamepad_connect(const GamepadInfo& info) {
    if (info.slot >= kMaxGamepads) {
        log("Ignoring gamepad connect with invalid slot " + std::to_string(info.slot));
        return;
    }

    bool notify_uhid_needed = false;
    {
        std::lock_guard<std::mutex> life_lk(lifecycle_mu_);

        // Tear down any previously occupied slot outside slots_mu_ to prevent deadlock
        std::shared_ptr<SlotState> prev;
        {
            std::lock_guard<std::mutex> lk(slots_mu_);
            prev = std::move(slots_[info.slot]);
        }
        if (prev) {
            teardown_slot(prev);
        }

        auto s = std::make_shared<SlotState>();
        s->slot = info.slot;
        s->info = info;

        bool want_dualsense = (info.type == GamepadType::DUALSENSE ||
                               info.type == GamepadType::DUALSENSE_EDGE);
        bool want_ds4 = (info.type == GamepadType::DUALSHOCK4);

        bool ok = false;
        if (want_dualsense || want_ds4) {
            ok = setup_uhid_slot(s, info, want_ds4);
            if (!ok) {
                if (!has_uhid_access()) {
                    notify_uhid_needed = true;
                }
                log("UHID unavailable for slot " + std::to_string(info.slot) +
                    " — falling back to /dev/uinput Xbox 360 mode so controller stays usable.");
                ok = setup_uinput_xbox360_slot(s, info);
            }
        } else {
            ok = setup_uinput_xbox360_slot(s, info);
        }

        if (!ok) {
            log("Failed to initialize virtual gamepad for slot " + std::to_string(info.slot));
            teardown_slot(s);
        } else {
            // DualSense 4-Channel HD Voice-Coil Haptics virtual sink (PipeWire / PulseAudio)
            if (want_dualsense && (info.capabilities & GP_CAP_HAPTIC_AUDIO_4CH) != 0) {
                start_haptic_audio_capture(s);
            }

            std::shared_ptr<SlotState> raced;
            {
                std::lock_guard<std::mutex> lk(slots_mu_);
                raced = std::move(slots_[info.slot]);
                slots_[info.slot] = s;
            }
            if (raced) {
                teardown_slot(raced);
            }
        }
    }

    if (notify_uhid_needed) {
        emit_uhid_needed();
    }
}

void LinuxGamepadHost::on_gamepad_disconnect(uint8_t slot) {
    if (slot >= kMaxGamepads) return;
    std::lock_guard<std::mutex> life_lk(lifecycle_mu_);
    std::shared_ptr<SlotState> prev;
    {
        std::lock_guard<std::mutex> lk(slots_mu_);
        prev = std::move(slots_[slot]);
    }
    if (prev) {
        teardown_slot(prev);
    }
}

void LinuxGamepadHost::upgrade_fallback_slots() {
    if (!has_uhid_access()) return;

    std::lock_guard<std::mutex> life_lk(lifecycle_mu_);
    for (uint8_t slot = 0; slot < kMaxGamepads; ++slot) {
        std::shared_ptr<SlotState> cur;
        {
            std::lock_guard<std::mutex> lk(slots_mu_);
            cur = slots_[slot];
        }
        if (!cur || cur->backend != SlotBackend::UinputXbox360) continue;

        bool want_dualsense = (cur->info.type == GamepadType::DUALSENSE ||
                               cur->info.type == GamepadType::DUALSENSE_EDGE);
        bool want_ds4 = (cur->info.type == GamepadType::DUALSHOCK4);
        if (!want_dualsense && !want_ds4) continue;

        GamepadInfo info = cur->info;
        auto upgraded = std::make_shared<SlotState>();
        upgraded->slot = info.slot;
        upgraded->info = info;

        if (!setup_uhid_slot(upgraded, info, want_ds4)) {
            teardown_slot(upgraded);
            continue;
        }

        {
            std::lock_guard<std::mutex> lk(slots_mu_);
            slots_[slot] = upgraded;
        }

        // Tear down old uinput fallback & old haptic sink before recreating clean 4ch sink
        teardown_slot(cur);

        if (want_dualsense && (info.capabilities & GP_CAP_HAPTIC_AUDIO_4CH) != 0) {
            start_haptic_audio_capture(upgraded);
        }

        log("Hot-upgraded slot " + std::to_string(slot) + " from uinput fallback to native /dev/uhid " +
            std::string(want_ds4 ? "DualShock 4 (054c:09cc)" : "DualSense (054c:0ce6)") + ".");
    }
}

void LinuxGamepadHost::release_all() {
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

bool LinuxGamepadHost::setup_uhid_slot(const std::shared_ptr<SlotState>& s,
                                       const GamepadInfo& info,
                                       bool is_ds4) {
    int fd = ::open("/dev/uhid", O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        int err = errno;
        log("Cannot open /dev/uhid (" + std::string(std::strerror(err)) +
            "). Click 'Enable DualSense' in RaguDesk (or run setup_wayland_uinput.sh) to grant /dev/uhid access "
            "for native DualSense/DS4 adaptive triggers, touchpad, IMU, and lightbar.");
        return false;
    }

    int wake_fd = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (wake_fd < 0) {
        ::close(fd);
        return false;
    }

    s->is_ds4 = is_ds4;

    // Seed defaults so Linux kernel hid-playstation always probes cleanly with zero errors
    dualsense_default_calibration_05(s->ds_calib_05);
    dualsense_default_pairing_09(s->ds_pair_09, info.slot);
    dualsense_default_firmware_20(s->ds_fw_20);

    ds4_default_calibration_02(s->ds4_calib_02);
    ds4_default_mac_12(s->ds4_mac_12, info.slot);
    ds4_default_firmware_a3(s->ds4_fw_a3);

    // Parse optional "RGF1" TLV feature report bundle forwarded by client
    const uint8_t* desc_ptr = is_ds4 ? kDualShock4UsbHidReportDesc : kDualSenseUsbHidReportDesc;
    size_t desc_len = is_ds4 ? sizeof(kDualShock4UsbHidReportDesc) : sizeof(kDualSenseUsbHidReportDesc);

    if (is_gamepad_feature_bundle(info.hid_report_desc)) {
        std::unordered_map<uint8_t, std::vector<uint8_t>> parsed;
        if (parse_gamepad_feature_bundle(info.hid_report_desc, parsed)) {
            for (const auto& [rid, rep] : parsed) {
                if (rep.empty()) continue;
                s->extra_features[rid] = rep;
                if (!is_ds4) {
                    if (rid == 0x05 && validate_dualsense_calib_05(rep.data(), rep.size())) {
                        std::memset(s->ds_calib_05, 0, sizeof(s->ds_calib_05));
                        std::memcpy(s->ds_calib_05, rep.data(),
                                    std::min(rep.size(), sizeof(s->ds_calib_05)));
                        if (rep.size() < sizeof(s->ds_calib_05)) {
                            uint32_t crc = ps_crc32(kPsCrcSeedBtFeature, s->ds_calib_05, 37);
                            detail::put_le32(s->ds_calib_05 + 37, crc);
                        }
                    } else if (rid == 0x09 && rep.size() >= 7 && rep[0] == 0x09 &&
                               has_nonzero_mac(rep.data() + 1)) {
                        std::memset(s->ds_pair_09, 0, sizeof(s->ds_pair_09));
                        std::memcpy(s->ds_pair_09, rep.data(),
                                    std::min(rep.size(), sizeof(s->ds_pair_09)));
                    } else if (rid == 0x20 && rep.size() >= 46 && rep[0] == 0x20) {
                        std::memset(s->ds_fw_20, 0, sizeof(s->ds_fw_20));
                        std::memcpy(s->ds_fw_20, rep.data(),
                                    std::min(rep.size(), sizeof(s->ds_fw_20)));
                    }
                } else {
                    if (rid == 0x02 && validate_ds4_calib_02(rep.data(), rep.size())) {
                        std::memset(s->ds4_calib_02, 0, sizeof(s->ds4_calib_02));
                        std::memcpy(s->ds4_calib_02, rep.data(),
                                    std::min(rep.size(), sizeof(s->ds4_calib_02)));
                    } else if (rid == 0x12 && rep.size() >= 7 && rep[0] == 0x12 &&
                               has_nonzero_mac(rep.data() + 1)) {
                        std::memset(s->ds4_mac_12, 0, sizeof(s->ds4_mac_12));
                        std::memcpy(s->ds4_mac_12, rep.data(),
                                    std::min(rep.size(), sizeof(s->ds4_mac_12)));
                    } else if (rid == 0xA3 && rep.size() >= 43 && rep[0] == 0xA3) {
                        std::memset(s->ds4_fw_a3, 0, sizeof(s->ds4_fw_a3));
                        std::memcpy(s->ds4_fw_a3, rep.data(),
                                    std::min(rep.size(), sizeof(s->ds4_fw_a3)));
                    }
                }
            }
        }
    } else if (!info.hid_report_desc.empty() &&
               info.hid_report_desc.size() <= HID_MAX_DESCRIPTOR_SIZE) {
        desc_ptr = info.hid_report_desc.data();
        desc_len = info.hid_report_desc.size();
    }

    std::string uniq_mac = is_ds4 ? format_mac_reversed(s->ds4_mac_12 + 1)
                                  : format_mac_reversed(s->ds_pair_09 + 1);

    // Seed neutral USB input report
    {
        GamepadState neutral{};
        neutral.slot = info.slot;
        if (is_ds4) {
            build_ds4_usb_input_from_state(neutral, s->last_usb_input.data());
        } else {
            build_dualsense_usb_input_from_state(neutral, s->last_usb_input.data());
        }
        s->has_last_input = true;
    }

    uhid_event ev{};
    ev.type = UHID_CREATE2;
    auto& c = ev.u.create2;
    std::snprintf(reinterpret_cast<char*>(c.name), sizeof(c.name), "%s",
                  is_ds4 ? "Wireless Controller" : "DualSense Wireless Controller");
    std::snprintf(reinterpret_cast<char*>(c.phys), sizeof(c.phys),
                  "ragudesk/uhid/slot%u", static_cast<unsigned>(info.slot));
    std::snprintf(reinterpret_cast<char*>(c.uniq), sizeof(c.uniq), "%s", uniq_mac.c_str());
    c.rd_size = static_cast<__u16>(desc_len);
    std::memcpy(c.rd_data, desc_ptr, desc_len);
    c.bus = BUS_USB;
    c.vendor = kSonyVendorId;
    // Project DualSense & DualSense Edge as 054c:0ce6 so all native PS5 PC games recognize it
    c.product = is_ds4 ? kDualShock4V2ProductId : kDualSenseProductId;
    c.version = 0x0111;
    c.country = 0;

    if (!write_uhid_event_raw(fd, ev)) {
        int err = errno;
        log("UHID_CREATE2 failed for slot " + std::to_string(info.slot) + ": " +
            std::strerror(err));
        ::close(wake_fd);
        ::close(fd);
        return false;
    }

    s->fd = fd;
    s->wake_fd = wake_fd;
    s->backend = is_ds4 ? SlotBackend::UhidDualShock4 : SlotBackend::UhidDualSense;
    s->io_thread = std::thread(&LinuxGamepadHost::uhid_poll_loop, this, s);

    const bool haptics_4ch = (!is_ds4 && (info.capabilities & GP_CAP_HAPTIC_AUDIO_4CH) != 0);
    log("Created virtual UHID " +
        std::string(is_ds4 ? "DualShock 4 (054c:09cc)" : "DualSense (054c:0ce6)") +
        " on slot " + std::to_string(info.slot) +
        " [transport=" + std::string(transport_name(info.transport)) +
        ", haptics_4ch=" + std::string(haptics_4ch ? "yes" : "no") +
        ", uniq=" + uniq_mac + "]");
    return true;
}

bool LinuxGamepadHost::setup_uinput_xbox360_slot(const std::shared_ptr<SlotState>& s,
                                                 const GamepadInfo& info) {
    int fd = ::open("/dev/uinput", O_RDWR | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        int err = errno;
        log("Cannot open /dev/uinput (" + std::string(std::strerror(err)) +
            "). Click 'Enable DualSense' in RaguDesk (or run setup_wayland_uinput.sh) to grant gamepad access.");
        return false;
    }

    int wake_fd = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (wake_fd < 0) {
        ::close(fd);
        return false;
    }

    bool ok = true;
    ok = ok && (::ioctl(fd, UI_SET_EVBIT, EV_KEY) == 0);
    ok = ok && (::ioctl(fd, UI_SET_EVBIT, EV_ABS) == 0);
    ok = ok && (::ioctl(fd, UI_SET_EVBIT, EV_FF) == 0);

    static constexpr int kButtons[] = {
        BTN_SOUTH, BTN_EAST, BTN_WEST, BTN_NORTH,
        BTN_TL, BTN_TR,
        BTN_SELECT, BTN_START, BTN_MODE,
        BTN_THUMBL, BTN_THUMBR,
    };
    for (int btn : kButtons) {
        ok = ok && (::ioctl(fd, UI_SET_KEYBIT, btn) == 0);
    }

    ok = ok && setup_uinput_abs(fd, ABS_X, -32768, 32767, 16, 128);
    ok = ok && setup_uinput_abs(fd, ABS_Y, -32768, 32767, 16, 128);
    ok = ok && setup_uinput_abs(fd, ABS_RX, -32768, 32767, 16, 128);
    ok = ok && setup_uinput_abs(fd, ABS_RY, -32768, 32767, 16, 128);
    ok = ok && setup_uinput_abs(fd, ABS_Z, 0, 255, 0, 0);
    ok = ok && setup_uinput_abs(fd, ABS_RZ, 0, 255, 0, 0);
    ok = ok && setup_uinput_abs(fd, ABS_HAT0X, -1, 1, 0, 0);
    ok = ok && setup_uinput_abs(fd, ABS_HAT0Y, -1, 1, 0, 0);

    ok = ok && (::ioctl(fd, UI_SET_FFBIT, FF_RUMBLE) == 0);

    std::string phys = "ragudesk/uinput/slot" + std::to_string(info.slot);
    (void)::ioctl(fd, UI_SET_PHYS, phys.c_str());

    uinput_setup usetup{};
    usetup.id.bustype = BUS_USB;
    usetup.id.vendor = kXboxVendorId;
    usetup.id.product = kXbox360ProductId;
    usetup.id.version = 0x0110;
    std::snprintf(usetup.name, sizeof(usetup.name), "Microsoft X-Box 360 pad");
    usetup.ff_effects_max = 16;

    ok = ok && (::ioctl(fd, UI_DEV_SETUP, &usetup) == 0);
    ok = ok && (::ioctl(fd, UI_DEV_CREATE) == 0);

    if (!ok) {
        int err = errno;
        log("Failed to configure /dev/uinput Xbox 360 virtual gamepad for slot " +
            std::to_string(info.slot) + ": " + std::strerror(err));
        ::close(wake_fd);
        ::close(fd);
        return false;
    }

    s->fd = fd;
    s->wake_fd = wake_fd;
    s->backend = SlotBackend::UinputXbox360;
    s->io_thread = std::thread(&LinuxGamepadHost::uinput_ff_loop, this, s);

    log("Created virtual uinput Xbox 360 controller (045e:028e) on slot " +
        std::to_string(info.slot));
    return true;
}

void LinuxGamepadHost::start_haptic_audio_capture(const std::shared_ptr<SlotState>& s) {
    std::string sink_name = "ragudesk_ds_slot" + std::to_string(s->slot);
    std::string mod_out;
    std::vector<std::string> cmd = {
        "pactl",
        "load-module",
        "module-null-sink",
        "sink_name=" + sink_name,
        "channels=4",
        "channel_map=front-left,front-right,rear-left,rear-right",
        "rate=48000",
        "sink_properties=device.description='DualSense Wireless Controller' "
        "node.description='DualSense Wireless Controller' "
        "device.vendor.id=0x054c device.product.id=0x0ce6",
    };

    if (!run_command_capture(cmd, mod_out) || mod_out.empty()) {
        log("PipeWire/PulseAudio 4ch DualSense haptic sink unavailable for slot " +
            std::to_string(s->slot) + " (pactl load-module failed; continuing without 4ch haptics)");
        return;
    }

    char* endp = nullptr;
    long parsed_id = std::strtol(mod_out.c_str(), &endp, 10);
    if (!endp || endp == mod_out.c_str() || parsed_id < 0) {
        log("Unexpected pactl module ID '" + mod_out + "' for slot " + std::to_string(s->slot));
        return;
    }

    s->pactl_module_id.store(static_cast<int>(parsed_id));
    std::string monitor_src = sink_name + ".monitor";
    s->haptic_thread = std::thread(&LinuxGamepadHost::haptic_capture_loop, this, s, monitor_src);
    log("Created 4ch 48kHz DualSense haptic audio sink '" + sink_name +
        "' (module=" + std::to_string(parsed_id) + ")");
}

void LinuxGamepadHost::teardown_slot(const std::shared_ptr<SlotState>& s) {
    if (!s) return;

    s->stop_flag.store(true);
    wake_eventfd(s->wake_fd);

    // Unload PipeWire/PulseAudio null-sink FIRST so any blocked pa_simple_read wakes immediately
    int mod_id = s->pactl_module_id.exchange(-1);
    if (mod_id >= 0) {
        std::string dummy;
        run_command_capture({"pactl", "unload-module", std::to_string(mod_id)}, dummy);
    }

    if (s->haptic_thread.joinable()) {
        s->haptic_thread.join();
    }
    if (s->io_thread.joinable()) {
        s->io_thread.join();
    }

    {
        std::lock_guard<std::mutex> lk(s->write_mu);
        if (s->fd >= 0) {
            if (s->backend == SlotBackend::UhidDualSense ||
                s->backend == SlotBackend::UhidDualShock4) {
                uhid_event destroy_ev{};
                destroy_ev.type = UHID_DESTROY;
                write_uhid_event_raw(s->fd, destroy_ev);
            } else if (s->backend == SlotBackend::UinputXbox360) {
                (void)::ioctl(s->fd, UI_DEV_DESTROY);
            }
            ::close(s->fd);
            s->fd = -1;
        }
    }

    if (s->wake_fd >= 0) {
        ::close(s->wake_fd);
        s->wake_fd = -1;
    }
    s->backend = SlotBackend::None;
}

void LinuxGamepadHost::uhid_poll_loop(std::shared_ptr<SlotState> s) {
    struct pollfd pfds[2]{};
    pfds[0].fd = s->fd;
    pfds[0].events = POLLIN;
    pfds[1].fd = s->wake_fd;
    pfds[1].events = POLLIN;

    auto handle_uhid_output = [this, &s](const char* kind, const uint8_t* data, size_t raw_len) {
        size_t clamped_raw = std::min<size_t>(raw_len, kMaxGamepadRawReportSize);
        size_t sz = normalize_dualsense_uhid_output_size(s->is_ds4, data, clamped_raw);

        uint8_t rid = (sz > 0) ? data[0] : 0;
        uint8_t f0 = (sz > 1) ? data[1] : 0;
        uint8_t f1 = (sz > 2) ? data[2] : 0;

        if (!s->logged_first_uhid_out.exchange(true, std::memory_order_acq_rel)) {
            char buf[224]{};
            if (sz != clamped_raw) {
                std::snprintf(buf, sizeof(buf),
                              "Slot %u first %s: id=0x%02x size=%zu (normalized from %zu) valid_flag0=0x%02x valid_flag1=0x%02x",
                              static_cast<unsigned>(s->slot), kind,
                              static_cast<unsigned>(rid), sz, clamped_raw,
                              static_cast<unsigned>(f0),
                              static_cast<unsigned>(f1));
            } else {
                std::snprintf(buf, sizeof(buf),
                              "Slot %u first %s: id=0x%02x size=%zu valid_flag0=0x%02x valid_flag1=0x%02x",
                              static_cast<unsigned>(s->slot), kind,
                              static_cast<unsigned>(rid), sz,
                              static_cast<unsigned>(f0),
                              static_cast<unsigned>(f1));
            }
            log(buf);
        }

        if (!s->is_ds4 && rid == 0x02) {
            bool has_trigger =
                ((f0 & 0x0Cu) != 0) &&
                (((f0 & kDsOutFlag0RightTrigger) != 0 && sz > 11 && data[11] != 0) ||
                 ((f0 & kDsOutFlag0LeftTrigger) != 0 && sz > 22 && data[22] != 0));
            if (has_trigger && !s->logged_first_trigger_out.exchange(true, std::memory_order_acq_rel)) {
                uint8_t r2_mode = (sz > 11) ? data[11] : 0;
                uint8_t l2_mode = (sz > 22) ? data[22] : 0;
                char buf[224]{};
                std::snprintf(buf, sizeof(buf),
                              "Slot %u first adaptive trigger %s: id=0x%02x size=%zu valid_flag0=0x%02x r2_mode=0x%02x l2_mode=0x%02x",
                              static_cast<unsigned>(s->slot), kind,
                              static_cast<unsigned>(rid), sz,
                              static_cast<unsigned>(f0),
                              static_cast<unsigned>(r2_mode),
                              static_cast<unsigned>(l2_mode));
                log(buf);
            }

            if (sz >= 5 && (data[3] != 0 || data[4] != 0) &&
                !s->logged_first_rumble_out.exchange(true, std::memory_order_acq_rel)) {
                char buf[224]{};
                std::snprintf(buf, sizeof(buf),
                              "Slot %u first rumble %s: id=0x%02x size=%zu valid_flag0=0x%02x motor_r=%u motor_l=%u",
                              static_cast<unsigned>(s->slot), kind,
                              static_cast<unsigned>(rid), sz,
                              static_cast<unsigned>(f0),
                              static_cast<unsigned>(data[3]),
                              static_cast<unsigned>(data[4]));
                log(buf);
            }
        } else if (s->is_ds4 && rid == 0x05) {
            if (sz >= 6 && (data[4] != 0 || data[5] != 0) &&
                !s->logged_first_rumble_out.exchange(true, std::memory_order_acq_rel)) {
                char buf[224]{};
                std::snprintf(buf, sizeof(buf),
                              "Slot %u first rumble %s: id=0x%02x size=%zu valid_flag0=0x%02x motor_r=%u motor_l=%u",
                              static_cast<unsigned>(s->slot), kind,
                              static_cast<unsigned>(rid), sz,
                              static_cast<unsigned>(f0),
                              static_cast<unsigned>(data[4]),
                              static_cast<unsigned>(data[5]));
                log(buf);
            }
        }

        emit_raw_hid_out(s->slot, data, sz);
        if ((s->info.capabilities & GP_CAP_RAW_HID) == 0) {
            GamepadFeedback fb{};
            bool parsed = s->is_ds4
                              ? parse_ds4_usb_output_to_feedback(s->slot, data, sz, fb)
                              : parse_dualsense_usb_output_to_feedback(s->slot, data, sz, fb);
            if (parsed) emit_feedback(fb);
        }
    };

    while (!s->stop_flag.load()) {
        int rc = ::poll(pfds, 2, 100);
        if (rc < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (rc == 0) continue;
        if ((pfds[1].revents & POLLIN) != 0) break;
        if ((pfds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) break;
        if ((pfds[0].revents & POLLIN) == 0) continue;

        while (!s->stop_flag.load()) {
            uhid_event ev{};
            ssize_t n = ::read(s->fd, &ev, sizeof(ev));
            if (n < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                if (errno == EINTR) continue;
                return;
            }
            if (n == 0) return;

            switch (ev.type) {
                case UHID_START:
                case UHID_STOP:
                case UHID_OPEN:
                case UHID_CLOSE:
                    break;

                case UHID_GET_REPORT: {
                    const auto& req = ev.u.get_report;
                    uhid_event reply{};
                    reply.type = UHID_GET_REPORT_REPLY;
                    reply.u.get_report_reply.id = req.id;
                    reply.u.get_report_reply.err = 0;

                    if (req.rtype == UHID_FEATURE_REPORT) {
                        if (!s->is_ds4) {
                            if (req.rnum == 0x05) {
                                reply.u.get_report_reply.size = sizeof(s->ds_calib_05);
                                std::memcpy(reply.u.get_report_reply.data, s->ds_calib_05,
                                            sizeof(s->ds_calib_05));
                            } else if (req.rnum == 0x09) {
                                reply.u.get_report_reply.size = sizeof(s->ds_pair_09);
                                std::memcpy(reply.u.get_report_reply.data, s->ds_pair_09,
                                            sizeof(s->ds_pair_09));
                            } else if (req.rnum == 0x20) {
                                reply.u.get_report_reply.size = sizeof(s->ds_fw_20);
                                std::memcpy(reply.u.get_report_reply.data, s->ds_fw_20,
                                            sizeof(s->ds_fw_20));
                            } else {
                                auto it = s->extra_features.find(req.rnum);
                                if (it != s->extra_features.end() && !it->second.empty()) {
                                    size_t sz = std::min<size_t>(it->second.size(), UHID_DATA_MAX);
                                    reply.u.get_report_reply.size = static_cast<__u16>(sz);
                                    std::memcpy(reply.u.get_report_reply.data, it->second.data(), sz);
                                } else {
                                    size_t def_sz = dualsense_feature_default_size(req.rnum);
                                    if (def_sz > 0) {
                                        reply.u.get_report_reply.size = static_cast<__u16>(def_sz);
                                        reply.u.get_report_reply.data[0] = req.rnum;
                                    } else {
                                        reply.u.get_report_reply.err = EIO;
                                    }
                                }
                            }
                        } else {
                            if (req.rnum == 0x02) {
                                reply.u.get_report_reply.size = sizeof(s->ds4_calib_02);
                                std::memcpy(reply.u.get_report_reply.data, s->ds4_calib_02,
                                            sizeof(s->ds4_calib_02));
                            } else if (req.rnum == 0x12) {
                                reply.u.get_report_reply.size = sizeof(s->ds4_mac_12);
                                std::memcpy(reply.u.get_report_reply.data, s->ds4_mac_12,
                                            sizeof(s->ds4_mac_12));
                            } else if (req.rnum == 0xA3) {
                                reply.u.get_report_reply.size = sizeof(s->ds4_fw_a3);
                                std::memcpy(reply.u.get_report_reply.data, s->ds4_fw_a3,
                                            sizeof(s->ds4_fw_a3));
                            } else {
                                auto it = s->extra_features.find(req.rnum);
                                if (it != s->extra_features.end() && !it->second.empty()) {
                                    size_t sz = std::min<size_t>(it->second.size(), UHID_DATA_MAX);
                                    reply.u.get_report_reply.size = static_cast<__u16>(sz);
                                    std::memcpy(reply.u.get_report_reply.data, it->second.data(), sz);
                                } else {
                                    size_t def_sz = ds4_feature_default_size(req.rnum);
                                    if (def_sz > 0) {
                                        reply.u.get_report_reply.size = static_cast<__u16>(def_sz);
                                        reply.u.get_report_reply.data[0] = req.rnum;
                                    } else {
                                        reply.u.get_report_reply.err = EIO;
                                    }
                                }
                            }
                        }
                    } else if (req.rtype == UHID_INPUT_REPORT && req.rnum == 0x01) {
                        std::lock_guard<std::mutex> lk(s->last_input_mu);
                        reply.u.get_report_reply.size = 64;
                        std::memcpy(reply.u.get_report_reply.data, s->last_usb_input.data(), 64);
                    } else {
                        reply.u.get_report_reply.err = EIO;
                    }

                    std::lock_guard<std::mutex> lk(s->write_mu);
                    if (s->fd >= 0) write_uhid_event_raw(s->fd, reply);
                    break;
                }

                case UHID_SET_REPORT: {
                    const auto& req = ev.u.set_report;
                    uhid_event reply{};
                    reply.type = UHID_SET_REPORT_REPLY;
                    reply.u.set_report_reply.id = req.id;
                    reply.u.set_report_reply.err = 0;
                    {
                        std::lock_guard<std::mutex> lk(s->write_mu);
                        if (s->fd >= 0) write_uhid_event_raw(s->fd, reply);
                    }
                    if (req.rtype == UHID_OUTPUT_REPORT && req.size > 0 && req.size <= UHID_DATA_MAX) {
                        handle_uhid_output("UHID_SET_REPORT output", req.data, req.size);
                    }
                    break;
                }

                case UHID_OUTPUT: {
                    const auto& out = ev.u.output;
                    if (out.size > 0 && out.size <= UHID_DATA_MAX) {
                        handle_uhid_output("UHID_OUTPUT", out.data, out.size);
                    }
                    break;
                }

                default:
                    break;
            }
        }
    }
}

void LinuxGamepadHost::uinput_ff_loop(std::shared_ptr<SlotState> s) {
    struct pollfd pfds[2]{};
    pfds[0].fd = s->fd;
    pfds[0].events = POLLIN;
    pfds[1].fd = s->wake_fd;
    pfds[1].events = POLLIN;

    std::unordered_map<int, ff_effect> effects;
    uint32_t master_gain = 0xFFFFu;

    while (!s->stop_flag.load()) {
        int rc = ::poll(pfds, 2, 100);
        if (rc < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (rc == 0) continue;
        if ((pfds[1].revents & POLLIN) != 0) break;
        if ((pfds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) break;
        if ((pfds[0].revents & POLLIN) == 0) continue;

        while (!s->stop_flag.load()) {
            input_event ev{};
            ssize_t n = ::read(s->fd, &ev, sizeof(ev));
            if (n < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                if (errno == EINTR) continue;
                return;
            }
            if (n != static_cast<ssize_t>(sizeof(ev))) break;

            if (ev.type == EV_UINPUT) {
                if (ev.code == UI_FF_UPLOAD) {
                    uinput_ff_upload upload{};
                    upload.request_id = static_cast<__u32>(ev.value);
                    if (::ioctl(s->fd, UI_BEGIN_FF_UPLOAD, &upload) == 0) {
                        upload.retval = 0;
                        if (upload.effect.type == FF_RUMBLE) {
                            effects[upload.effect.id] = upload.effect;
                        }
                        (void)::ioctl(s->fd, UI_END_FF_UPLOAD, &upload);
                    }
                } else if (ev.code == UI_FF_ERASE) {
                    uinput_ff_erase erase{};
                    erase.request_id = static_cast<__u32>(ev.value);
                    if (::ioctl(s->fd, UI_BEGIN_FF_ERASE, &erase) == 0) {
                        effects.erase(static_cast<int>(erase.effect_id));
                        erase.retval = 0;
                        (void)::ioctl(s->fd, UI_END_FF_ERASE, &erase);
                    }
                }
            } else if (ev.type == EV_FF) {
                if (ev.code == FF_GAIN) {
                    master_gain = static_cast<uint32_t>(std::clamp<int>(ev.value, 0, 0xFFFF));
                } else {
                    auto it = effects.find(static_cast<int>(ev.code));
                    if (it != effects.end() && it->second.type == FF_RUMBLE) {
                        GamepadFeedback fb{};
                        fb.slot = s->slot;
                        fb.flags = GP_FB_RUMBLE;
                        if (ev.value > 0) {
                            fb.low_freq_rumble = static_cast<uint16_t>(
                                (static_cast<uint32_t>(it->second.u.rumble.strong_magnitude) *
                                 master_gain) / 0xFFFFu);
                            fb.high_freq_rumble = static_cast<uint16_t>(
                                (static_cast<uint32_t>(it->second.u.rumble.weak_magnitude) *
                                 master_gain) / 0xFFFFu);
                            fb.duration_ms = it->second.replay.length;
                        } else {
                            fb.low_freq_rumble = 0;
                            fb.high_freq_rumble = 0;
                            fb.duration_ms = 0;
                        }
                        emit_feedback(fb);
                    }
                }
            }
        }
    }
}

void LinuxGamepadHost::haptic_capture_loop(std::shared_ptr<SlotState> s,
                                           std::string monitor_source) {
    pa_sample_spec ss{};
    ss.format = PA_SAMPLE_S16LE;
    ss.rate = 48000;
    ss.channels = 4;

    pa_channel_map cmap{};
    cmap.channels = 4;
    cmap.map[0] = PA_CHANNEL_POSITION_FRONT_LEFT;
    cmap.map[1] = PA_CHANNEL_POSITION_FRONT_RIGHT;
    cmap.map[2] = PA_CHANNEL_POSITION_REAR_LEFT;
    cmap.map[3] = PA_CHANNEL_POSITION_REAR_RIGHT;

    constexpr size_t kBlockFrames = 480; // 10ms @ 48kHz
    constexpr uint32_t kFragBytes = kBlockFrames * 4 * sizeof(int16_t);
    pa_buffer_attr attr{};
    attr.maxlength = kFragBytes * 4;
    attr.fragsize = kFragBytes;
    attr.tlength = static_cast<uint32_t>(-1);
    attr.prebuf = static_cast<uint32_t>(-1);
    attr.minreq = static_cast<uint32_t>(-1);

    pa_simple* pa = nullptr;
    int err = 0;
    for (int attempt = 0; attempt < 8 && !s->stop_flag.load(); ++attempt) {
        pa = pa_simple_new(nullptr, "RaguDesk", PA_STREAM_RECORD, monitor_source.c_str(),
                           "DualSense 4ch Haptics Capture", &ss, &cmap, &attr, &err);
        if (pa) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
    }
    if (!pa) {
        if (!s->stop_flag.load()) {
            log("Failed to open pa_simple capture on '" + monitor_source + "': " +
                std::string(pa_strerror(err)));
        }
        return;
    }

    std::vector<int16_t> pcm(kBlockFrames * 4);
    while (!s->stop_flag.load()) {
        if (pa_simple_read(pa, pcm.data(), pcm.size() * sizeof(int16_t), &err) < 0) {
            break;
        }
        if (s->stop_flag.load()) break;

        int32_t max_abs = 0;
        for (int16_t sample : pcm) {
            int32_t a = sample < 0 ? -static_cast<int32_t>(sample) : static_cast<int32_t>(sample);
            if (a > max_abs) max_abs = a;
        }
        if (max_abs < 4) continue; // Skip pure silence blocks to save LAN bandwidth

        emit_haptic_audio(s->slot, pcm.data(), kBlockFrames);
    }

    pa_simple_free(pa);
}

bool LinuxGamepadHost::write_uhid_input(const std::shared_ptr<SlotState>& s,
                                        const uint8_t* data,
                                        size_t len) {
    if (!s || !data || len == 0 || len > UHID_DATA_MAX) return false;
    if (len == 64) {
        std::lock_guard<std::mutex> lk(s->last_input_mu);
        std::memcpy(s->last_usb_input.data(), data, 64);
        s->has_last_input = true;
    }

    uhid_event ev{};
    ev.type = UHID_INPUT2;
    ev.u.input2.size = static_cast<__u16>(len);
    std::memcpy(ev.u.input2.data, data, len);

    std::lock_guard<std::mutex> lk(s->write_mu);
    if (s->fd < 0) return false;
    return write_uhid_event_raw(s->fd, ev);
}

void LinuxGamepadHost::write_uinput_state(const std::shared_ptr<SlotState>& s,
                                          const GamepadState& st) {
    if (!s) return;

    input_event evs[20]{};
    size_t idx = 0;
    auto push = [&](uint16_t type, uint16_t code, int32_t val) {
        evs[idx].type = type;
        evs[idx].code = code;
        evs[idx].value = val;
        ++idx;
    };

    push(EV_ABS, ABS_X, st.lx);
    push(EV_ABS, ABS_Y, st.ly);
    push(EV_ABS, ABS_RX, st.rx);
    push(EV_ABS, ABS_RY, st.ry);
    push(EV_ABS, ABS_Z, static_cast<int32_t>(st.lt >> 8));
    push(EV_ABS, ABS_RZ, static_cast<int32_t>(st.rt >> 8));

    int32_t hat_x = ((st.buttons & GP_BTN_DPAD_RIGHT) ? 1 : 0) -
                    ((st.buttons & GP_BTN_DPAD_LEFT) ? 1 : 0);
    int32_t hat_y = ((st.buttons & GP_BTN_DPAD_DOWN) ? 1 : 0) -
                    ((st.buttons & GP_BTN_DPAD_UP) ? 1 : 0);
    push(EV_ABS, ABS_HAT0X, hat_x);
    push(EV_ABS, ABS_HAT0Y, hat_y);

    push(EV_KEY, BTN_SOUTH, (st.buttons & GP_BTN_A) ? 1 : 0);
    push(EV_KEY, BTN_EAST, (st.buttons & GP_BTN_B) ? 1 : 0);
    push(EV_KEY, BTN_WEST, (st.buttons & GP_BTN_X) ? 1 : 0);
    push(EV_KEY, BTN_NORTH, (st.buttons & GP_BTN_Y) ? 1 : 0);
    push(EV_KEY, BTN_TL, (st.buttons & GP_BTN_LB) ? 1 : 0);
    push(EV_KEY, BTN_TR, (st.buttons & GP_BTN_RB) ? 1 : 0);
    push(EV_KEY, BTN_SELECT, (st.buttons & GP_BTN_BACK) ? 1 : 0);
    push(EV_KEY, BTN_START, (st.buttons & GP_BTN_START) ? 1 : 0);
    push(EV_KEY, BTN_MODE, (st.buttons & GP_BTN_GUIDE) ? 1 : 0);
    push(EV_KEY, BTN_THUMBL, (st.buttons & GP_BTN_LS) ? 1 : 0);
    push(EV_KEY, BTN_THUMBR, (st.buttons & GP_BTN_RS) ? 1 : 0);
    push(EV_SYN, SYN_REPORT, 0);

    std::lock_guard<std::mutex> lk(s->write_mu);
    if (s->fd >= 0) {
        ssize_t w = ::write(s->fd, evs, idx * sizeof(input_event));
        (void)w;
    }
}

void LinuxGamepadHost::on_gamepad_state(const GamepadState& state) {
    if (state.slot >= kMaxGamepads) return;
    std::shared_ptr<SlotState> s;
    {
        std::lock_guard<std::mutex> lk(slots_mu_);
        s = slots_[state.slot];
    }
    if (!s) return;

    if (s->backend == SlotBackend::UhidDualSense) {
        uint8_t usb64[kDualSenseUsbInputSize]{};
        build_dualsense_usb_input_from_state(state, usb64);
        write_uhid_input(s, usb64, sizeof(usb64));
    } else if (s->backend == SlotBackend::UhidDualShock4) {
        uint8_t usb64[kDs4UsbInputSize]{};
        build_ds4_usb_input_from_state(state, usb64);
        write_uhid_input(s, usb64, sizeof(usb64));
    } else if (s->backend == SlotBackend::UinputXbox360) {
        write_uinput_state(s, state);
    }
}

void LinuxGamepadHost::on_gamepad_raw_hid_in(uint8_t slot, const uint8_t* report, size_t len) {
    if (slot >= kMaxGamepads || !report || len == 0) return;
    std::shared_ptr<SlotState> s;
    {
        std::lock_guard<std::mutex> lk(slots_mu_);
        s = slots_[slot];
    }
    if (!s) return;

    if (s->backend == SlotBackend::UhidDualSense) {
        if (len == kDualSenseUsbInputSize && report[0] == 0x01) {
            write_uhid_input(s, report, len);
        } else {
            uint8_t usb64[kDualSenseUsbInputSize]{};
            if (dualsense_bt_input_to_usb(report, len, usb64)) {
                write_uhid_input(s, usb64, sizeof(usb64));
            }
        }
    } else if (s->backend == SlotBackend::UhidDualShock4) {
        if (len == kDs4UsbInputSize && report[0] == 0x01) {
            write_uhid_input(s, report, len);
        } else {
            uint8_t usb64[kDs4UsbInputSize]{};
            if (ds4_bt_input_to_usb(report, len, usb64)) {
                write_uhid_input(s, usb64, sizeof(usb64));
            }
        }
    } else if (s->backend == SlotBackend::UinputXbox360) {
        // Fallback path when /dev/uhid wasn't available: translate raw Sony USB/BT report into uinput!
        GamepadState st{};
        st.slot = slot;
        bool parsed = false;
        if (s->info.type == GamepadType::DUALSHOCK4) {
            uint8_t usb64[kDs4UsbInputSize]{};
            if (ds4_bt_input_to_usb(report, len, usb64)) {
                parsed = parse_ds4_usb_input_to_state(usb64, st);
            }
        } else {
            uint8_t usb64[kDualSenseUsbInputSize]{};
            if (dualsense_bt_input_to_usb(report, len, usb64)) {
                parsed = parse_dualsense_usb_input_to_state(usb64, st);
            }
        }
        if (parsed) {
            write_uinput_state(s, st);
        }
    }
}

} // namespace novadesk
