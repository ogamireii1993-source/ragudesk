#include "linux_gamepad_client.hpp"
#include "linux_gamepad_host.hpp"
#include "../../core/dualsense_hid.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <linux/hidraw.h>
#include <linux/input.h>
#include <poll.h>
#include <pulse/channelmap.h>
#include <pulse/error.h>
#include <pulse/simple.h>
#include <sstream>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <unistd.h>

namespace novadesk {

namespace {

std::string to_lower_str(std::string s) {
    for (char& ch : s) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return s;
}

std::string normalize_serial_hex(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (char ch : s) {
        if (std::isxdigit(static_cast<unsigned char>(ch))) {
            out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
        }
    }
    return out;
}

bool run_pactl_capture(const std::vector<std::string>& args, std::string& stdout_out) {
    stdout_out.clear();
    if (args.empty()) return false;

    int pipefd[2]{-1, -1};
    if (::pipe2(pipefd, O_CLOEXEC) != 0) return false;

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
        for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
        argv.push_back(nullptr);
        ::execvp(argv[0], argv.data());
        ::_exit(127);
    }

    ::close(pipefd[1]);
    char buf[512];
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
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

std::string find_physical_dualsense_audio_sink() {
    std::string out;
    if (!run_pactl_capture({"pactl", "list", "short", "sinks"}, out)) {
        return {};
    }
    return LinuxGamepadClient::find_dualsense_audio_sink_from_pactl(out);
}

bool is_supported_sony_hidraw(uint16_t vid, uint16_t pid) {
    if (vid != kSonyVendorId) return false;
    return pid == kDualSenseProductId ||
           pid == kDualSenseEdgeProductId ||
           pid == kDualShock4V2ProductId ||
           pid == kDualShock4V1ProductId;
}

bool read_hidraw_feature(int fd, uint8_t report_id, size_t expected_len,
                         std::vector<uint8_t>& out) {
    out.assign(expected_len, 0);
    out[0] = report_id;
    int rc = ::ioctl(fd, HIDIOCGFEATURE(expected_len), out.data());
    if (rc < 1) {
        out.clear();
        return false;
    }
    if (static_cast<size_t>(rc) < out.size()) {
        out.resize(static_cast<size_t>(rc));
    }
    return true;
}

bool write_hidraw_all(int fd, const uint8_t* data, size_t len) {
    if (fd < 0 || !data || len == 0) return false;
    for (int attempt = 0; attempt < 4; ++attempt) {
        ssize_t n = ::write(fd, data, len);
        if (n == static_cast<ssize_t>(len)) return true;
        if (n < 0 && errno == EINTR) continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            struct pollfd pfd{fd, POLLOUT, 0};
            ::poll(&pfd, 1, 10);
            continue;
        }
        return false;
    }
    return false;
}

void wake_efd(int efd) {
    if (efd < 0) return;
    uint64_t v = 1;
    ssize_t r = ::write(efd, &v, sizeof(v));
    (void)r;
}

bool report_buttons_or_axes_changed(const uint8_t a[64], const uint8_t b[64], bool is_ds4) {
    if (is_ds4) {
        // DS4: bytes 1..9 (sticks, hat/buttons, triggers) + bytes 35..42 (touch)
        if (std::memcmp(a + 1, b + 1, 9) != 0) return true;
        if (std::memcmp(a + 35, b + 35, 8) != 0) return true;
        return false;
    }
    // DualSense: bytes 1..6 (sticks + triggers), 8..10 (buttons/hat), 33..40 (touch)
    if (std::memcmp(a + 1, b + 1, 6) != 0) return true;
    if (std::memcmp(a + 8, b + 8, 3) != 0) return true;
    if (std::memcmp(a + 33, b + 33, 8) != 0) return true;
    return false;
}

} // namespace

// ============================================================================
// Internal Slot Structs
// ============================================================================

struct LinuxGamepadClient::HidrawSlot {
    uint8_t slot = 0;
    GamepadInfo info{};
    std::string dev_path;
    std::string norm_serial;
    bool is_ds4 = false;
    bool is_bt = false;

    int fd = -1;
    int wake_fd = -1;
    std::atomic<bool> stop_flag{false};
    std::atomic<uint8_t> bt_out_seq{0};
    std::mutex write_mu;
    std::thread read_thread;
};

struct LinuxGamepadClient::SdlSlot {
    uint8_t slot = 0;
    SDL_JoystickID instance_id = 0;
    SDL_Gamepad* gamepad = nullptr;
    GamepadInfo info{};
    std::string norm_serial;
    GamepadState last_state{};
    bool has_last_state = false;
    bool dirty = true;
    uint32_t seq = 1;
    std::chrono::steady_clock::time_point last_send_ts{};
    std::mutex gp_mu;
};

// ============================================================================
// Pure Parsing Helpers
// ============================================================================

