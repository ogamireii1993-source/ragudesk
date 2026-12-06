#include "../core/audio_codec.hpp"
#include "../core/dualsense_hid.hpp"
#include "../core/gamepad_protocol.hpp"
#include "../core/host_engine.hpp"
#include "../core/usbip_tunnel.hpp"

#ifdef NDEBUG
#undef NDEBUG
#endif
#include <atomic>
#include <cassert>
#include <chrono>
#include <cmath>
#include <cstring>
#include <iostream>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

using namespace novadesk;

namespace {

constexpr double kPi = 3.14159265358979323846;

// Minimal HID report descriptor parser to verify structural integrity and report byte sizes
// (matching Linux kernel hid-core / hid-playstation expectations).
struct ParsedHidReportSizes {
    std::unordered_map<uint8_t, size_t> input_bits;
    std::unordered_map<uint8_t, size_t> output_bits;
    std::unordered_map<uint8_t, size_t> feature_bits;
    int collection_depth = 0;
};

ParsedHidReportSizes parse_hid_descriptor(const uint8_t* desc, size_t len) {
    ParsedHidReportSizes res;
    uint32_t report_size = 0;
    uint32_t report_count = 0;
    uint8_t report_id = 0;
    size_t i = 0;
    while (i < len) {
        uint8_t hdr = desc[i++];
        assert(hdr != 0xFE); // No long items expected
        uint8_t size_code = hdr & 0x03u;
        size_t data_len = (size_code == 3u) ? 4u : size_code;
        assert(i + data_len <= len);
        uint32_t val = 0;
        for (size_t b = 0; b < data_len; ++b) {
            val |= static_cast<uint32_t>(desc[i + b]) << (8u * b);
        }
        i += data_len;

        uint8_t type = (hdr >> 2) & 0x03u; // 0=Main, 1=Global, 2=Local
        uint8_t tag = (hdr >> 4) & 0x0Fu;

        if (type == 1) { // Global
            if (tag == 7) report_size = val;
            else if (tag == 9) report_count = val;
            else if (tag == 8) report_id = static_cast<uint8_t>(val & 0xFFu);
        } else if (type == 0) { // Main
            if (tag == 10) {
                ++res.collection_depth;
            } else if (tag == 12) {
                --res.collection_depth;
                assert(res.collection_depth >= 0);
            } else if (tag == 8) {
                res.input_bits[report_id] += static_cast<size_t>(report_size) * report_count;
            } else if (tag == 9) {
                res.output_bits[report_id] += static_cast<size_t>(report_size) * report_count;
            } else if (tag == 11) {
                res.feature_bits[report_id] += static_cast<size_t>(report_size) * report_count;
            }
        }
    }
    assert(res.collection_depth == 0);
    return res;
}

class MockGamepadHost : public IGamepadHost {
public:
    void set_feedback_callback(std::function<void(const GamepadFeedback&)> cb) override {
        std::lock_guard<std::mutex> lk(mu_);
        fb_cb_ = std::move(cb);
    }
    void set_raw_hid_out_callback(std::function<void(uint8_t, const uint8_t*, size_t)> cb) override {
        std::lock_guard<std::mutex> lk(mu_);
        hid_out_cb_ = std::move(cb);
    }
    void set_haptic_audio_callback(std::function<void(uint8_t, const int16_t*, size_t)> cb) override {
        std::lock_guard<std::mutex> lk(mu_);
        haptic_cb_ = std::move(cb);
    }
    void on_gamepad_connect(const GamepadInfo& info) override {
        std::lock_guard<std::mutex> lk(mu_);
        connected_info_ = info;
        connect_count_.fetch_add(1);
    }
    void on_gamepad_disconnect(uint8_t slot) override {
        last_disconnect_slot_.store(slot);
        disconnect_count_.fetch_add(1);
    }
    void on_gamepad_state(const GamepadState& state) override {
        std::lock_guard<std::mutex> lk(mu_);
        last_state_ = state;
        state_count_.fetch_add(1);
    }
    void on_gamepad_raw_hid_in(uint8_t slot, const uint8_t* report, size_t len) override {
        std::lock_guard<std::mutex> lk(mu_);
        last_raw_slot_ = slot;
        last_raw_report_.assign(report, report + len);
        raw_in_count_.fetch_add(1);
    }
    void release_all() override {
        release_count_.fetch_add(1);
    }

    void emit_feedback(const GamepadFeedback& fb) {
        std::function<void(const GamepadFeedback&)> cb;
        {
            std::lock_guard<std::mutex> lk(mu_);
            cb = fb_cb_;
        }
        if (cb) cb(fb);
    }
    void emit_raw_hid_out(uint8_t slot, const uint8_t* rep, size_t len) {
        std::function<void(uint8_t, const uint8_t*, size_t)> cb;
        {
            std::lock_guard<std::mutex> lk(mu_);
            cb = hid_out_cb_;
        }
        if (cb) cb(slot, rep, len);
    }
    void emit_haptic_audio(uint8_t slot, const int16_t* pcm, size_t frames) {
        std::function<void(uint8_t, const int16_t*, size_t)> cb;
        {
            std::lock_guard<std::mutex> lk(mu_);
            cb = haptic_cb_;
        }
        if (cb) cb(slot, pcm, frames);
    }

    std::mutex mu_;
    std::function<void(const GamepadFeedback&)> fb_cb_;
    std::function<void(uint8_t, const uint8_t*, size_t)> hid_out_cb_;
    std::function<void(uint8_t, const int16_t*, size_t)> haptic_cb_;
    GamepadInfo connected_info_{};
    GamepadState last_state_{};
    uint8_t last_raw_slot_ = 0xFF;
    std::vector<uint8_t> last_raw_report_;
    std::atomic<int> connect_count_{0};
    std::atomic<int> disconnect_count_{0};
    std::atomic<uint8_t> last_disconnect_slot_{0xFF};
    std::atomic<int> state_count_{0};
    std::atomic<int> raw_in_count_{0};
    std::atomic<int> release_count_{0};
};

} // namespace

