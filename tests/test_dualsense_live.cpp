#include "../core/dualsense_hid.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <csignal>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <pulse/channelmap.h>
#include <pulse/error.h>
#include <pulse/simple.h>
#include <sstream>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

volatile std::sig_atomic_t g_interrupted = 0;

void handle_signal(int) {
    g_interrupted = 1;
}

struct HidrawCandidate {
    std::string dev_path;
    std::string name;
    std::string phys;
    uint32_t bus = 0;
    uint16_t vid = 0;
    uint16_t pid = 0;
    bool is_ragudesk_uhid = false;
};

bool parse_uevent(const std::string& path, HidrawCandidate& out) {
    std::ifstream ifs(path);
    if (!ifs.is_open()) return false;

    bool has_id = false;
    std::string line;
    while (std::getline(ifs, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("HID_ID=", 0) == 0) {
            unsigned int bus = 0, vid = 0, pid = 0;
            if (std::sscanf(line.c_str() + 7, "%x:%x:%x", &bus, &vid, &pid) == 3) {
                out.bus = static_cast<uint32_t>(bus);
                out.vid = static_cast<uint16_t>(vid & 0xFFFFu);
                out.pid = static_cast<uint16_t>(pid & 0xFFFFu);
                has_id = true;
            }
        } else if (line.rfind("HID_NAME=", 0) == 0) {
            out.name = line.substr(9);
        } else if (line.rfind("HID_PHYS=", 0) == 0) {
            out.phys = line.substr(9);
        }
    }
    out.is_ragudesk_uhid = (out.phys.rfind("ragudesk/uhid/", 0) == 0);
    return has_id;
}

bool is_dualsense_ids(uint16_t vid, uint16_t pid) {
    return vid == novadesk::kSonyVendorId &&
           (pid == novadesk::kDualSenseProductId ||
            pid == novadesk::kDualSenseEdgeProductId);
}

bool find_dualsense_hidraw(HidrawCandidate& chosen) {
    std::error_code ec;
    std::vector<std::string> entries;
    for (const auto& entry : std::filesystem::directory_iterator("/sys/class/hidraw", ec)) {
        std::string fname = entry.path().filename().string();
        if (fname.rfind("hidraw", 0) == 0) {
            entries.push_back(fname);
        }
    }
    if (ec || entries.empty()) return false;

    std::sort(entries.begin(), entries.end(), [](const std::string& a, const std::string& b) {
        if (a.size() != b.size()) return a.size() < b.size();
        return a < b;
    });

    bool has_fallback = false;
    HidrawCandidate fallback{};

    for (const auto& fname : entries) {
        HidrawCandidate cand{};
        cand.dev_path = "/dev/" + fname;
        std::string uevent_path = "/sys/class/hidraw/" + fname + "/device/uevent";
        if (!parse_uevent(uevent_path, cand)) continue;

        if (cand.is_ragudesk_uhid && is_dualsense_ids(cand.vid, cand.pid)) {
            chosen = cand;
            return true;
        }
        if (cand.is_ragudesk_uhid && !has_fallback) {
            fallback = cand;
            has_fallback = true;
        } else if (is_dualsense_ids(cand.vid, cand.pid) && !has_fallback) {
            fallback = cand;
            has_fallback = true;
        }
    }

    if (has_fallback) {
        chosen = fallback;
        return true;
    }
    return false;
}

bool send_dualsense_output(int fd, bool is_bt, uint8_t& bt_seq,
                           const uint8_t usb48[novadesk::kDualSenseUsbOutputSize]) {
    if (is_bt) {
        uint8_t bt78[novadesk::kDualSenseBtOutputSize]{};
        if (!novadesk::dualsense_usb_output_to_bt(usb48, novadesk::kDualSenseUsbOutputSize,
                                                  bt_seq++ & 0x0Fu, bt78)) {
            return false;
        }
        ssize_t n = ::write(fd, bt78, sizeof(bt78));
        return n == static_cast<ssize_t>(sizeof(bt78));
    }
    ssize_t n = ::write(fd, usb48, novadesk::kDualSenseUsbOutputSize);
    return n == static_cast<ssize_t>(novadesk::kDualSenseUsbOutputSize);
}

void sleep_interruptible_ms(int total_ms) {
    int remaining = total_ms;
    while (remaining > 0 && !g_interrupted) {
        int step = std::min(remaining, 25);
        std::this_thread::sleep_for(std::chrono::milliseconds(step));
        remaining -= step;
    }
}