bool LinuxGamepadClient::parse_hidraw_uevent(const std::string& content,
                                             uint32_t& out_bus,
                                             uint16_t& out_vid,
                                             uint16_t& out_pid,
                                             std::string& out_name,
                                             std::string& out_phys,
                                             std::string& out_uniq) {
    out_bus = 0;
    out_vid = 0;
    out_pid = 0;
    out_name.clear();
    out_phys.clear();
    out_uniq.clear();

    bool found_id = false;
    std::istringstream iss(content);
    std::string line;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("HID_ID=", 0) == 0) {
            unsigned int bus = 0, vid = 0, pid = 0;
            if (std::sscanf(line.c_str() + 7, "%x:%x:%x", &bus, &vid, &pid) == 3) {
                out_bus = static_cast<uint32_t>(bus);
                out_vid = static_cast<uint16_t>(vid & 0xFFFFu);
                out_pid = static_cast<uint16_t>(pid & 0xFFFFu);
                found_id = true;
            }
        } else if (line.rfind("HID_NAME=", 0) == 0) {
            out_name = line.substr(9);
        } else if (line.rfind("HID_PHYS=", 0) == 0) {
            out_phys = line.substr(9);
        } else if (line.rfind("HID_UNIQ=", 0) == 0) {
            out_uniq = line.substr(9);
        }
    }
    return found_id;
}

std::string LinuxGamepadClient::find_dualsense_audio_sink_from_pactl(
    const std::string& pactl_short_sinks) {
    std::istringstream iss(pactl_short_sinks);
    std::string line;
    std::string best_4ch;
    std::string best_any;

    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;

        // Format: <index>\t<sink_name>\t<driver>\t<sample_spec>\t<state>
        size_t t1 = line.find('\t');
        if (t1 == std::string::npos) continue;
        size_t t2 = line.find('\t', t1 + 1);
        std::string sink_name = (t2 == std::string::npos)
                                    ? line.substr(t1 + 1)
                                    : line.substr(t1 + 1, t2 - (t1 + 1));
        if (sink_name.empty()) continue;

        std::string low_line = to_lower_str(line);
        std::string low_name = to_lower_str(sink_name);

        // Never select our own virtual host DualSense sink (prevents loopback audio loops)
        if (low_name.find("ragudesk_ds_slot") != std::string::npos) continue;

        bool matches_sony = (low_name.find("054c") != std::string::npos) ||
                            (low_name.find("dualsense") != std::string::npos) ||
                            (low_name.find("wireless_controller") != std::string::npos) ||
                            (low_name.find("sony") != std::string::npos) ||
                            (low_line.find("dualsense") != std::string::npos);
        if (!matches_sony) continue;

        bool is_4ch = (low_line.find("4ch") != std::string::npos);
        if (is_4ch && best_4ch.empty()) {
            best_4ch = sink_name;
        } else if (best_any.empty()) {
            best_any = sink_name;
        }
    }
    return !best_4ch.empty() ? best_4ch : best_any;
}

// ============================================================================
// LinuxGamepadClient Lifecycle
// ============================================================================

LinuxGamepadClient::LinuxGamepadClient() = default;

LinuxGamepadClient::~LinuxGamepadClient() {
    stop();
}

void LinuxGamepadClient::log(const std::string& msg) const {
    if (on_log) {
        on_log(msg);
    } else {
        std::cerr << "[LinuxGamepadClient] " << msg << std::endl;
    }
}

bool LinuxGamepadClient::start() {
    if (running_.exchange(true)) return true;

    // 1. Synchronously scan raw hidraw Sony controllers first so SDL3 never double-captures them
    scan_hidraw_devices();

    // 2. Scan currently attached SDL3 gamepads (must be called on SDL thread when SDL_INIT_GAMEPAD is active)
    if (SDL_WasInit(SDL_INIT_GAMEPAD)) {
        scan_sdl_gamepads();
    }

    // 3. Background threads for hidraw hotplug scanning and 4ch DualSense haptic playback
    hidraw_scan_thread_ = std::thread(&LinuxGamepadClient::hidraw_scan_loop, this);
    haptic_thread_ = std::thread(&LinuxGamepadClient::haptic_playback_loop, this);
    return true;
}

void LinuxGamepadClient::stop() {
    if (!running_.exchange(false)) return;

    scan_cv_.notify_all();
    haptic_cv_.notify_all();

    if (hidraw_scan_thread_.joinable()) {
        hidraw_scan_thread_.join();
    }

    // Extract and tear down all hidraw, retired hidraw, & SDL3 slots cleanly outside slots_mu_
    std::array<std::shared_ptr<HidrawSlot>, kMaxGamepads> old_hid{};
    std::array<std::shared_ptr<SdlSlot>, kMaxGamepads> old_sdl{};
    std::vector<std::shared_ptr<HidrawSlot>> old_retired;
    {
        std::lock_guard<std::mutex> lk(slots_mu_);
        old_hid.swap(hidraw_slots_);
        old_sdl.swap(sdl_slots_);
        old_retired.swap(retired_hidraw_);
    }

    for (auto& hs : old_hid) {
        if (hs) teardown_hidraw_slot(hs, false);
    }
    for (auto& hs : old_retired) {
        if (hs) teardown_hidraw_slot(hs, false);
    }
    for (auto& ss : old_sdl) {
        if (!ss) continue;
        std::lock_guard<std::mutex> lk(ss->gp_mu);
        if (ss->gamepad) {
            SDL_CloseGamepad(ss->gamepad);
            ss->gamepad = nullptr;
        }
    }

    {
        std::lock_guard<std::mutex> lk(haptic_mu_);
        haptic_queue_.clear();
    }
    haptic_cv_.notify_all();
    if (haptic_thread_.joinable()) {
        haptic_thread_.join();
    }
}