int main() {
    // 1. Test 4-channel IMA-ADPCM codec (exact 976B for 480 frames, >25 dB SNR per channel)
    {
        ImaAdpcm4chEncoder enc;
        ImaAdpcm4chDecoder dec;
        constexpr size_t kFrames = 480; // 10ms @ 48kHz
        constexpr double kFreqs[4] = {440.0, 660.0, 120.0, 85.0}; // SpkL, SpkR, HapticL, HapticR
        constexpr double kAmps[4] = {16000.0, 14000.0, 22000.0, 18000.0};

        std::vector<int16_t> pcm(kFrames * 4);
        for (size_t i = 0; i < kFrames; ++i) {
            double t = static_cast<double>(i) / 48000.0;
            for (int c = 0; c < 4; ++c) {
                double phase = (c % 2 == 0) ? 0.0 : 0.7;
                pcm[i * 4 + static_cast<size_t>(c)] =
                    static_cast<int16_t>(kAmps[c] * std::sin(2.0 * kPi * kFreqs[c] * t + phase));
            }
        }

        auto encoded = enc.encode(pcm.data(), kFrames);
        assert(encoded.size() == 976); // 16-byte header + 2 * 480 bytes
        auto decoded = dec.decode(encoded.data(), encoded.size(), kFrames);
        assert(decoded.size() == kFrames * 4);

        double min_snr = 1e9;
        for (int c = 0; c < 4; ++c) {
            double sig = 0.0, err = 0.0;
            for (size_t i = 0; i < kFrames; ++i) {
                double s = pcm[i * 4 + static_cast<size_t>(c)];
                double e = s - decoded[i * 4 + static_cast<size_t>(c)];
                sig += s * s;
                err += e * e;
            }
            double snr_db = 10.0 * std::log10(sig / std::max(1.0, err));
            assert(snr_db > 25.0);
            min_snr = std::min(min_snr, snr_db);
        }

        // Verify self-contained decode after reset (simulating dropped prior UDP packet)
        auto encoded2 = enc.encode(pcm.data(), kFrames);
        assert(encoded2.size() == 976);
        dec.reset();
        auto decoded2 = dec.decode(encoded2.data(), encoded2.size(), 0);
        assert(decoded2.size() == kFrames * 4);

        std::cout << "[PASS] 4ch IMA-ADPCM codec: 480 frames -> 976B, min channel SNR="
                  << min_snr << " dB\n";
    }

    // 2. Test Sony PlayStation CRC-32 (IEEE 802.3 poly 0xEDB88320 + seed byte)
    {
        // Standard IEEE 802.3 check value: CRC32("123456789") == 0xCBF43926
        const uint8_t rest[8] = {'2', '3', '4', '5', '6', '7', '8', '9'};
        uint32_t check = ps_crc32('1', rest, sizeof(rest));
        assert(check == 0xCBF43926u);

        // Distinct seeds produce distinct CRCs
        const uint8_t sample[8] = {0x31, 0x02, 0x03, 0x10, 0x20, 0x30, 0x40, 0x50};
        uint32_t c_in = ps_crc32(kPsCrcSeedBtInput, sample, sizeof(sample));
        uint32_t c_out = ps_crc32(kPsCrcSeedBtOutput, sample, sizeof(sample));
        uint32_t c_feat = ps_crc32(kPsCrcSeedBtFeature, sample, sizeof(sample));
        assert(c_in != c_out && c_out != c_feat && c_in != c_feat);
        std::cout << "[PASS] Sony PlayStation ps_crc32 (IEEE 802.3 vector 0xCBF43926 verified)\n";
    }

    // 3. Test Authentic DualSense (273B) & DualShock 4 USB HID Report Descriptors
    {
        static_assert(sizeof(kDualSenseUsbHidReportDesc) == 273);
        auto ds = parse_hid_descriptor(kDualSenseUsbHidReportDesc, sizeof(kDualSenseUsbHidReportDesc));
        // Report bytes = 1 (Report ID) + bits / 8
        assert(1 + ds.input_bits[0x01] / 8 == 64);
        assert(1 + ds.output_bits[0x02] / 8 == 48);
        assert(1 + ds.feature_bits[0x05] / 8 == 41);
        assert(1 + ds.feature_bits[0x08] / 8 == 48);
        assert(1 + ds.feature_bits[0x09] / 8 == 20);
        assert(1 + ds.feature_bits[0x20] / 8 == 64);
        assert(1 + ds.feature_bits[0x22] / 8 == 64);
        assert(1 + ds.feature_bits[0x80] / 8 == 64);
        assert(1 + ds.feature_bits[0x81] / 8 == 64);
        assert(1 + ds.feature_bits[0x82] / 8 == 10);
        assert(1 + ds.feature_bits[0x83] / 8 == 64);
        assert(1 + ds.feature_bits[0xF0] / 8 == 64);
        assert(1 + ds.feature_bits[0xF1] / 8 == 64);
        assert(1 + ds.feature_bits[0xF2] / 8 == 16);

        auto ds4 = parse_hid_descriptor(kDualShock4UsbHidReportDesc, sizeof(kDualShock4UsbHidReportDesc));
        assert(1 + ds4.input_bits[0x01] / 8 == 64);
        assert(1 + ds4.output_bits[0x05] / 8 == 32);
        assert(1 + ds4.feature_bits[0x02] / 8 == 37);
        assert(1 + ds4.feature_bits[0x12] / 8 == 16);
        assert(1 + ds4.feature_bits[0xA3] / 8 == 49);
        std::cout << "[PASS] DualSense (273B) & DualShock 4 USB HID Report Descriptors parsed & verified\n";
    }

    // 4. Test DualSense BT 0x31 <-> USB 0x01/0x02 & basic 10B BT 0x01 fallback + CRC
    {
        // BT 0x31 Input -> USB 0x01 Input
        uint8_t bt_in[78]{};
        bt_in[0] = 0x31;
        bt_in[1] = 0x50;
        for (size_t i = 2; i < 65; ++i) {
            bt_in[i] = static_cast<uint8_t>((i * 7 + 13) & 0xFFu);
        }
        uint32_t in_crc = ps_crc32(kPsCrcSeedBtInput, bt_in, 74);
        detail::put_le32(bt_in + 74, in_crc);
        assert(ps_verify_bt_crc32(kPsCrcSeedBtInput, bt_in, sizeof(bt_in)));

        uint8_t usb_in[64]{};
        assert(dualsense_bt_input_to_usb(bt_in, sizeof(bt_in), usb_in, true));
        assert(usb_in[0] == 0x01);
        assert(std::memcmp(usb_in + 1, bt_in + 2, 63) == 0);

        // Corrupt CRC must fail when verify_crc == true
        bt_in[75] ^= 0xFFu;
        assert(!dualsense_bt_input_to_usb(bt_in, sizeof(bt_in), usb_in, true));

        // Basic 10-byte BT 0x01 fallback
        uint8_t bt_basic[10] = {0x01, 0x11, 0x22, 0x33, 0x44, 0x28, 0x31, 0x07, 0xAA, 0xBB};
        uint8_t usb_basic[64]{};
        assert(dualsense_bt_input_to_usb(bt_basic, sizeof(bt_basic), usb_basic));
        assert(usb_basic[0] == 0x01);
        assert(usb_basic[1] == 0x11 && usb_basic[2] == 0x22 &&
               usb_basic[3] == 0x33 && usb_basic[4] == 0x44);
        assert(usb_basic[5] == 0xAA && usb_basic[6] == 0xBB);
        assert(usb_basic[8] == 0x28 && usb_basic[9] == 0x31 && usb_basic[10] == 0x07);
        assert((usb_basic[33] & 0x80u) != 0 && (usb_basic[37] & 0x80u) != 0);

        // USB 0x02 Output -> BT 0x31 Output -> USB 0x02 Output round-trip + CRC
        uint8_t usb_out[48]{};
        usb_out[0] = 0x02;
        usb_out[1] = kDsOutFlag0CompatibleVibration | kDsOutFlag0HapticsSelect |
                     kDsOutFlag0RightTrigger | kDsOutFlag0LeftTrigger;
        usb_out[2] = kDsOutFlag1Lightbar | kDsOutFlag1PlayerIndicator | kDsOutFlag1MicMuteLed;
        usb_out[3] = 0xC0; // motor_right
        usb_out[4] = 0x80; // motor_left
        usb_out[9] = 0x01; // mute LED solid
        for (int i = 0; i < 11; ++i) {
            usb_out[11 + i] = static_cast<uint8_t>(0x21 + i); // right trigger effect
            usb_out[22 + i] = static_cast<uint8_t>(0x26 + i); // left trigger effect
        }
        usb_out[44] = 0x04; // center player LED
        usb_out[45] = 0xFF; // R
        usb_out[46] = 0x40; // G
        usb_out[47] = 0x20; // B

        uint8_t bt_out[78]{};
        assert(dualsense_usb_output_to_bt(usb_out, sizeof(usb_out), 0x0B, bt_out));
        assert(bt_out[0] == 0x31);
        assert(bt_out[1] == 0xB0); // (0x0B << 4), low nibble 0
        assert(bt_out[2] == kDsBtOutputTag); // 0x10 (DS_OUTPUT_TAG)
        assert(std::memcmp(bt_out + 3, usb_out + 1, 47) == 0);
        for (size_t i = 50; i < 74; ++i) {
            assert(bt_out[i] == 0); // 24 zero reserved bytes
        }
        assert(ps_verify_bt_crc32(kPsCrcSeedBtOutput, bt_out, sizeof(bt_out)));

        uint8_t usb_out_rt[48]{};
        assert(dualsense_bt_output_to_usb(bt_out, sizeof(bt_out), usb_out_rt, true));
        assert(std::memcmp(usb_out_rt, usb_out, 48) == 0);

        // Also test tag-framing when low nibble is 0x02 AND bt[2] == 0x10 (reads common at bt[3..49])
        uint8_t bt_tag[78]{};
        bt_tag[0] = 0x31;
        bt_tag[1] = 0x32;
        bt_tag[2] = kDsBtOutputTag;
        std::memcpy(bt_tag + 3, usb_out + 1, 47);
        detail::put_le32(bt_tag + 74, ps_crc32(kPsCrcSeedBtOutput, bt_tag, 74));
        uint8_t usb_tag_rt[48]{};
        assert(dualsense_bt_output_to_usb(bt_tag, sizeof(bt_tag), usb_tag_rt, true));
        assert(std::memcmp(usb_tag_rt, usb_out, 48) == 0);

        // Also test legacy flag-framing fallback ((bt[1] & 0x0F) == 0x02 && bt[2] != 0x10 -> bt[2..48])
        uint8_t bt_legacy[78]{};
        bt_legacy[0] = 0x31;
        bt_legacy[1] = 0x32;
        std::memcpy(bt_legacy + 2, usb_out + 1, 47); // usb_out[1] == 0x0F != 0x10
        detail::put_le32(bt_legacy + 74, ps_crc32(kPsCrcSeedBtOutput, bt_legacy, 74));
        uint8_t usb_legacy_rt[48]{};
        assert(dualsense_bt_output_to_usb(bt_legacy, sizeof(bt_legacy), usb_legacy_rt, true));
        assert(std::memcmp(usb_legacy_rt, usb_out, 48) == 0);

        std::cout << "[PASS] DualSense BT 0x31 <-> USB 0x01/0x02 round-trip, 10B fallback & 0xA2 CRC\n";
    }

    // 5. Test DualShock 4 BT 0x11 <-> USB 0x01/0x05 + CRC
    {
        uint8_t bt_in[78]{};
        bt_in[0] = 0x11;
        bt_in[1] = 0xC0;
        bt_in[2] = 0x00;
        for (size_t i = 3; i < 63; ++i) {
            bt_in[i] = static_cast<uint8_t>((i * 5 + 3) & 0xFFu);
        }
        detail::put_le32(bt_in + 74, ps_crc32(kPsCrcSeedBtInput, bt_in, 74));

        uint8_t usb_in[64]{};
        assert(ds4_bt_input_to_usb(bt_in, sizeof(bt_in), usb_in, true));
        assert(usb_in[0] == 0x01);
        assert(std::memcmp(usb_in + 1, bt_in + 3, 60) == 0);

        uint8_t usb_out[32]{};
        usb_out[0] = 0x05;
        usb_out[1] = 0x07; // rumble + lightbar + blink
        usb_out[4] = 0x99; // motor_right
        usb_out[5] = 0xDD; // motor_left
        usb_out[6] = 0x10; // R
        usb_out[7] = 0x80; // G
        usb_out[8] = 0xFF; // B

        uint8_t bt_out[78]{};
        assert(ds4_usb_output_to_bt(usb_out, sizeof(usb_out), bt_out));
        assert(bt_out[0] == 0x11 && bt_out[1] == 0xC0);
        assert(std::memcmp(bt_out + 3, usb_out + 1, 31) == 0);
        assert(ps_verify_bt_crc32(kPsCrcSeedBtOutput, bt_out, sizeof(bt_out)));

        uint8_t usb_out_rt[32]{};
        assert(ds4_bt_output_to_usb(bt_out, sizeof(bt_out), usb_out_rt, true));
        assert(std::memcmp(usb_out_rt, usb_out, 32) == 0);

        std::cout << "[PASS] DualShock 4 BT 0x11 <-> USB 0x01/0x05 round-trip & 0xA2 CRC\n";
    }

    // 6. Test Default Calibration, Pairing/MAC, Firmware Feature Reports (non-zero denominators!)
    {
        uint8_t ds_cal[41]{};
        dualsense_default_calibration_05(ds_cal);
        assert(ds_cal[0] == 0x05);
        assert(ps_verify_bt_crc32(kPsCrcSeedBtFeature, ds_cal, sizeof(ds_cal)));
        int16_t speed_2x = static_cast<int16_t>(detail::get_le16s(ds_cal + 19) + detail::get_le16s(ds_cal + 21));
        assert(speed_2x > 0);
        for (int axis = 0; axis < 3; ++axis) {
            int16_t bias = detail::get_le16s(ds_cal + 1 + axis * 2);
            int16_t plus = detail::get_le16s(ds_cal + 7 + axis * 4);
            int16_t minus = detail::get_le16s(ds_cal + 9 + axis * 4);
            int32_t denom = (plus - bias) + (bias - minus);
            assert(denom > 0);
        }
        for (int axis = 0; axis < 3; ++axis) {
            int16_t plus = detail::get_le16s(ds_cal + 23 + axis * 4);
            int16_t minus = detail::get_le16s(ds_cal + 25 + axis * 4);
            assert(plus - minus > 0);
        }

        uint8_t ds_pair0[20]{}, ds_pair1[20]{};
        dualsense_default_pairing_09(ds_pair0, 0);
        dualsense_default_pairing_09(ds_pair1, 1);
        assert(ds_pair0[0] == 0x09 && ds_pair1[0] == 0x09);
        assert(ds_pair0[1] != ds_pair1[1]); // distinct MAC per slot
        assert(ps_verify_bt_crc32(kPsCrcSeedBtFeature, ds_pair0, sizeof(ds_pair0)));

        uint8_t ds_fw[64]{};
        dualsense_default_firmware_20(ds_fw);
        assert(ds_fw[0] == 0x20);
        assert(detail::get_le32(ds_fw + 24) != 0);
        assert(detail::get_le32(ds_fw + 28) != 0);
        assert(detail::get_le16(ds_fw + 44) >= 0x0200u);
        assert(ps_verify_bt_crc32(kPsCrcSeedBtFeature, ds_fw, sizeof(ds_fw)));

        uint8_t ds4_cal[37]{};
        ds4_default_calibration_02(ds4_cal);
        assert(ds4_cal[0] == 0x02);
        assert(detail::get_le16s(ds4_cal + 19) + detail::get_le16s(ds4_cal + 21) > 0);
        assert(detail::get_le16s(ds4_cal + 23) - detail::get_le16s(ds4_cal + 25) > 0);

        uint8_t ds4_mac[16]{};
        ds4_default_mac_12(ds4_mac, 2);
        assert(ds4_mac[0] == 0x12 && ds4_mac[6] == 0x02);

        uint8_t ds4_fw[49]{};
        ds4_default_firmware_a3(ds4_fw);
        assert(ds4_fw[0] == 0xA3);
        assert(detail::get_le16(ds4_fw + 35) != 0 && detail::get_le16(ds4_fw + 41) != 0);

        std::cout << "[PASS] DualSense (0x05/0x09/0x20) & DS4 (0x02/0x12/0xA3) feature reports verified\n";
    }

    // 7. Test Abstract GamepadState <-> DualSense USB 0x01 & Feedback <-> USB 0x02 synthesis
    {
        GamepadState st;
        st.slot = 0;
        st.flags = GP_STATE_HAS_IMU | GP_STATE_HAS_TOUCH;
        st.seq = 42;
        st.buttons = GP_BTN_CROSS | GP_BTN_TRIANGLE | GP_BTN_R1 | GP_BTN_DPAD_UP |
                     GP_BTN_DPAD_RIGHT | GP_BTN_TOUCHPAD | GP_BTN_MUTE;
        st.lx = -32768;
        st.ly = 0;
        st.rx = 32767;
        st.ry = -16384;
        st.lt = 0x8000;
        st.rt = 0xFFFF;
        st.battery_level = 80;
        st.battery_charging = 1;
        st.gyro_x = 1.5f;
        st.gyro_y = -0.5f;
        st.gyro_z = 0.25f;
        st.accel_x = 0.0f;
        st.accel_y = 9.80665f;
        st.accel_z = -4.903325f;
        st.sensor_timestamp_us = 100000;
        st.touch[0] = GamepadTouchPoint{1, 17, 1234, 567};
        st.touch[1] = GamepadTouchPoint{0, 0, 0, 0};

        uint8_t usb64[64]{};
        build_dualsense_usb_input_from_state(st, usb64);
        assert(usb64[0] == 0x01);
        assert(usb64[1] == 0x00 && usb64[2] == 0x80 && usb64[3] == 0xFF);
        assert(usb64[5] == 0x80 && usb64[6] == 0xFF);
        assert((usb64[8] & 0x0Fu) == 1); // NE hat
        assert((usb64[10] & 0x06u) == 0x06u); // Touchpad + Mute

        GamepadState parsed;
        assert(parse_dualsense_usb_input_to_state(usb64, parsed));
        assert(parsed.buttons == st.buttons);
        assert(parsed.lx == -32768 && parsed.ly == 0 && parsed.rx == 32767);
        assert(parsed.touch[0].active == 1 && parsed.touch[0].id == 17 &&
               parsed.touch[0].x == 1234 && parsed.touch[0].y == 567);
        assert(parsed.touch[1].active == 0);
        assert(std::abs(parsed.gyro_x - st.gyro_x) < 0.01f);
        assert(std::abs(parsed.accel_y - st.accel_y) < 0.02f);
        assert(parsed.battery_level == 80 && parsed.battery_charging == 1);

        GamepadFeedback fb;
        fb.slot = 1;
        fb.flags = GP_FB_RUMBLE | GP_FB_LIGHTBAR | GP_FB_PLAYER_LEDS |
                   GP_FB_MUTE_LED | GP_FB_ADAPTIVE_LEFT | GP_FB_ADAPTIVE_RIGHT;
        fb.low_freq_rumble = 0xAA00;
        fb.high_freq_rumble = 0x5500;
        fb.led_r = 0xFF;
        fb.led_g = 0x10;
        fb.led_b = 0x80;
        fb.player_leds = 0x04;
        fb.mute_led = 2;
        fb.left_trigger_effect = {0x02, 0x90, 0xA0, 0xFF, 0, 0, 0, 0, 0, 0, 0};
        fb.right_trigger_effect = {0x06, 0x30, 0x40, 0x50, 0, 0, 0, 0, 0, 0, 0};

        uint8_t usb48[48]{};
        build_dualsense_usb_output_from_feedback(fb, usb48);
        GamepadFeedback fb_parsed;
        assert(parse_dualsense_usb_output_to_feedback(1, usb48, sizeof(usb48), fb_parsed));
        assert(fb_parsed.flags == fb.flags);
        assert(fb_parsed.led_r == 0xFF && fb_parsed.led_g == 0x10 && fb_parsed.led_b == 0x80);
        assert(fb_parsed.player_leds == 0x04 && fb_parsed.mute_led == 2);
        assert(fb_parsed.left_trigger_effect == fb.left_trigger_effect);
        assert(fb_parsed.right_trigger_effect == fb.right_trigger_effect);

        std::cout << "[PASS] Abstract GamepadState/Feedback <-> DualSense USB 0x01/0x02 synthesis\n";
    }

    // 8. Test GamepadInfo / GamepadState / GamepadFeedback / HID-out / Haptic-audio wire round-trips
    {
        GamepadInfo info;
        info.slot = 2;
        info.type = GamepadType::DUALSENSE;
        info.transport = GamepadTransport::RAW_HID_USB;
        info.vendor_id = kSonyVendorId;
        info.product_id = kDualSenseProductId;
        info.version = 0x0111;
        info.capabilities = default_gamepad_caps(info.type, info.transport);
        info.name = "DualSense Wireless Controller";
        info.hid_report_desc.assign(kDualSenseUsbHidReportDesc,
                                    kDualSenseUsbHidReportDesc + sizeof(kDualSenseUsbHidReportDesc));

        auto info_bytes = serialize_gamepad_info(info);
        GamepadInfo info_out;
        assert(parse_gamepad_info(info_bytes.data(), info_bytes.size(), info_out));
        assert(info_out.slot == info.slot && info_out.type == info.type &&
               info_out.transport == info.transport && info_out.vendor_id == info.vendor_id &&
               info_out.product_id == info.product_id && info_out.version == info.version &&
               info_out.capabilities == info.capabilities && info_out.name == info.name &&
               info_out.hid_report_desc == info.hid_report_desc);

        GamepadState gs;
        gs.slot = 1;
        gs.flags = GP_STATE_HAS_IMU | GP_STATE_HAS_TOUCH | GP_STATE_HAS_RAW_HID;
        gs.seq = 987654;
        gs.buttons = GP_BTN_A | GP_BTN_RB | GP_BTN_MUTE;
        gs.lx = -12345;
        gs.ly = 23456;
        gs.rx = 5432;
        gs.ry = -6789;
        gs.lt = 40000;
        gs.rt = 65000;
        gs.battery_level = 75;
        gs.battery_charging = 1;
        gs.gyro_x = 0.12f;
        gs.gyro_y = -0.34f;
        gs.gyro_z = 0.56f;
        gs.accel_x = 1.1f;
        gs.accel_y = 9.8f;
        gs.accel_z = -0.2f;
        gs.sensor_timestamp_us = 12345678;
        gs.touch[0] = {1, 5, 960, 540};
        gs.touch[1] = {1, 6, 1500, 200};
        gs.raw_hid_report.assign(64, 0x5A);
        gs.raw_hid_report[0] = 0x01;

        auto gs_bytes = serialize_gamepad_state(gs);
        GamepadState gs_out;
        assert(parse_gamepad_state(gs_bytes.data(), gs_bytes.size(), gs_out));
        assert(gs_out.slot == gs.slot && gs_out.flags == gs.flags && gs_out.seq == gs.seq);
        assert(gs_out.buttons == gs.buttons && gs_out.lx == gs.lx && gs_out.ly == gs.ly &&
               gs_out.rx == gs.rx && gs_out.ry == gs.ry && gs_out.lt == gs.lt && gs_out.rt == gs.rt);
        assert(gs_out.touch[0].x == 960 && gs_out.touch[1].y == 200);
        assert(gs_out.raw_hid_report == gs.raw_hid_report);

        GamepadFeedback fb;
        fb.slot = 3;
        fb.flags = GP_FB_RUMBLE | GP_FB_TRIGGER_RUMBLE | GP_FB_LIGHTBAR |
                   GP_FB_PLAYER_LEDS | GP_FB_MUTE_LED | GP_FB_ADAPTIVE_LEFT | GP_FB_ADAPTIVE_RIGHT;
        fb.low_freq_rumble = 50000;
        fb.high_freq_rumble = 25000;
        fb.duration_ms = 250;
        fb.left_trigger_rumble = 10000;
        fb.right_trigger_rumble = 20000;
        fb.led_r = 12;
        fb.led_g = 34;
        fb.led_b = 56;
        fb.player_leds = 0x1F;
        fb.mute_led = 1;
        fb.left_trigger_effect = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
        fb.right_trigger_effect = {11, 10, 9, 8, 7, 6, 5, 4, 3, 2, 1};

        auto fb_bytes = serialize_gamepad_feedback(fb);
        GamepadFeedback fb_out;
        assert(parse_gamepad_feedback(fb_bytes.data(), fb_bytes.size(), fb_out));
        assert(fb_out.slot == fb.slot && fb_out.flags == fb.flags &&
               fb_out.low_freq_rumble == fb.low_freq_rumble &&
               fb_out.high_freq_rumble == fb.high_freq_rumble &&
               fb_out.duration_ms == fb.duration_ms &&
               fb_out.left_trigger_rumble == fb.left_trigger_rumble &&
               fb_out.right_trigger_rumble == fb.right_trigger_rumble &&
               fb_out.led_r == fb.led_r && fb_out.led_g == fb.led_g && fb_out.led_b == fb.led_b &&
               fb_out.player_leds == fb.player_leds && fb_out.mute_led == fb.mute_led &&
               fb_out.left_trigger_effect == fb.left_trigger_effect &&
               fb_out.right_trigger_effect == fb.right_trigger_effect);

        std::cout << "[PASS] GamepadInfo / GamepadState / GamepadFeedback serialization round-trips\n";
    }

    // 9. Test UsbIpTunnelBridge multiplexed loopback proxy over in-memory encrypted framing
    {
        // Local mock "usbipd" echo server on an ephemeral port
        UsbIpTunnelBridge server_bridge;
        UsbIpTunnelBridge client_bridge;

        TcpListener mock_usbipd;
        uint16_t usbipd_port = 0;
        for (uint16_t p = 49152; p < 49252; ++p) {
            if (mock_usbipd.listen_on(p, "127.0.0.1")) {
                usbipd_port = p;
                break;
            }
        }
        assert(usbipd_port != 0);

        std::atomic<bool> echo_stop{false};
        std::thread echo_thread([&]() {
            while (!echo_stop.load()) {
                TcpSocket s = mock_usbipd.accept_one(50);
                if (!s.valid()) continue;
                uint8_t b[256];
                if (s.recv_all(b, 16, 1000)) {
                    for (int i = 0; i < 16; ++i) b[i] ^= 0x55u;
                    s.send_all(b, 16);
                }
            }
        });

        // Wire client_bridge <-> server_bridge via thread-safe message callbacks
        std::mutex pipe_mu;
        client_bridge.set_sender([&](TcpMsgType t, const std::vector<uint8_t>& p) {
            std::lock_guard<std::mutex> lk(pipe_mu);
            if (t == TcpMsgType::USBIP_TUNNEL_OPEN) server_bridge.on_tunnel_open(p.data(), p.size());
            else if (t == TcpMsgType::USBIP_TUNNEL_DATA) server_bridge.on_tunnel_data(p.data(), p.size());
            else if (t == TcpMsgType::USBIP_TUNNEL_CLOSE) server_bridge.on_tunnel_close(p.data(), p.size());
            return true;
        });
        server_bridge.set_sender([&](TcpMsgType t, const std::vector<uint8_t>& p) {
            std::lock_guard<std::mutex> lk(pipe_mu);
            if (t == TcpMsgType::USBIP_TUNNEL_OPEN) client_bridge.on_tunnel_open(p.data(), p.size());
            else if (t == TcpMsgType::USBIP_TUNNEL_DATA) client_bridge.on_tunnel_data(p.data(), p.size());
            else if (t == TcpMsgType::USBIP_TUNNEL_CLOSE) client_bridge.on_tunnel_close(p.data(), p.size());
            return true;
        });
        server_bridge.set_forward_target("127.0.0.1", usbipd_port);

        assert(client_bridge.start_local_listener(0, usbipd_port, "127.0.0.1"));
        uint16_t proxy_port = client_bridge.local_listen_port();
        assert(proxy_port != 0);

        TcpSocket app = TcpSocket::connect_to("127.0.0.1", proxy_port, 2000);
        assert(app.valid());
        uint8_t req[16];
        for (int i = 0; i < 16; ++i) req[i] = static_cast<uint8_t>(i + 1);
        assert(app.send_all(req, sizeof(req)));
        uint8_t resp[16]{};
        assert(app.recv_all(resp, sizeof(resp), 2000));
        for (int i = 0; i < 16; ++i) {
            assert(resp[i] == static_cast<uint8_t>((i + 1) ^ 0x55u));
        }

        app.close();
        client_bridge.stop_all();
        server_bridge.stop_all();
        echo_stop.store(true);
        mock_usbipd.close();
        echo_thread.join();
        std::cout << "[PASS] UsbIpTunnelBridge multiplexed TCP tunnel loopback\n";
    }

    // 10. Test HostEngine::set_gamepad_host() end-to-end E2EE TCP + UDP session wiring
    {
        auto mock = std::make_unique<MockGamepadHost>();
        MockGamepadHost* mock_ptr = mock.get();

        HostEngine host(nullptr, nullptr, nullptr, nullptr, nullptr);
        host.set_gamepad_host(std::move(mock));

        HostOptions opts;
        opts.tcp_port = 49310;
        opts.udp_port = 49311;
        opts.pin = "246810";
        opts.enable_audio = false;
        opts.encrypt = true;
        // Find free port pair if needed
        bool started = false;
        for (uint16_t base = 49310; base < 49360; base += 2) {
            opts.tcp_port = base;
            opts.udp_port = static_cast<uint16_t>(base + 1);
            if (host.start(opts)) {
                started = true;
                break;
            }
        }
        assert(started);

        TcpSocket cli_tcp = TcpSocket::connect_to("127.0.0.1", opts.tcp_port, 2000);
        assert(cli_tcp.valid());

        StreamConfig scfg{};
        scfg.audio_enabled = 0;
        SessionCipher cli_cipher;
        HandshakeResult hs = perform_client_handshake(cli_tcp, opts.pin, scfg, "TestClient", cli_cipher, true);
        assert(hs.ok);

        SecureTcpChannel cli_ch;
        cli_ch.attach(std::move(cli_tcp), cli_cipher, true);
        SessionCipher cli_udp_tx = cli_cipher;
        SessionCipher cli_udp_rx = cli_cipher;

        UdpSocket cli_udp;
        assert(cli_udp.bind_any(0));
        Endpoint host_ep = UdpSocket::resolve("127.0.0.1", hs.udp_port);
        assert(host_ep.valid);

        // Bind UDP media endpoint
        {
            uint8_t bind_msg[1] = {static_cast<uint8_t>(UdpMsgType::UDP_BIND)};
            auto pkt = build_udp_packet(hs.session_id, 1, cli_udp_tx, true, bind_msg, sizeof(bind_msg));
            assert(cli_udp.send_to(pkt.data(), pkt.size(), host_ep));
        }

        // Send GAMEPAD_CONNECT over encrypted TCP
        {
            GamepadInfo gi;
            gi.slot = 0;
            gi.type = GamepadType::DUALSENSE;
            gi.transport = GamepadTransport::RAW_HID_USB;
            gi.vendor_id = kSonyVendorId;
            gi.product_id = kDualSenseProductId;
            gi.capabilities = default_gamepad_caps(gi.type, gi.transport);
            gi.name = "DualSense Test";
            assert(cli_ch.send_msg(TcpMsgType::GAMEPAD_CONNECT, serialize_gamepad_info(gi)));
        }

        // Wait for host to dispatch connect
        for (int t = 0; t < 100 && mock_ptr->connect_count_.load() == 0; ++t) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        assert(mock_ptr->connect_count_.load() == 1);
        assert(mock_ptr->connected_info_.type == GamepadType::DUALSENSE);

        // Send abstract UDP_GAMEPAD_STATE
        {
            GamepadState gs;
            gs.slot = 0;
            gs.seq = 7;
            gs.buttons = GP_BTN_CROSS | GP_BTN_R1;
            gs.lx = 12000;
            ByteWriter w(64);
            w.write_u8(static_cast<uint8_t>(UdpMsgType::UDP_GAMEPAD_STATE));
            serialize_gamepad_state(gs, w);
            auto pkt = build_udp_packet(hs.session_id, 2, cli_udp_tx, true, w.data().data(), w.data().size());
            assert(cli_udp.send_to(pkt.data(), pkt.size(), host_ep));
        }

        // Send raw HID UDP_GAMEPAD_STATE
        {
            GamepadState gs;
            gs.slot = 0;
            gs.flags = GP_STATE_HAS_RAW_HID;
            gs.seq = 8;
            gs.raw_hid_report.assign(64, 0x00);
            gs.raw_hid_report[0] = 0x01;
            gs.raw_hid_report[1] = 0x80;
            gs.raw_hid_report[8] = 0x28;
            ByteWriter w(128);
            w.write_u8(static_cast<uint8_t>(UdpMsgType::UDP_GAMEPAD_STATE));
            serialize_gamepad_state(gs, w);
            auto pkt = build_udp_packet(hs.session_id, 3, cli_udp_tx, true, w.data().data(), w.data().size());
            assert(cli_udp.send_to(pkt.data(), pkt.size(), host_ep));
        }

        for (int t = 0; t < 100 && (mock_ptr->state_count_.load() == 0 || mock_ptr->raw_in_count_.load() == 0); ++t) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        assert(mock_ptr->state_count_.load() == 1);
        assert(mock_ptr->last_state_.buttons == (GP_BTN_CROSS | GP_BTN_R1));
        assert(mock_ptr->raw_in_count_.load() == 1);
        assert(mock_ptr->last_raw_report_.size() == 64 && mock_ptr->last_raw_report_[8] == 0x28);

        // Emit Host -> Client GAMEPAD_FEEDBACK over encrypted TCP
        {
            GamepadFeedback fb;
            fb.slot = 0;
            fb.flags = GP_FB_RUMBLE | GP_FB_LIGHTBAR;
            fb.low_freq_rumble = 40000;
            fb.high_freq_rumble = 20000;
            fb.led_r = 0x20;
            fb.led_g = 0x80;
            fb.led_b = 0xFF;
            mock_ptr->emit_feedback(fb);

            TcpMsgType mtype{};
            std::vector<uint8_t> mpayload;
            uint8_t mflags = 0;
            bool got_fb = false;
            for (int tries = 0; tries < 10 && !got_fb; ++tries) {
                assert(cli_ch.recv_msg(mtype, mpayload, mflags, 2000));
                if (mtype == TcpMsgType::GAMEPAD_FEEDBACK) {
                    GamepadFeedback rx_fb;
                    assert(parse_gamepad_feedback(mpayload.data(), mpayload.size(), rx_fb));
                    assert(rx_fb.low_freq_rumble == 40000 && rx_fb.led_b == 0xFF);
                    got_fb = true;
                }
            }
            assert(got_fb);
        }

        // Emit Host -> Client UDP_GAMEPAD_HID_OUT & UDP_HAPTIC_AUDIO (480 frames 4ch -> 976B)
        {
            uint8_t raw_out[48]{};
            raw_out[0] = 0x02;
            raw_out[1] = 0x03;
            raw_out[3] = 0xCC;
            mock_ptr->emit_raw_hid_out(0, raw_out, sizeof(raw_out));

            std::vector<int16_t> haptic_pcm(480 * 4, 12000);
            mock_ptr->emit_haptic_audio(0, haptic_pcm.data(), 480);

            bool got_hid_out = false;
            bool got_haptic = false;
            uint8_t rbuf[2048];
            Endpoint src;
            for (int tries = 0; tries < 20 && (!got_hid_out || !got_haptic); ++tries) {
                int n = cli_udp.recv_from(rbuf, sizeof(rbuf), src, 200);
                if (n <= 0) continue;
                std::vector<uint8_t> dec_payload;
                if (!parse_udp_packet(rbuf, static_cast<size_t>(n), hs.session_id,
                                      cli_udp_rx, true, dec_payload)) {
                    continue;
                }
                ByteReader ur(dec_payload);
                auto utype = static_cast<UdpMsgType>(ur.read_u8());
                if (utype == UdpMsgType::UDP_GAMEPAD_HID_OUT) {
                    uint8_t slot = 0xFF;
                    uint32_t seq = 0;
                    std::vector<uint8_t> rep;
                    assert(parse_gamepad_hid_out(ur, slot, seq, rep));
                    assert(slot == 0 && rep.size() == 48 && rep[3] == 0xCC);
                    got_hid_out = true;
                } else if (utype == UdpMsgType::UDP_HAPTIC_AUDIO) {
                    HapticAudioHeader hhdr;
                    const uint8_t* hdata = nullptr;
                    size_t hlen = 0;
                    assert(parse_haptic_audio_packet(ur, hhdr, hdata, hlen));
                    assert(hhdr.slot == 0 && hhdr.codec == AudioCodec::IMA_ADPCM &&
                           hhdr.channels == 4 && hhdr.frames == 480 && hlen == 976);
                    ImaAdpcm4chDecoder hdec;
                    auto hpcm = hdec.decode(hdata, hlen, hhdr.frames);
                    assert(hpcm.size() == 480 * 4);
                    got_haptic = true;
                }
            }
            assert(got_hid_out && got_haptic);
        }

        // Send GAMEPAD_DISCONNECT and close session -> release_all() must fire
        {
            ByteWriter dw(4);
            dw.write_u8(0);
            assert(cli_ch.send_msg(TcpMsgType::GAMEPAD_DISCONNECT, dw.data()));
            for (int t = 0; t < 100 && mock_ptr->disconnect_count_.load() == 0; ++t) {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            assert(mock_ptr->disconnect_count_.load() == 1);
            assert(mock_ptr->last_disconnect_slot_.load() == 0);
        }

        cli_ch.close();
        host.stop();
        assert(mock_ptr->release_count_.load() >= 1);
        std::cout << "[PASS] HostEngine E2EE gamepad/raw-HID/haptic-4ch/disconnect/release_all wiring\n";
    }

    std::cout << "ALL GAMEPAD TESTS PASSED\n";
    return 0;
}
