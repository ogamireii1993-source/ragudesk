#include "../core/dualsense_hid.hpp"
#include "../platform/linux/linux_gamepad_client.hpp"
#include "../platform/linux/linux_gamepad_host.hpp"

#include <atomic>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <mutex>
#include <pulse/channelmap.h>
#include <pulse/simple.h>
#include <string>
#include <thread>
#include <unistd.h>
#include <unordered_map>
#include <vector>

using namespace novadesk;

namespace {

std::string capture_pactl_sinks() {
    FILE* fp = ::popen("pactl list short sinks 2>/dev/null", "r");
    if (!fp) return {};
    std::string out;
    char buf[256];
    while (std::fgets(buf, sizeof(buf), fp)) {
        out += buf;
    }
    ::pclose(fp);
    return out;
}

} // namespace

int main() {
    // 1. "RGF1" TLV feature bundle round-trip & raw descriptor coexistence
    {
        uint8_t cal05[kDualSenseCalib05Size]{};
        uint8_t pair09[kDualSensePairing09Size]{};
        uint8_t fw20[kDualSenseFirmware20Size]{};
        dualsense_default_calibration_05(cal05);
        dualsense_default_pairing_09(pair09, 2);
        dualsense_default_firmware_20(fw20);

        std::vector<uint8_t> blob;
        append_gamepad_feature_tlv(blob, 0x05, cal05, sizeof(cal05));
        append_gamepad_feature_tlv(blob, 0x09, pair09, sizeof(pair09));
        append_gamepad_feature_tlv(blob, 0x20, fw20, sizeof(fw20));
        assert(is_gamepad_feature_bundle(blob));

        std::unordered_map<uint8_t, std::vector<uint8_t>> parsed;
        assert(parse_gamepad_feature_bundle(blob, parsed));
        assert(parsed.size() == 3);
        assert(parsed[0x05].size() == sizeof(cal05));
        assert(std::memcmp(parsed[0x05].data(), cal05, sizeof(cal05)) == 0);
        assert(parsed[0x09].size() == sizeof(pair09));
        assert(std::memcmp(parsed[0x09].data(), pair09, sizeof(pair09)) == 0);
        assert(parsed[0x20].size() == sizeof(fw20));
        assert(std::memcmp(parsed[0x20].data(), fw20, sizeof(fw20)) == 0);

        // Raw DualSense HID descriptor must NOT be misclassified as an RGF1 bundle
        std::vector<uint8_t> raw_desc(
            kDualSenseUsbHidReportDesc,
            kDualSenseUsbHidReportDesc + sizeof(kDualSenseUsbHidReportDesc));
        assert(!is_gamepad_feature_bundle(raw_desc));
        std::cout << "[PASS] RGF1 feature report TLV bundle round-trip & descriptor isolation\n";
    }

    // 2. DS4 USB 0x01 input & 0x05 output translation helpers
    {
        GamepadState st{};
        st.slot = 1;
        st.seq = 12;
        st.buttons = GP_BTN_CROSS | GP_BTN_SQUARE | GP_BTN_R1 | GP_BTN_DPAD_LEFT | GP_BTN_TOUCHPAD;
        st.lx = -32768;
        st.ly = 32767;
        st.rx = 0;
        st.ry = 0;
        st.lt = 0x8000;
        st.rt = 0xFFFF;

        uint8_t usb64[kDs4UsbInputSize]{};
        build_ds4_usb_input_from_state(st, usb64);
        assert(usb64[0] == 0x01);
        assert(usb64[1] == 0x00 && usb64[2] == 0xFF && usb64[3] == 0x80);
        assert(usb64[8] == 0x80 && usb64[9] == 0xFF);

        GamepadState parsed{};
        assert(parse_ds4_usb_input_to_state(usb64, parsed));
        assert(parsed.buttons == st.buttons);
        assert(parsed.lx == -32768 && parsed.ly == 32767 && parsed.rx == 0);
        assert(parsed.rt == 0xFFFF);

        uint8_t ds4_out[kDs4UsbOutputSize]{};
        ds4_out[0] = 0x05;
        ds4_out[1] = 0x03; // rumble + lightbar
        ds4_out[4] = 0x40; // right (high)
        ds4_out[5] = 0xC0; // left (low)
        ds4_out[6] = 0x10;
        ds4_out[7] = 0x20;
        ds4_out[8] = 0xFF;
        GamepadFeedback fb{};
        assert(parse_ds4_usb_output_to_feedback(2, ds4_out, sizeof(ds4_out), fb));
        assert(fb.slot == 2);
        assert((fb.flags & (GP_FB_RUMBLE | GP_FB_LIGHTBAR)) == (GP_FB_RUMBLE | GP_FB_LIGHTBAR));
        assert(fb.low_freq_rumble == 0xC0C0u && fb.high_freq_rumble == 0x4040u);
        assert(fb.led_r == 0x10 && fb.led_g == 0x20 && fb.led_b == 0xFF);
        std::cout << "[PASS] DualShock 4 USB 0x01/0x05 state & feedback parsing\n";

        // DualSense UHID_OUTPUT 63B -> 48B normalization (trailing-zero strip)
        uint8_t ds_out63[63]{};
        ds_out63[0] = 0x02;
        ds_out63[1] = kDsOutFlag0CompatibleVibration | kDsOutFlag0HapticsSelect | kDsOutFlag0RightTrigger;
        ds_out63[2] = kDsOutFlag1Lightbar;
        ds_out63[45] = 244;
        ds_out63[46] = 90;
        ds_out63[47] = 60;
        assert(normalize_dualsense_uhid_output_size(false, ds_out63, 63) == kDualSenseUsbOutputSize);
        assert(normalize_dualsense_uhid_output_size(false, ds_out63, 48) == kDualSenseUsbOutputSize);
        assert(normalize_dualsense_uhid_output_size(true, ds_out63, 63) == 63);
        ds_out63[55] = 0x01; // non-zero trailing payload must NOT be truncated
        assert(normalize_dualsense_uhid_output_size(false, ds_out63, 63) == 63);
        std::cout << "[PASS] DualSense UHID 0x02 63B -> 48B trailing-zero normalization\n";
    }

    // 3. hidraw sysfs uevent & pactl DualSense sink parsers
    {
        std::string uev =
            "DRIVER=playstation\n"
            "HID_ID=0005:0000054C:00000CE6\n"
            "HID_NAME=DualSense Wireless Controller\n"
            "HID_PHYS=aa:bb:cc:dd:ee:ff\n"
            "HID_UNIQ=11:22:33:44:55:66\n";
        uint32_t bus = 0;
        uint16_t vid = 0, pid = 0;
        std::string name, phys, uniq;
        assert(LinuxGamepadClient::parse_hidraw_uevent(uev, bus, vid, pid, name, phys, uniq));
        assert(bus == 5 && vid == 0x054Cu && pid == 0x0CE6u);
        assert(name == "DualSense Wireless Controller");
        assert(phys == "aa:bb:cc:dd:ee:ff" && uniq == "11:22:33:44:55:66");

        std::string sinks =
            "54\talsa_output.pci-0000_15_00.6.analog-stereo\tPipeWire\ts32le 2ch 48000Hz\tRUNNING\n"
            "3051\tragudesk_ds_slot0\tPipeWire\tfloat32le 4ch 48000Hz\tSUSPENDED\n"
            "3099\talsa_output.usb-Sony_Interactive_Entertainment_DualSense_Wireless_Controller-00.analog-surround-40\tPipeWire\ts16le 4ch 48000Hz\tIDLE\n";
        std::string found = LinuxGamepadClient::find_dualsense_audio_sink_from_pactl(sinks);
        assert(found == "alsa_output.usb-Sony_Interactive_Entertainment_DualSense_Wireless_Controller-00.analog-surround-40");

        std::string only_virtual =
            "54\talsa_output.pci-0000_15_00.6.analog-stereo\tPipeWire\ts32le 2ch 48000Hz\tRUNNING\n"
            "3051\tragudesk_ds_slot0\tPipeWire\tfloat32le 4ch 48000Hz\tSUSPENDED\n";
        assert(LinuxGamepadClient::find_dualsense_audio_sink_from_pactl(only_virtual).empty());
        std::cout << "[PASS] hidraw uevent & physical DualSense 4ch audio sink detection\n";
    }

    // 4. LinuxGamepadHost live lifecycle: Xbox 360 uinput, DualSense UHID / fallback + 4ch PipeWire sink cleanup
    {
        LinuxGamepadHost host;
        std::mutex log_mu;
        std::vector<std::string> logs;
        host.set_log_callback([&](const std::string& m) {
            std::lock_guard<std::mutex> lk(log_mu);
            logs.push_back(m);
        });

        bool has_uinput = (::access("/dev/uinput", R_OK | W_OK) == 0);
        bool has_uhid = (::access("/dev/uhid", R_OK | W_OK) == 0);

        // Slot 0: Xbox 360 via /dev/uinput
        GamepadInfo xbox{};
        xbox.slot = 0;
        xbox.type = GamepadType::XBOX360;
        xbox.transport = GamepadTransport::ABSTRACT;
        xbox.vendor_id = kXboxVendorId;
        xbox.product_id = kXbox360ProductId;
        xbox.capabilities = GP_CAP_RUMBLE;
        xbox.name = "Xbox 360 Controller";
        host.on_gamepad_connect(xbox);
        if (has_uinput) {
            assert(host.is_slot_connected(0));
            assert(host.slot_backend(0) == LinuxGamepadHost::SlotBackend::UinputXbox360);
            GamepadState st{};
            st.slot = 0;
            st.buttons = GP_BTN_A | GP_BTN_START;
            st.lx = 16000;
            st.rt = 32768;
            host.on_gamepad_state(st);
        }
        host.on_gamepad_disconnect(0);
        assert(!host.is_slot_connected(0));

        // Slot 1: DualSense (native UHID if /dev/uhid accessible, else graceful uinput fallback) + 4ch haptics
        GamepadInfo ds{};
        ds.slot = 1;
        ds.type = GamepadType::DUALSENSE;
        ds.transport = GamepadTransport::RAW_HID_USB;
        ds.vendor_id = kSonyVendorId;
        ds.product_id = kDualSenseProductId;
        ds.capabilities = default_gamepad_caps(ds.type, ds.transport);
        ds.name = "DualSense Wireless Controller";
        uint8_t cal05[kDualSenseCalib05Size]{};
        uint8_t pair09[kDualSensePairing09Size]{};
        uint8_t fw20[kDualSenseFirmware20Size]{};
        dualsense_default_calibration_05(cal05);
        dualsense_default_pairing_09(pair09, 1);
        dualsense_default_firmware_20(fw20);
        append_gamepad_feature_tlv(ds.hid_report_desc, 0x05, cal05, sizeof(cal05));
        append_gamepad_feature_tlv(ds.hid_report_desc, 0x09, pair09, sizeof(pair09));
        append_gamepad_feature_tlv(ds.hid_report_desc, 0x20, fw20, sizeof(fw20));

        host.on_gamepad_connect(ds);
        if (has_uhid) {
            assert(host.is_slot_connected(1));
            assert(host.slot_backend(1) == LinuxGamepadHost::SlotBackend::UhidDualSense);
        } else if (has_uinput) {
            assert(host.is_slot_connected(1));
            assert(host.slot_backend(1) == LinuxGamepadHost::SlotBackend::UinputXbox360);
            bool saw_setup_hint = false;
            {
                std::lock_guard<std::mutex> lk(log_mu);
                for (const auto& l : logs) {
                    if (l.find("setup_wayland_uinput.sh") != std::string::npos) {
                        saw_setup_hint = true;
                        break;
                    }
                }
            }
            assert(saw_setup_hint);
        }

        // Send both raw 64B USB report and abstract GamepadState on slot 1
        uint8_t usb64[kDualSenseUsbInputSize]{};
        GamepadState ds_st{};
        ds_st.slot = 1;
        ds_st.buttons = GP_BTN_CROSS | GP_BTN_R1;
        ds_st.lx = -12000;
        build_dualsense_usb_input_from_state(ds_st, usb64);
        host.on_gamepad_raw_hid_in(1, usb64, sizeof(usb64));
        host.on_gamepad_state(ds_st);

        bool created_sink = host.has_haptic_audio_sink(1);
        std::atomic<int> haptic_blocks{0};
        std::atomic<int> haptic_peak{0};
        host.set_haptic_audio_callback([&](uint8_t slot, const int16_t* pcm4, size_t frames) {
            if (slot == 1 && frames == 480 && pcm4) {
                int peak = 0;
                for (size_t i = 0; i < frames * 4; ++i) {
                    int a = pcm4[i] < 0 ? -static_cast<int>(pcm4[i]) : static_cast<int>(pcm4[i]);
                    if (a > peak) peak = a;
                }
                if (peak > haptic_peak.load()) haptic_peak.store(peak);
                haptic_blocks.fetch_add(1);
            }
        });

        if (created_sink) {
            std::string sinks_now = capture_pactl_sinks();
            assert(sinks_now.find("ragudesk_ds_slot1") != std::string::npos);

            // Verify silence skipping (no non-silent audio played -> 0 haptic callbacks)
            std::this_thread::sleep_for(std::chrono::milliseconds(60));
            assert(haptic_blocks.load() == 0);

            // Inject real 4ch 48kHz haptic tone into virtual DualSense sink and verify capture fires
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
            int pa_err = 0;
            pa_simple* pb = pa_simple_new(nullptr, "RaguDeskTest", PA_STREAM_PLAYBACK,
                                          "ragudesk_ds_slot1", "Test 4ch Haptics",
                                          &ss, &cmap, nullptr, &pa_err);
            if (pb) {
                std::vector<int16_t> tone(480 * 4);
                for (size_t i = 0; i < 480; ++i) {
                    double t = static_cast<double>(i) / 48000.0;
                    tone[i * 4 + 0] = static_cast<int16_t>(8000.0 * std::sin(2.0 * 3.14159265 * 440.0 * t));
                    tone[i * 4 + 1] = static_cast<int16_t>(8000.0 * std::sin(2.0 * 3.14159265 * 660.0 * t));
                    tone[i * 4 + 2] = static_cast<int16_t>(16000.0 * std::sin(2.0 * 3.14159265 * 120.0 * t));
                    tone[i * 4 + 3] = static_cast<int16_t>(16000.0 * std::sin(2.0 * 3.14159265 * 85.0 * t));
                }
                for (int blk = 0; blk < 6; ++blk) {
                    pa_simple_write(pb, tone.data(), tone.size() * sizeof(int16_t), &pa_err);
                }
                pa_simple_drain(pb, &pa_err);
                pa_simple_free(pb);

                for (int w = 0; w < 50 && haptic_blocks.load() == 0; ++w) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                }
                assert(haptic_blocks.load() > 0);
                assert(haptic_peak.load() > 1000);
            }
        }

        // Verify clean non-hanging disconnect + PipeWire sink removal
        auto t0 = std::chrono::steady_clock::now();
        host.release_all();
        auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::steady_clock::now() - t0)
                              .count();
        assert(elapsed_ms < 3000);
        assert(!host.is_slot_connected(1));
        assert(!host.has_haptic_audio_sink(1));
        if (created_sink) {
            std::string sinks_after = capture_pactl_sinks();
            assert(sinks_after.find("ragudesk_ds_slot1") == std::string::npos);
        }
        std::cout << "[PASS] LinuxGamepadHost lifecycle (uhid=" << (has_uhid ? "yes" : "fallback-uinput")
                  << ", uinput=" << (has_uinput ? "yes" : "no")
                  << ", 4ch_sink=" << (created_sink ? "verified+captured+unloaded" : "skipped")
                  << ", haptic_blocks=" << haptic_blocks.load()
                  << ", peak=" << haptic_peak.load()
                  << ", teardown=" << elapsed_ms << "ms)\n";
    }

    // 5. LinuxGamepadClient start / haptic queue / stop lifecycle
    {
        LinuxGamepadClient client;
        client.on_log = [](const std::string&) {};
        assert(client.start());
        std::vector<int16_t> pcm(480 * 4, 1000);
        client.push_haptic_audio_4ch(0, pcm.data(), 480);
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        client.stop();
        std::cout << "[PASS] LinuxGamepadClient start/haptic-queue/stop lifecycle\n";
    }

    std::cout << "ALL LINUX GAMEPAD TESTS PASSED\n";
    return 0;
}