int LinuxGamepadClient::alloc_slot_locked() const {
    for (int i = 0; i < static_cast<int>(kMaxGamepads); ++i) {
        if (!hidraw_slots_[static_cast<size_t>(i)] && !sdl_slots_[static_cast<size_t>(i)]) {
            return i;
        }
    }
    return -1;
}

bool LinuxGamepadClient::is_sony_claimed_by_hidraw_locked(uint16_t vid, uint16_t pid,
                                                          const std::string& serial) const {
    if (!is_supported_sony_hidraw(vid, pid)) return false;
    std::string norm_s = normalize_serial_hex(serial);
    int hidraw_same_vidpid = 0;
    int sdl_same_vidpid = 0;
    for (size_t i = 0; i < kMaxGamepads; ++i) {
        const auto& hs = hidraw_slots_[i];
        if (hs && hs->info.vendor_id == vid && hs->info.product_id == pid) {
            if (!norm_s.empty() && !hs->norm_serial.empty() && norm_s == hs->norm_serial) {
                return true;
            }
            ++hidraw_same_vidpid;
        }
        const auto& ss = sdl_slots_[i];
        if (ss && ss->info.vendor_id == vid && ss->info.product_id == pid) {
            ++sdl_same_vidpid;
        }
    }
    // If hidraw already owns at least one controller of this VID:PID (and serial wasn't distinct),
    // skip claiming the same physical controller again in SDL3.
    return hidraw_same_vidpid > sdl_same_vidpid;
}

// ============================================================================
// Raw /dev/hidraw* DualSense & DualShock 4 Passthrough
// ============================================================================

void LinuxGamepadClient::hidraw_scan_loop() {
    while (running_.load()) {
        std::unique_lock<std::mutex> lk(scan_cv_mu_);
        scan_cv_.wait_for(lk, std::chrono::milliseconds(1000),
                          [this]() { return !running_.load(); });
        if (!running_.load()) break;
        scan_hidraw_devices();
    }
}