bool pactl_sink_exists(const std::string& sink_name) {
    FILE* fp = ::popen("pactl list short sinks 2>/dev/null", "r");
    if (!fp) return false;
    std::string out;
    char buf[256];
    while (std::fgets(buf, sizeof(buf), fp)) {
        out += buf;
    }
    ::pclose(fp);

    std::istringstream iss(out);
    std::string line;
    while (std::getline(iss, line)) {
        size_t t1 = line.find('\t');
        if (t1 == std::string::npos) continue;
        size_t t2 = line.find('\t', t1 + 1);
        std::string name = (t2 == std::string::npos)
                               ? line.substr(t1 + 1)
                               : line.substr(t1 + 1, t2 - (t1 + 1));
        if (name == sink_name) return true;
    }
    return false;
}

std::string resolve_haptic_sink_name(const std::string& phys) {
    // Prefer matching ragudesk_ds_slotN if HID_PHYS is ragudesk/uhid/slotN, else ragudesk_ds_slot0
    const std::string prefix = "ragudesk/uhid/slot";
    if (phys.rfind(prefix, 0) == 0 && phys.size() > prefix.size()) {
        std::string candidate = "ragudesk_ds_slot" + phys.substr(prefix.size());
        if (pactl_sink_exists(candidate)) {
            return candidate;
        }
    }
    if (pactl_sink_exists("ragudesk_ds_slot0")) {
        return "ragudesk_ds_slot0";
    }
    return {};
}

bool play_4ch_voice_coil_pulse(const std::string& sink_name) {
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

    int err = 0;
    pa_simple* pa = pa_simple_new(nullptr, "RaguDeskDualSenseTest", PA_STREAM_PLAYBACK,
                                  sink_name.c_str(), "DualSense 120Hz 4ch Voice-Coil Pulse",
                                  &ss, &cmap, nullptr, &err);
    if (!pa) {
        std::cerr << "  [warn] pa_simple_new(" << sink_name << ") failed: "
                  << pa_strerror(err) << "\n";
        return false;
    }

    // Two crisp 250ms 120Hz voice-coil pulses separated by 100ms silence (total 600ms)
    // Channels 0 & 1 (speaker/headset) stay silent; channels 2 & 3 (ch 3 & 4) drive L/R voice coils.
    constexpr double kSampleRate = 48000.0;
    constexpr double kFreqHz = 120.0;
    constexpr double kTwoPi = 6.28318530717958647692;
    constexpr size_t kPulseFrames = 12000; // 250ms
    constexpr size_t kGapFrames = 4800;    // 100ms
    constexpr size_t kFadeFrames = 720;    // 15ms raised-cosine fade
    constexpr size_t kTotalFrames = kPulseFrames * 2 + kGapFrames;

    std::vector<int16_t> pcm(kTotalFrames * 4, 0);
    auto fill_pulse = [&](size_t offset_frames) {
        for (size_t i = 0; i < kPulseFrames; ++i) {
            double env = 1.0;
            if (i < kFadeFrames) {
                env = 0.5 * (1.0 - std::cos(3.14159265358979323846 * static_cast<double>(i) /
                                            static_cast<double>(kFadeFrames)));
            } else if (i + kFadeFrames >= kPulseFrames) {
                size_t tail = kPulseFrames - 1 - i;
                env = 0.5 * (1.0 - std::cos(3.14159265358979323846 * static_cast<double>(tail) /
                                            static_cast<double>(kFadeFrames)));
            }
            double t = static_cast<double>(i) / kSampleRate;
            int16_t sample = static_cast<int16_t>(std::llround(22000.0 * env * std::sin(kTwoPi * kFreqHz * t)));
            size_t idx = (offset_frames + i) * 4;
            pcm[idx + 0] = 0;      // ch 1: front-left (speaker L)
            pcm[idx + 1] = 0;      // ch 2: front-right (speaker R)
            pcm[idx + 2] = sample; // ch 3: rear-left (left voice-coil haptic)
            pcm[idx + 3] = sample; // ch 4: rear-right (right voice-coil haptic)
        }
    };
    fill_pulse(0);
    fill_pulse(kPulseFrames + kGapFrames);

    constexpr size_t kChunkFrames = 480; // 10ms chunks
    bool ok = true;
    for (size_t pos = 0; pos < kTotalFrames && !g_interrupted; pos += kChunkFrames) {
        size_t nframes = std::min(kChunkFrames, kTotalFrames - pos);
        if (pa_simple_write(pa, pcm.data() + pos * 4, nframes * 4 * sizeof(int16_t), &err) < 0) {
            std::cerr << "  [warn] pa_simple_write failed: " << pa_strerror(err) << "\n";
            ok = false;
            break;
        }
    }
    if (ok && !g_interrupted) {
        pa_simple_drain(pa, &err);
    }
    pa_simple_free(pa);
    return ok;
}

} // namespace