void LinuxGamepadClient::scan_hidraw_devices() {
    // Reap any previously disconnected hidraw reader threads cleanly
    {
        std::vector<std::shared_ptr<HidrawSlot>> to_reap;
        {
            std::lock_guard<std::mutex> lk(slots_mu_);
            to_reap.swap(retired_hidraw_);
        }
        for (auto& old_hs : to_reap) {
            if (old_hs) teardown_hidraw_slot(old_hs, false);
        }
    }

    std::error_code ec;
    if (!std::filesystem::exists("/sys/class/hidraw", ec)) return;

    for (const auto& entry : std::filesystem::directory_iterator("/sys/class/hidraw", ec)) {
        if (!running_.load()) break;
        std::string node_name = entry.path().filename().string();
        if (node_name.rfind("hidraw", 0) != 0) continue;

        std::string dev_path = "/dev/" + node_name;

        // Check if this hidraw path is already open
        {
            std::lock_guard<std::mutex> lk(slots_mu_);
            bool already = false;
            for (const auto& hs : hidraw_slots_) {
                if (hs && hs->dev_path == dev_path) {
                    already = true;
                    break;
                }
            }
            if (already) continue;
        }

        std::ifstream uev(entry.path() / "device" / "uevent");
        if (!uev.is_open()) continue;
        std::ostringstream ss;
        ss << uev.rdbuf();

        uint32_t bus = 0;
        uint16_t vid = 0, pid = 0;
        std::string hname, hphys, huniq;
        if (!parse_hidraw_uevent(ss.str(), bus, vid, pid, hname, hphys, huniq)) continue;
        if (!is_supported_sony_hidraw(vid, pid)) continue;

        // Prevent loopback self-capture of RaguDesk's own virtual UHID devices
        if (hphys.rfind("ragudesk/uhid/", 0) == 0) continue;

        int fd = ::open(dev_path.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) {
            continue; // No hidraw permission; SDL3 will pick it up cleanly as fallback
        }

        int wake_fd = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
        if (wake_fd < 0) {
            ::close(fd);
            continue;
        }

        GamepadType gtype = classify_gamepad_type(vid, pid);
        bool is_ds4 = (gtype == GamepadType::DUALSHOCK4);
        bool is_bt = (bus == BUS_BLUETOOTH);
        GamepadTransport transport = is_bt ? GamepadTransport::RAW_HID_BT
                                           : GamepadTransport::RAW_HID_USB;

        GamepadInfo info{};
        info.type = gtype;
        info.transport = transport;
        info.vendor_id = vid;
        info.product_id = pid;
        info.version = 0x0111;
        info.capabilities = default_gamepad_caps(gtype, transport);
        info.name = hname.empty()
                        ? (is_ds4 ? "Wireless Controller" : "DualSense Wireless Controller")
                        : hname;

        // Read real hardware Feature Reports and bundle into "RGF1" TLV inside hid_report_desc.
        // Note: reading 0x05 on DualSense BT (or 0x02 on DS4 BT) ALSO switches the controller
        // from basic 10B 0x01 mode into full 78B 0x31/0x11 mode with touchpad & IMU!
        std::vector<uint8_t> feat;
        if (!is_ds4) {
            if (read_hidraw_feature(fd, 0x05, kDualSenseCalib05Size, feat) && feat.size() >= 35) {
                append_gamepad_feature_tlv(info.hid_report_desc, 0x05, feat.data(), feat.size());
            }
            if (read_hidraw_feature(fd, 0x09, kDualSensePairing09Size, feat) && feat.size() >= 7) {
                append_gamepad_feature_tlv(info.hid_report_desc, 0x09, feat.data(), feat.size());
            }
            if (read_hidraw_feature(fd, 0x20, kDualSenseFirmware20Size, feat) && feat.size() >= 46) {
                append_gamepad_feature_tlv(info.hid_report_desc, 0x20, feat.data(), feat.size());
            }
            // Only advertise 4ch HD Haptics if a physical DualSense USB audio sink exists
            if (!find_physical_dualsense_audio_sink().empty()) {
                info.capabilities |= GP_CAP_HAPTIC_AUDIO_4CH;
            } else {
                info.capabilities = static_cast<uint16_t>(
                    info.capabilities & ~static_cast<uint16_t>(GP_CAP_HAPTIC_AUDIO_4CH));
            }
        } else {
            if (!is_bt) {
                if (read_hidraw_feature(fd, 0x02, kDs4Calib02Size, feat) && feat.size() >= 35) {
                    append_gamepad_feature_tlv(info.hid_report_desc, 0x02, feat.data(), feat.size());
                }
                if (read_hidraw_feature(fd, 0x12, kDs4Mac12Size, feat) && feat.size() >= 7) {
                    append_gamepad_feature_tlv(info.hid_report_desc, 0x12, feat.data(), feat.size());
                }
                if (read_hidraw_feature(fd, 0xA3, kDs4FirmwareA3Size, feat) && feat.size() >= 43) {
                    append_gamepad_feature_tlv(info.hid_report_desc, 0xA3, feat.data(), feat.size());
                }
            } else {
                // Trigger full 78B 0x11 BT mode without forwarding BT-layout 0x05 as USB 0x02
                (void)read_hidraw_feature(fd, 0x02, kDs4Calib02Size, feat);
                if (read_hidraw_feature(fd, 0xA3, kDs4FirmwareA3Size, feat) && feat.size() >= 43) {
                    append_gamepad_feature_tlv(info.hid_report_desc, 0xA3, feat.data(), feat.size());
                }
            }
        }

        auto hs = std::make_shared<HidrawSlot>();
        hs->dev_path = dev_path;
        hs->norm_serial = normalize_serial_hex(huniq);
        hs->is_ds4 = is_ds4;
        hs->is_bt = is_bt;
        hs->fd = fd;
        hs->wake_fd = wake_fd;

        int slot_idx = -1;
        {
            std::lock_guard<std::mutex> lk(slots_mu_);
            // Re-check uniqueness under lock
            bool dup = false;
            for (const auto& existing : hidraw_slots_) {
                if (existing && existing->dev_path == dev_path) {
                    dup = true;
                    break;
                }
            }
            if (!dup) {
                slot_idx = alloc_slot_locked();
                if (slot_idx >= 0) {
                    info.slot = static_cast<uint8_t>(slot_idx);
                    hs->slot = info.slot;
                    hs->info = info;
                    hidraw_slots_[static_cast<size_t>(slot_idx)] = hs;
                }
            }
        }

        if (slot_idx < 0) {
            ::close(wake_fd);
            ::close(fd);
            continue;
        }

        log("Attached raw HID Sony controller on slot " + std::to_string(hs->slot) +
            " (" + dev_path + ", " + (is_bt ? "Bluetooth" : "USB") +
            ", caps=0x" + std::to_string(hs->info.capabilities) + ")");
        if (on_connect) on_connect(hs->info);
        hs->read_thread = std::thread(&LinuxGamepadClient::hidraw_read_loop, this, hs);
    }
}

void LinuxGamepadClient::hidraw_read_loop(std::shared_ptr<HidrawSlot> hs) {
    struct pollfd pfds[2]{};
    pfds[0].fd = hs->fd;
    pfds[0].events = POLLIN;
    pfds[1].fd = hs->wake_fd;
    pfds[1].events = POLLIN;

    uint8_t raw[128]{};
    uint8_t usb64[64]{};
    uint8_t last_sent[64]{};
    bool has_last = false;
    auto last_emit_ts = std::chrono::steady_clock::now();
    bool disconnected_by_hw = false;

    while (running_.load() && !hs->stop_flag.load()) {
        int rc = ::poll(pfds, 2, 100);
        if (rc < 0) {
            if (errno == EINTR) continue;
            disconnected_by_hw = true;
            break;
        }
        if (rc == 0) continue;
        if ((pfds[1].revents & POLLIN) != 0) break;
        if ((pfds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
            disconnected_by_hw = true;
            break;
        }
        if ((pfds[0].revents & POLLIN) == 0) continue;

        while (running_.load() && !hs->stop_flag.load()) {
            ssize_t n = ::read(hs->fd, raw, sizeof(raw));
            if (n < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                if (errno == EINTR) continue;
                disconnected_by_hw = true;
                break;
            }
            if (n == 0) {
                disconnected_by_hw = true;
                break;
            }

            bool ok = hs->is_ds4
                          ? ds4_bt_input_to_usb(raw, static_cast<size_t>(n), usb64, false)
                          : dualsense_bt_input_to_usb(raw, static_cast<size_t>(n), usb64, false);
            if (!ok) continue;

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
        if (disconnected_by_hw) break;
    }

    if (disconnected_by_hw && running_.load() && !hs->stop_flag.load()) {
        bool was_owner = false;
        {
            std::lock_guard<std::mutex> lk(slots_mu_);
            if (hidraw_slots_[hs->slot] == hs) {
                retired_hidraw_.push_back(std::move(hidraw_slots_[hs->slot]));
                was_owner = true;
            }
        }
        {
            std::lock_guard<std::mutex> lk(hs->write_mu);
            if (hs->fd >= 0) {
                ::close(hs->fd);
                hs->fd = -1;
            }
        }
        if (was_owner) {
            log("Detached raw HID controller on slot " + std::to_string(hs->slot) +
                " (" + hs->dev_path + ")");
            if (on_disconnect && running_.load()) on_disconnect(hs->slot);
        }
    }
}

void LinuxGamepadClient::teardown_hidraw_slot(const std::shared_ptr<HidrawSlot>& hs,
                                              bool emit_disc) {
    if (!hs) return;
    hs->stop_flag.store(true);
    wake_efd(hs->wake_fd);

    if (hs->read_thread.joinable() &&
        hs->read_thread.get_id() != std::this_thread::get_id()) {
        hs->read_thread.join();
    }

    {
        std::lock_guard<std::mutex> lk(hs->write_mu);
        if (hs->fd >= 0) {
            ::close(hs->fd);
            hs->fd = -1;
        }
    }
    if (hs->wake_fd >= 0) {
        ::close(hs->wake_fd);
        hs->wake_fd = -1;
    }
    if (emit_disc && on_disconnect) {
        on_disconnect(hs->slot);
    }
}

void LinuxGamepadClient::handle_raw_hid_out(uint8_t slot, const uint8_t* report, size_t len) {
    if (!running_.load() || slot >= kMaxGamepads || !report || len == 0) return;

    std::shared_ptr<HidrawSlot> hs;
    {
        std::lock_guard<std::mutex> lk(slots_mu_);
        hs = hidraw_slots_[slot];
    }
    if (!hs) return;

    std::lock_guard<std::mutex> lk(hs->write_mu);
    if (hs->fd < 0) return;

    if (!hs->is_ds4) {
        if (!hs->is_bt) {
            write_hidraw_all(hs->fd, report, len);
        } else {
            uint8_t bt78[kDualSenseBtOutputSize]{};
            uint8_t seq = hs->bt_out_seq.fetch_add(1, std::memory_order_relaxed) & 0x0Fu;
            if (dualsense_usb_output_to_bt(report, len, seq, bt78)) {
                write_hidraw_all(hs->fd, bt78, sizeof(bt78));
            }
        }
    } else {
        if (!hs->is_bt) {
            write_hidraw_all(hs->fd, report, len);
        } else {
            uint8_t bt78[kDs4BtOutputSize]{};
            if (ds4_usb_output_to_bt(report, len, bt78)) {
                write_hidraw_all(hs->fd, bt78, sizeof(bt78));
            }
        }
    }
}

// ============================================================================
// SDL3 Gamepad API (Xbox / Generic / Fallback)
// ============================================================================

void LinuxGamepadClient::scan_sdl_gamepads() {
    int count = 0;
    SDL_JoystickID* ids = SDL_GetGamepads(&count);
    if (!ids) return;
    for (int i = 0; i < count; ++i) {
        attach_sdl_gamepad(ids[i]);
    }
    SDL_free(ids);
}

void LinuxGamepadClient::attach_sdl_gamepad(SDL_JoystickID id) {
    if (!running_.load() || id == 0) return;

    uint16_t vid = SDL_GetGamepadVendorForID(id);
    uint16_t pid = SDL_GetGamepadProductForID(id);

    {
        std::lock_guard<std::mutex> lk(slots_mu_);
        for (const auto& ss : sdl_slots_) {
            if (ss && ss->instance_id == id) return; // Already attached
        }
    }

    SDL_Gamepad* gp = SDL_OpenGamepad(id);
    if (!gp) return;

    const char* raw_name = SDL_GetGamepadName(gp);
    const char* raw_serial = SDL_GetGamepadSerial(gp);
    std::string name = raw_name ? raw_name : "Gamepad";
    std::string serial = raw_serial ? raw_serial : "";

    auto ss = std::make_shared<SdlSlot>();
    ss->instance_id = id;
    ss->gamepad = gp;
    ss->norm_serial = normalize_serial_hex(serial);

    GamepadInfo info{};
    info.type = classify_gamepad_type(vid, pid);
    info.transport = GamepadTransport::ABSTRACT;
    info.vendor_id = vid;
    info.product_id = pid;
    info.version = SDL_GetGamepadProductVersion(gp);
    info.capabilities = default_gamepad_caps(info.type, GamepadTransport::ABSTRACT);
    info.name = name;

    SDL_PropertiesID props = SDL_GetGamepadProperties(gp);
    if (props != 0) {
        if (SDL_GetBooleanProperty(props, SDL_PROP_GAMEPAD_CAP_RUMBLE_BOOLEAN, false)) {
            info.capabilities |= GP_CAP_RUMBLE;
        }
        if (SDL_GetBooleanProperty(props, SDL_PROP_GAMEPAD_CAP_TRIGGER_RUMBLE_BOOLEAN, false)) {
            info.capabilities |= GP_CAP_TRIGGER_RUMBLE;
        }
        if (SDL_GetBooleanProperty(props, SDL_PROP_GAMEPAD_CAP_RGB_LED_BOOLEAN, false)) {
            info.capabilities |= GP_CAP_LIGHTBAR;
        }
    }

    // Enable IMU sensors if available on this SDL3 controller
    if (SDL_GamepadHasSensor(gp, SDL_SENSOR_GYRO)) {
        SDL_SetGamepadSensorEnabled(gp, SDL_SENSOR_GYRO, true);
        info.capabilities |= GP_CAP_IMU;
    }
    if (SDL_GamepadHasSensor(gp, SDL_SENSOR_ACCEL)) {
        SDL_SetGamepadSensorEnabled(gp, SDL_SENSOR_ACCEL, true);
    }
    if (SDL_GetNumGamepadTouchpads(gp) > 0) {
        info.capabilities |= GP_CAP_TOUCHPAD;
    }

    int slot_idx = -1;
    bool skip_claimed = false;
    {
        std::lock_guard<std::mutex> lk(slots_mu_);
        if (is_sony_claimed_by_hidraw_locked(vid, pid, serial)) {
            skip_claimed = true;
        } else {
            slot_idx = alloc_slot_locked();
            if (slot_idx >= 0) {
                info.slot = static_cast<uint8_t>(slot_idx);
                ss->slot = info.slot;
                ss->info = info;
                sdl_slots_[static_cast<size_t>(slot_idx)] = ss;
            }
        }
    }

    if (skip_claimed || slot_idx < 0) {
        SDL_CloseGamepad(gp);
        return;
    }

    log("Attached SDL3 gamepad on slot " + std::to_string(ss->slot) + " (" + info.name + ")");
    if (on_connect) on_connect(ss->info);
}

void LinuxGamepadClient::detach_sdl_gamepad(SDL_JoystickID id) {
    std::shared_ptr<SdlSlot> removed;
    {
        std::lock_guard<std::mutex> lk(slots_mu_);
        for (size_t i = 0; i < kMaxGamepads; ++i) {
            if (sdl_slots_[i] && sdl_slots_[i]->instance_id == id) {
                removed = std::move(sdl_slots_[i]);
                break;
            }
        }
    }
    if (!removed) return;

    {
        std::lock_guard<std::mutex> lk(removed->gp_mu);
        if (removed->gamepad) {
            SDL_CloseGamepad(removed->gamepad);
            removed->gamepad = nullptr;
        }
    }
    log("Detached SDL3 gamepad on slot " + std::to_string(removed->slot));
    if (on_disconnect && running_.load()) on_disconnect(removed->slot);
}

void LinuxGamepadClient::handle_sdl_event(const SDL_Event& ev) {
    if (!running_.load()) return;

    switch (ev.type) {
        case SDL_EVENT_GAMEPAD_ADDED:
            attach_sdl_gamepad(ev.gdevice.which);
            break;
        case SDL_EVENT_GAMEPAD_REMOVED:
            detach_sdl_gamepad(ev.gdevice.which);
            break;
        case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        case SDL_EVENT_GAMEPAD_BUTTON_UP:
        case SDL_EVENT_GAMEPAD_AXIS_MOTION:
        case SDL_EVENT_GAMEPAD_TOUCHPAD_DOWN:
        case SDL_EVENT_GAMEPAD_TOUCHPAD_MOTION:
        case SDL_EVENT_GAMEPAD_TOUCHPAD_UP:
        case SDL_EVENT_GAMEPAD_SENSOR_UPDATE: {
            SDL_JoystickID which = 0;
            if (ev.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN ||
                ev.type == SDL_EVENT_GAMEPAD_BUTTON_UP) {
                which = ev.gbutton.which;
            } else if (ev.type == SDL_EVENT_GAMEPAD_AXIS_MOTION) {
                which = ev.gaxis.which;
            } else if (ev.type == SDL_EVENT_GAMEPAD_SENSOR_UPDATE) {
                which = ev.gsensor.which;
            } else {
                which = ev.gtouchpad.which;
            }
            std::lock_guard<std::mutex> lk(slots_mu_);
            for (const auto& ss : sdl_slots_) {
                if (ss && ss->instance_id == which) {
                    ss->dirty = true;
                    break;
                }
            }
            break;
        }
        default:
            break;
    }
}

void LinuxGamepadClient::poll_sdl_gamepads() {
    if (!running_.load()) return;

    std::array<std::shared_ptr<SdlSlot>, kMaxGamepads> snap{};
    {
        std::lock_guard<std::mutex> lk(slots_mu_);
        snap = sdl_slots_;
    }

    auto now = std::chrono::steady_clock::now();
    for (auto& ss : snap) {
        if (!ss) continue;

        GamepadState gs{};
        bool should_send = false;
        {
            std::lock_guard<std::mutex> lk(ss->gp_mu);
            SDL_Gamepad* gp = ss->gamepad;
            if (!gp || !SDL_GamepadConnected(gp)) continue;

            gs.slot = ss->slot;
            gs.lx = SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_LEFTX);
            gs.ly = SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_LEFTY);
            gs.rx = SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_RIGHTX);
            gs.ry = SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_RIGHTY);

            int lt_raw = SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_LEFT_TRIGGER);
            int rt_raw = SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER);
            gs.lt = (lt_raw > 0)
                        ? static_cast<uint16_t>(std::min<int>(65535, (lt_raw * 65535) / 32767))
                        : 0;
            gs.rt = (rt_raw > 0)
                        ? static_cast<uint16_t>(std::min<int>(65535, (rt_raw * 65535) / 32767))
                        : 0;

            uint32_t btns = 0;
            if (SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_SOUTH)) btns |= GP_BTN_A;
            if (SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_EAST)) btns |= GP_BTN_B;
            if (SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_WEST)) btns |= GP_BTN_X;
            if (SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_NORTH)) btns |= GP_BTN_Y;
            if (SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER)) btns |= GP_BTN_LB;
            if (SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER)) btns |= GP_BTN_RB;
            if (SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_BACK)) btns |= GP_BTN_BACK;
            if (SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_START)) btns |= GP_BTN_START;
            if (SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_GUIDE)) btns |= GP_BTN_GUIDE;
            if (SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_LEFT_STICK)) btns |= GP_BTN_LS;
            if (SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_RIGHT_STICK)) btns |= GP_BTN_RS;
            if (SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_DPAD_UP)) btns |= GP_BTN_DPAD_UP;
            if (SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_DPAD_DOWN)) btns |= GP_BTN_DPAD_DOWN;
            if (SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_DPAD_LEFT)) btns |= GP_BTN_DPAD_LEFT;
            if (SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_DPAD_RIGHT)) btns |= GP_BTN_DPAD_RIGHT;
            if (SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_TOUCHPAD)) btns |= GP_BTN_TOUCHPAD;
            if (SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_MISC1)) btns |= GP_BTN_MUTE;
            gs.buttons = btns;

            int bat_pct = -1;
            SDL_PowerState pstate = SDL_GetGamepadPowerInfo(gp, &bat_pct);
            gs.battery_level = (bat_pct >= 0 && bat_pct <= 100)
                                   ? static_cast<uint8_t>(bat_pct)
                                   : 0xFFu;
            if (pstate == SDL_POWERSTATE_CHARGING) gs.battery_charging = 1;
            else if (pstate == SDL_POWERSTATE_CHARGED) gs.battery_charging = 2;
            else gs.battery_charging = 0;

            float gyro[3]{}, accel[3]{};
            if (SDL_GamepadSensorEnabled(gp, SDL_SENSOR_GYRO) &&
                SDL_GetGamepadSensorData(gp, SDL_SENSOR_GYRO, gyro, 3)) {
                gs.gyro_x = gyro[0];
                gs.gyro_y = gyro[1];
                gs.gyro_z = gyro[2];
                if (SDL_GamepadSensorEnabled(gp, SDL_SENSOR_ACCEL) &&
                    SDL_GetGamepadSensorData(gp, SDL_SENSOR_ACCEL, accel, 3)) {
                    gs.accel_x = accel[0];
                    gs.accel_y = accel[1];
                    gs.accel_z = accel[2];
                }
                gs.flags |= GP_STATE_HAS_IMU;
            }

            if (SDL_GetNumGamepadTouchpads(gp) > 0) {
                int max_f = std::min(2, SDL_GetNumGamepadTouchpadFingers(gp, 0));
                for (int f = 0; f < max_f; ++f) {
                    bool down = false;
                    float tx = 0.0f, ty = 0.0f, pressure = 0.0f;
                    if (SDL_GetGamepadTouchpadFinger(gp, 0, f, &down, &tx, &ty, &pressure)) {
                        gs.touch[f].active = down ? 1 : 0;
                        gs.touch[f].id = static_cast<uint8_t>(f);
                        gs.touch[f].x = static_cast<uint16_t>(std::clamp(tx, 0.0f, 1.0f) * 1919.0f);
                        gs.touch[f].y = static_cast<uint16_t>(std::clamp(ty, 0.0f, 1.0f) * 1079.0f);
                    }
                }
                gs.flags |= GP_STATE_HAS_TOUCH;
            }

            bool changed = !ss->has_last_state ||
                           gs.buttons != ss->last_state.buttons ||
                           gs.lx != ss->last_state.lx || gs.ly != ss->last_state.ly ||
                           gs.rx != ss->last_state.rx || gs.ry != ss->last_state.ry ||
                           gs.lt != ss->last_state.lt || gs.rt != ss->last_state.rt;
            bool elapsed_4ms = (now - ss->last_send_ts) >= std::chrono::milliseconds(4);
            bool elapsed_25ms = (now - ss->last_send_ts) >= std::chrono::milliseconds(25);
            bool has_imu_touch = (gs.flags & (GP_STATE_HAS_IMU | GP_STATE_HAS_TOUCH)) != 0;

            if (changed || (ss->dirty && elapsed_4ms) || (has_imu_touch && elapsed_25ms)) {
                gs.seq = ss->seq++;
                ss->last_state = gs;
                ss->has_last_state = true;
                ss->dirty = false;
                ss->last_send_ts = now;
                should_send = true;
            }
        }

        if (should_send && on_state) {
            on_state(gs);
        }
    }
}