int main(int argc, char** argv) {
    std::signal(SIGINT, handle_signal);
    std::signal(SIGTERM, handle_signal);

    HidrawCandidate target{};
    if (argc >= 2) {
        std::string arg1 = argv[1];
        if (arg1 == "-h" || arg1 == "--help") {
            std::cout << "Usage: " << argv[0] << " [/dev/hidrawN]\n"
                      << "Runs a 3-second live DualSense Lightbar, Player LEDs, Adaptive Triggers,\n"
                      << "Rumble, and 4ch Voice-Coil Haptics diagnostic against a RaguDesk UHID\n"
                      << "or local Sony DualSense (054C:0CE6) controller.\n";
            return 0;
        }
        target.dev_path = arg1;
        std::string base = std::filesystem::path(arg1).filename().string();
        (void)parse_uevent("/sys/class/hidraw/" + base + "/device/uevent", target);
    } else if (!find_dualsense_hidraw(target)) {
        std::cerr << "[ragudesk-test-dualsense] No DualSense /dev/hidraw* found "
                  << "(looked for HID_PHYS=ragudesk/uhid/* or Sony 054C:0CE6).\n";
        return 1;
    }

    int fd = ::open(target.dev_path.c_str(), O_RDWR | O_CLOEXEC);
    if (fd < 0) {
        std::cerr << "[ragudesk-test-dualsense] Failed to open " << target.dev_path
                  << " (O_RDWR): " << std::strerror(errno) << "\n";
        return 1;
    }

    const bool is_bt = (target.bus == 0x0005u);
    uint8_t bt_seq = 0;

    std::cout << "[ragudesk-test-dualsense] Target: " << target.dev_path
              << " (" << (target.name.empty() ? "DualSense" : target.name)
              << ", phys=\"" << target.phys << "\""
              << ", bus=" << (is_bt ? "BT" : "USB") << ")\n";

    // Release boot fade-out LED animation if active so direct RGB Lightbar takes effect immediately
    {
        uint8_t init_rep[novadesk::kDualSenseUsbOutputSize]{};
        init_rep[0] = 0x02;
        init_rep[39] = novadesk::kDsOutFlag2LightbarSetup;
        init_rep[42] = 0x02; // LIGHT_OUT
        (void)send_dualsense_output(fd, is_bt, bt_seq, init_rep);
        sleep_interruptible_ms(30);
    }

    // Step 1 (1s): Coral Lightbar (244, 90, 60) + Player LEDs + Strong Weapon-click R2
    //              (mode=0x02, start=2, end=6, force=0xFF) & Continuous Bow L2
    //              (mode=0x01, start=1, force=0xD0) + gentle Rumble pulse
    if (!g_interrupted) {
        std::cout << "[Step 1/3] 1.0s — Coral Lightbar (244,90,60), Player LEDs, "
                  << "R2 Weapon-click (mode=0x02), L2 Bow resistance (mode=0x01), gentle Rumble pulse...\n"
                  << std::flush;

        uint8_t rep[novadesk::kDualSenseUsbOutputSize]{};
        rep[0] = 0x02;
        rep[1] = novadesk::kDsOutFlag0CompatibleVibration |
                 novadesk::kDsOutFlag0HapticsSelect |
                 novadesk::kDsOutFlag0RightTrigger |
                 novadesk::kDsOutFlag0LeftTrigger;
        rep[2] = novadesk::kDsOutFlag1Lightbar | novadesk::kDsOutFlag1PlayerIndicator;
        rep[3] = 0x40; // gentle right high-freq motor
        rep[4] = 0x58; // gentle left low-freq motor

        // R2 (bytes 11..21): Strong Weapon-click Adaptive Trigger (mode=0x02, zones 2..6 -> 0x34..0x9C, force=0xFF)
        rep[11] = 0x02;
        rep[12] = 2u * 26u; // start=2 (~22% travel)
        rep[13] = 6u * 26u; // end=6   (~66% travel)
        rep[14] = 0xFF;     // force=max

        // L2 (bytes 22..32): Continuous Bow resistance (mode=0x01, zone start=1 -> 0x1A, force=0xD0)
        rep[22] = 0x01;
        rep[23] = 1u * 26u; // start=1 (~11% travel)
        rep[24] = 0xD0;     // strong continuous force

        rep[43] = 0x00; // high brightness
        rep[44] = 0x15; // 3 Player LEDs
        rep[45] = 244;  // R (Coral)
        rep[46] = 90;   // G
        rep[47] = 60;   // B

        if (!send_dualsense_output(fd, is_bt, bt_seq, rep)) {
            std::cerr << "  [warn] write Step 1 report failed: " << std::strerror(errno) << "\n";
        }
        sleep_interruptible_ms(350);

        // Stop rumble after gentle pulse while holding Coral Lightbar + Adaptive Triggers for rest of 1s
        if (!g_interrupted) {
            rep[3] = 0x00;
            rep[4] = 0x00;
            (void)send_dualsense_output(fd, is_bt, bt_seq, rep);
            sleep_interruptible_ms(650);
        }
    }

    // Step 2 (1s): Cyan Lightbar (40, 194, 235) + Vibration Adaptive Triggers (mode=0x06, freq=35Hz, amp=0xE0)
    //              + 48kHz 4-channel 120Hz voice-coil haptic pulse into ragudesk_ds_slot0 (ch 3 & 4)
    if (!g_interrupted) {
        auto step2_start = std::chrono::steady_clock::now();
        std::string haptic_sink = resolve_haptic_sink_name(target.phys);
        std::cout << "[Step 2/3] 1.0s — Cyan Lightbar (40,194,235), Vibration Triggers "
                  << "(mode=0x06, 35Hz, amp=0xE0)"
                  << (haptic_sink.empty() ? " [no ragudesk_ds_slot* sink]" : (", 120Hz 4ch pulse -> " + haptic_sink))
                  << "...\n"
                  << std::flush;

        uint8_t rep[novadesk::kDualSenseUsbOutputSize]{};
        rep[0] = 0x02;
        rep[1] = novadesk::kDsOutFlag0CompatibleVibration |
                 novadesk::kDsOutFlag0HapticsSelect |
                 novadesk::kDsOutFlag0RightTrigger |
                 novadesk::kDsOutFlag0LeftTrigger;
        rep[2] = novadesk::kDsOutFlag1Lightbar | novadesk::kDsOutFlag1PlayerIndicator;
        rep[3] = 0x00;
        rep[4] = 0x00;

        // R2 & L2: Vibration Adaptive Triggers (mode=0x06, freq=35Hz, amp=0xE0, start=0x20)
        rep[11] = 0x06;
        rep[12] = 35;   // 35 Hz
        rep[13] = 0xE0; // amplitude
        rep[14] = 0x20; // start threshold

        rep[22] = 0x06;
        rep[23] = 35;
        rep[24] = 0xE0;
        rep[25] = 0x20;

        rep[43] = 0x00; // high brightness
        rep[44] = 0x1F; // all 5 Player LEDs
        rep[45] = 40;   // R (Cyan)
        rep[46] = 194;  // G
        rep[47] = 235;  // B

        if (!send_dualsense_output(fd, is_bt, bt_seq, rep)) {
            std::cerr << "  [warn] write Step 2 report failed: " << std::strerror(errno) << "\n";
        }

        if (!haptic_sink.empty()) {
            (void)play_4ch_voice_coil_pulse(haptic_sink);
        }

        auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::steady_clock::now() - step2_start)
                              .count();
        if (elapsed_ms < 1000) {
            sleep_interruptible_ms(static_cast<int>(1000 - elapsed_ms));
        }
    }

    // Step 3: Cleanly reset triggers (mode=0x00), stop rumble, restore soft white-blue Lightbar
    {
        std::cout << "[Step 3/3] Resetting triggers (mode=0x00), stopping rumble, "
                  << "restoring soft white-blue Lightbar (150,195,255)...\n"
                  << std::flush;

        uint8_t rep[novadesk::kDualSenseUsbOutputSize]{};
        rep[0] = 0x02;
        rep[1] = novadesk::kDsOutFlag0CompatibleVibration |
                 novadesk::kDsOutFlag0HapticsSelect |
                 novadesk::kDsOutFlag0RightTrigger |
                 novadesk::kDsOutFlag0LeftTrigger;
        rep[2] = novadesk::kDsOutFlag1Lightbar | novadesk::kDsOutFlag1PlayerIndicator;
        rep[3] = 0x00;  // stop rumble R
        rep[4] = 0x00;  // stop rumble L
        rep[11] = 0x00; // R2 off
        rep[22] = 0x00; // L2 off
        rep[43] = 0x00; // high brightness
        rep[44] = 0x04; // Player 1 center LED
        rep[45] = 150;  // soft white-blue
        rep[46] = 195;
        rep[47] = 255;

        if (!send_dualsense_output(fd, is_bt, bt_seq, rep)) {
            std::cerr << "  [warn] write Step 3 reset report failed: " << std::strerror(errno) << "\n";
        }
    }

    ::close(fd);
    std::cout << "[ragudesk-test-dualsense] Done.\n";
    return 0;
}