void LinuxGamepadClient::handle_feedback(const GamepadFeedback& fb) {
    if (!running_.load() || fb.slot >= kMaxGamepads) return;

    std::shared_ptr<SdlSlot> ss;
    std::shared_ptr<HidrawSlot> hs;
    {
        std::lock_guard<std::mutex> lk(slots_mu_);
        ss = sdl_slots_[fb.slot];
        hs = hidraw_slots_[fb.slot];
    }

    if (ss) {
        std::lock_guard<std::mutex> lk(ss->gp_mu);
        if (!ss->gamepad) return;
        if ((fb.flags & GP_FB_RUMBLE) != 0) {
            uint32_t dur = (fb.low_freq_rumble == 0 && fb.high_freq_rumble == 0)
                               ? 0u
                               : (fb.duration_ms > 0 ? fb.duration_ms : 5000u);
            SDL_RumbleGamepad(ss->gamepad, fb.low_freq_rumble, fb.high_freq_rumble, dur);
        }
        if ((fb.flags & GP_FB_TRIGGER_RUMBLE) != 0) {
            uint32_t dur = (fb.left_trigger_rumble == 0 && fb.right_trigger_rumble == 0)
                               ? 0u
                               : (fb.duration_ms > 0 ? fb.duration_ms : 5000u);
            SDL_RumbleGamepadTriggers(ss->gamepad, fb.left_trigger_rumble,
                                      fb.right_trigger_rumble, dur);
        }
        if ((fb.flags & GP_FB_LIGHTBAR) != 0) {
            SDL_SetGamepadLED(ss->gamepad, fb.led_r, fb.led_g, fb.led_b);
        }
    } else if (hs && !hs->is_ds4) {
        // Fallback if host sent abstract feedback for a raw DualSense slot
        uint8_t usb48[kDualSenseUsbOutputSize]{};
        build_dualsense_usb_output_from_feedback(fb, usb48);
        handle_raw_hid_out(fb.slot, usb48, sizeof(usb48));
    }
}

// ============================================================================
// 4-Channel DualSense Haptic Audio Playback (PipeWire / PulseAudio)
// ============================================================================

void LinuxGamepadClient::push_haptic_audio_4ch(uint8_t slot, const int16_t* pcm_4ch, size_t frames) {
    (void)slot;
    if (!running_.load() || !pcm_4ch || frames == 0) return;

    std::vector<int16_t> chunk(pcm_4ch, pcm_4ch + frames * 4u);
    {
        std::lock_guard<std::mutex> lk(haptic_mu_);
        // Cap queue at ~60ms (6 x 10ms blocks) to guarantee low-latency haptic sync
        while (haptic_queue_.size() >= 6) {
            haptic_queue_.pop_front();
        }
        haptic_queue_.push_back(std::move(chunk));
    }
    haptic_cv_.notify_one();
}

void LinuxGamepadClient::haptic_playback_loop() {
    pa_simple* pa = nullptr;
    auto last_probe = std::chrono::steady_clock::time_point{};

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

    constexpr uint32_t kChunkBytes = 480 * 4 * sizeof(int16_t);
    pa_buffer_attr attr{};
    attr.maxlength = kChunkBytes * 6;
    attr.tlength = kChunkBytes * 2;
    attr.prebuf = kChunkBytes;
    attr.minreq = kChunkBytes;
    attr.fragsize = static_cast<uint32_t>(-1);

    while (running_.load()) {
        std::vector<int16_t> pcm;
        {
            std::unique_lock<std::mutex> lk(haptic_mu_);
            haptic_cv_.wait(lk, [this]() { return !running_.load() || !haptic_queue_.empty(); });
            if (!running_.load()) break;
            pcm = std::move(haptic_queue_.front());
            haptic_queue_.pop_front();
        }
        if (pcm.empty()) continue;

        if (!pa) {
            auto now = std::chrono::steady_clock::now();
            if (last_probe != std::chrono::steady_clock::time_point{} &&
                now - last_probe < std::chrono::seconds(2)) {
                continue;
            }
            last_probe = now;
            std::string sink = find_physical_dualsense_audio_sink();
            if (sink.empty()) continue;

            int err = 0;
            pa = pa_simple_new(nullptr, "RaguDesk", PA_STREAM_PLAYBACK, sink.c_str(),
                               "DualSense 4ch Haptics", &ss, &cmap, &attr, &err);
            if (!pa) {
                log("Failed to open DualSense 4ch audio sink '" + sink + "': " +
                    std::string(pa_strerror(err)));
                continue;
            }
            log("Opened DualSense 4ch haptic audio playback on sink '" + sink + "'");
        }

        int err = 0;
        if (pa_simple_write(pa, pcm.data(), pcm.size() * sizeof(int16_t), &err) < 0) {
            pa_simple_free(pa);
            pa = nullptr;
        }
    }

    if (pa) {
        pa_simple_free(pa);
    }
}

} // namespace novadesk
