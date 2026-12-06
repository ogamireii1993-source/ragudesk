#pragma once

#include "protocol.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace novadesk {

inline constexpr uint8_t kMaxGamepads = 4;

// Well-known USB Vendor / Product IDs
inline constexpr uint16_t kSonyVendorId = 0x054C;
inline constexpr uint16_t kDualSenseProductId = 0x0CE6;
inline constexpr uint16_t kDualSenseEdgeProductId = 0x0DF2;
inline constexpr uint16_t kDualShock4V1ProductId = 0x05C4;
inline constexpr uint16_t kDualShock4V2ProductId = 0x09CC;
inline constexpr uint16_t kXboxVendorId = 0x045E;
inline constexpr uint16_t kXbox360ProductId = 0x028E;
inline constexpr uint16_t kXboxOneProductId = 0x02EA;

// Maximum raw HID descriptor / report sizes accepted over the wire
inline constexpr size_t kMaxGamepadHidDescSize = 4096;
inline constexpr size_t kMaxGamepadRawReportSize = 512;

enum class GamepadType : uint8_t {
    GENERIC = 0,
    XBOX360 = 1,
    XBOX_ONE = 2,
    DUALSHOCK4 = 3,
    DUALSENSE = 4,
    DUALSENSE_EDGE = 5,
};

enum class GamepadTransport : uint8_t {
    ABSTRACT = 0,
    RAW_HID_USB = 1,
    RAW_HID_BT = 2,
};

enum GamepadCaps : uint16_t {
    GP_CAP_NONE = 0,
    GP_CAP_RUMBLE = 1 << 0,
    GP_CAP_TRIGGER_RUMBLE = 1 << 1,
    GP_CAP_ADAPTIVE_TRIGGERS = 1 << 2,
    GP_CAP_HAPTIC_AUDIO_4CH = 1 << 3,
    GP_CAP_IMU = 1 << 4,
    GP_CAP_TOUCHPAD = 1 << 5,
    GP_CAP_LIGHTBAR = 1 << 6,
    GP_CAP_PLAYER_LEDS = 1 << 7,
    GP_CAP_RAW_HID = 1 << 8,
};

// Standard 32-bit button bitmask covering Xbox, DualShock 4, and DualSense
enum GamepadButton : uint32_t {
    GP_BTN_A = 1u << 0,          // South (Xbox A / PS Cross)
    GP_BTN_B = 1u << 1,          // East  (Xbox B / PS Circle)
    GP_BTN_X = 1u << 2,          // West  (Xbox X / PS Square)
    GP_BTN_Y = 1u << 3,          // North (Xbox Y / PS Triangle)
    GP_BTN_LB = 1u << 4,         // Left shoulder / L1
    GP_BTN_RB = 1u << 5,         // Right shoulder / R1
    GP_BTN_BACK = 1u << 6,       // Back / View / Share / Create
    GP_BTN_START = 1u << 7,      // Start / Menu / Options
    GP_BTN_GUIDE = 1u << 8,      // Xbox Guide / PS Button
    GP_BTN_LS = 1u << 9,         // Left stick click / L3
    GP_BTN_RS = 1u << 10,        // Right stick click / R3
    GP_BTN_DPAD_UP = 1u << 11,
    GP_BTN_DPAD_DOWN = 1u << 12,
    GP_BTN_DPAD_LEFT = 1u << 13,
    GP_BTN_DPAD_RIGHT = 1u << 14,
    GP_BTN_TOUCHPAD = 1u << 15,  // DualShock 4 / DualSense Touchpad click
    GP_BTN_MUTE = 1u << 16,      // DualSense Mic Mute button

    // PlayStation naming aliases
    GP_BTN_CROSS = GP_BTN_A,
    GP_BTN_CIRCLE = GP_BTN_B,
    GP_BTN_SQUARE = GP_BTN_X,
    GP_BTN_TRIANGLE = GP_BTN_Y,
    GP_BTN_L1 = GP_BTN_LB,
    GP_BTN_R1 = GP_BTN_RB,
    GP_BTN_CREATE = GP_BTN_BACK,
    GP_BTN_OPTIONS = GP_BTN_START,
    GP_BTN_PS = GP_BTN_GUIDE,
    GP_BTN_L3 = GP_BTN_LS,
    GP_BTN_R3 = GP_BTN_RS,
};

enum GamepadStateFlags : uint8_t {
    GP_STATE_NONE = 0,
    GP_STATE_HAS_IMU = 1 << 0,
    GP_STATE_HAS_TOUCH = 1 << 1,
    GP_STATE_HAS_RAW_HID = 1 << 2,
};

enum GamepadFeedbackFlags : uint16_t {
    GP_FB_NONE = 0,
    GP_FB_RUMBLE = 1 << 0,
    GP_FB_TRIGGER_RUMBLE = 1 << 1,
    GP_FB_LIGHTBAR = 1 << 2,
    GP_FB_PLAYER_LEDS = 1 << 3,
    GP_FB_MUTE_LED = 1 << 4,
    GP_FB_ADAPTIVE_LEFT = 1 << 5,
    GP_FB_ADAPTIVE_RIGHT = 1 << 6,
};

struct GamepadTouchPoint {
    uint8_t active = 0;  // 1 if finger is in contact
    uint8_t id = 0;      // 7-bit tracking id (0..127)
    uint16_t x = 0;      // 0..1919 (DualSense / DS4 width)
    uint16_t y = 0;      // 0..1079 (DualSense) / 0..941 (DS4)
};

struct GamepadInfo {
    uint8_t slot = 0;  // 0..kMaxGamepads-1
    GamepadType type = GamepadType::GENERIC;
    GamepadTransport transport = GamepadTransport::ABSTRACT;
    uint16_t vendor_id = 0;
    uint16_t product_id = 0;
    uint16_t version = 0x0100;
    uint16_t capabilities = GP_CAP_NONE;
    std::string name;
    std::vector<uint8_t> hid_report_desc;  // Optional raw HID report descriptor override
};

struct GamepadState {
    uint8_t slot = 0;
    uint8_t flags = GP_STATE_NONE;
    uint32_t seq = 0;
    uint32_t buttons = 0;  // GamepadButton bitmask
    int16_t lx = 0;        // -32768 (left) .. +32767 (right)
    int16_t ly = 0;        // -32768 (up)   .. +32767 (down)
    int16_t rx = 0;        // -32768 (left) .. +32767 (right)
    int16_t ry = 0;        // -32768 (up)   .. +32767 (down)
    uint16_t lt = 0;       // 0 .. 65535
    uint16_t rt = 0;       // 0 .. 65535
    uint8_t battery_level = 100;     // 0..100, or 0xFF = unknown/wired
    uint8_t battery_charging = 0;    // 0 = discharging, 1 = charging, 2 = full

    // 6-axis IMU (valid when flags & GP_STATE_HAS_IMU)
    float gyro_x = 0.0f;   // rad/s (pitch)
    float gyro_y = 0.0f;   // rad/s (yaw)
    float gyro_z = 0.0f;   // rad/s (roll)
    float accel_x = 0.0f;  // m/s^2
    float accel_y = 0.0f;  // m/s^2
    float accel_z = 0.0f;  // m/s^2
    uint32_t sensor_timestamp_us = 0;

    // Capacitive multi-touch (valid when flags & GP_STATE_HAS_TOUCH)
    GamepadTouchPoint touch[2]{};

    // Optional raw HID input report (valid when flags & GP_STATE_HAS_RAW_HID)
    std::vector<uint8_t> raw_hid_report;
};

struct GamepadFeedback {
    uint8_t slot = 0;
    uint16_t flags = GP_FB_NONE;
    uint16_t low_freq_rumble = 0;       // 0..65535 (heavy / left motor)
    uint16_t high_freq_rumble = 0;      // 0..65535 (light / right motor)
    uint32_t duration_ms = 0;           // 0 = continuous until updated
    uint16_t left_trigger_rumble = 0;   // 0..65535 (Xbox One impulse trigger)
    uint16_t right_trigger_rumble = 0;  // 0..65535
    uint8_t led_r = 0;
    uint8_t led_g = 0;
    uint8_t led_b = 0;
    uint8_t player_leds = 0;            // DualSense 5-bit player indicator mask
    uint8_t mute_led = 0;               // 0=off, 1=solid, 2=pulse
    // Native 11-byte Sony DualSense adaptive trigger effect parameters
    // (mode byte + 10 parameter bytes, matching USB Output Report 0x02 layout)
    std::array<uint8_t, 11> left_trigger_effect{};
    std::array<uint8_t, 11> right_trigger_effect{};
};

struct HapticAudioHeader {
    uint8_t slot = 0;
    uint32_t seq = 0;
    AudioCodec codec = AudioCodec::IMA_ADPCM;
    uint8_t channels = 4;  // ch0=SpkL, ch1=SpkR, ch2=HapticL, ch3=HapticR
    uint16_t frames = 480; // 10ms @ 48kHz
    uint64_t timestamp_us = 0;
};

inline GamepadType classify_gamepad_type(uint16_t vid, uint16_t pid) {
    if (vid == kSonyVendorId) {
        if (pid == kDualSenseProductId) return GamepadType::DUALSENSE;
        if (pid == kDualSenseEdgeProductId) return GamepadType::DUALSENSE_EDGE;
        if (pid == kDualShock4V1ProductId || pid == kDualShock4V2ProductId) {
            return GamepadType::DUALSHOCK4;
        }
    }
    if (vid == kXboxVendorId) {
        if (pid == kXbox360ProductId) return GamepadType::XBOX360;
        return GamepadType::XBOX_ONE;
    }
    return GamepadType::GENERIC;
}

inline uint16_t default_gamepad_caps(GamepadType type, GamepadTransport transport) {
    uint16_t caps = GP_CAP_RUMBLE;
    switch (type) {
        case GamepadType::DUALSENSE:
        case GamepadType::DUALSENSE_EDGE:
            caps |= GP_CAP_ADAPTIVE_TRIGGERS | GP_CAP_IMU | GP_CAP_TOUCHPAD |
                    GP_CAP_LIGHTBAR | GP_CAP_PLAYER_LEDS;
            if (transport == GamepadTransport::RAW_HID_USB) {
                caps |= GP_CAP_HAPTIC_AUDIO_4CH;
            }
            break;
        case GamepadType::DUALSHOCK4:
            caps |= GP_CAP_IMU | GP_CAP_TOUCHPAD | GP_CAP_LIGHTBAR;
            break;
        case GamepadType::XBOX_ONE:
            caps |= GP_CAP_TRIGGER_RUMBLE;
            break;
        case GamepadType::XBOX360:
        case GamepadType::GENERIC:
            break;
    }
    if (transport != GamepadTransport::ABSTRACT) {
        caps |= GP_CAP_RAW_HID;
    }
    return caps;
}

// ============================================================================
// GamepadInfo serialization (TcpMsgType::GAMEPAD_CONNECT)
// ============================================================================
inline void serialize_gamepad_info(const GamepadInfo& info, ByteWriter& w) {
    w.write_u8(info.slot);
    w.write_u8(static_cast<uint8_t>(info.type));
    w.write_u8(static_cast<uint8_t>(info.transport));
    w.write_u16(info.vendor_id);
    w.write_u16(info.product_id);
    w.write_u16(info.version);
    w.write_u16(info.capabilities);
    w.write_str16(info.name);
    uint16_t desc_len = static_cast<uint16_t>(
        std::min<size_t>(info.hid_report_desc.size(), kMaxGamepadHidDescSize));
    w.write_u16(desc_len);
    if (desc_len > 0) {
        w.write_bytes(info.hid_report_desc.data(), desc_len);
    }
}

inline std::vector<uint8_t> serialize_gamepad_info(const GamepadInfo& info) {
    ByteWriter w(64 + info.name.size() + info.hid_report_desc.size());
    serialize_gamepad_info(info, w);
    return w.data();
}

inline bool parse_gamepad_info(ByteReader& r, GamepadInfo& out) {
    out = GamepadInfo{};
    out.slot = r.read_u8();
    out.type = static_cast<GamepadType>(r.read_u8());
    out.transport = static_cast<GamepadTransport>(r.read_u8());
    out.vendor_id = r.read_u16();
    out.product_id = r.read_u16();
    out.version = r.read_u16();
    out.capabilities = r.read_u16();
    out.name = r.read_str16();
    uint16_t desc_len = r.read_u16();
    if (!r.ok() || desc_len > kMaxGamepadHidDescSize || r.remaining() < desc_len) {
        return false;
    }
    out.hid_report_desc.resize(desc_len);
    if (desc_len > 0 && !r.read_bytes(out.hid_report_desc.data(), desc_len)) {
        return false;
    }
    return r.ok();
}

inline bool parse_gamepad_info(const uint8_t* data, size_t len, GamepadInfo& out) {
    ByteReader r(data, len);
    return parse_gamepad_info(r, out);
}

// ============================================================================
// GamepadState serialization (UdpMsgType::UDP_GAMEPAD_STATE body)
// ============================================================================
inline void serialize_gamepad_state(const GamepadState& st, ByteWriter& w) {
    uint8_t eff_flags = st.flags;
    if (!st.raw_hid_report.empty()) {
        eff_flags |= GP_STATE_HAS_RAW_HID;
    } else {
        eff_flags &= static_cast<uint8_t>(~GP_STATE_HAS_RAW_HID);
    }

    w.write_u8(st.slot);
    w.write_u8(eff_flags);
    w.write_u32(st.seq);
    w.write_u32(st.buttons);
    w.write_i16(st.lx);
    w.write_i16(st.ly);
    w.write_i16(st.rx);
    w.write_i16(st.ry);
    w.write_u16(st.lt);
    w.write_u16(st.rt);
    w.write_u8(st.battery_level);
    w.write_u8(st.battery_charging);

    if ((eff_flags & GP_STATE_HAS_IMU) != 0) {
        w.write_f32(st.gyro_x);
        w.write_f32(st.gyro_y);
        w.write_f32(st.gyro_z);
        w.write_f32(st.accel_x);
        w.write_f32(st.accel_y);
        w.write_f32(st.accel_z);
        w.write_u32(st.sensor_timestamp_us);
    }

    if ((eff_flags & GP_STATE_HAS_TOUCH) != 0) {
        for (int i = 0; i < 2; ++i) {
            w.write_u8(st.touch[i].active);
            w.write_u8(st.touch[i].id);
            w.write_u16(st.touch[i].x);
            w.write_u16(st.touch[i].y);
        }
    }

    if ((eff_flags & GP_STATE_HAS_RAW_HID) != 0) {
        uint16_t rlen = static_cast<uint16_t>(
            std::min<size_t>(st.raw_hid_report.size(), kMaxGamepadRawReportSize));
        w.write_u16(rlen);
        if (rlen > 0) {
            w.write_bytes(st.raw_hid_report.data(), rlen);
        }
    }
}

inline std::vector<uint8_t> serialize_gamepad_state(const GamepadState& st) {
    ByteWriter w(64 + st.raw_hid_report.size());
    serialize_gamepad_state(st, w);
    return w.data();
}

inline bool parse_gamepad_state(ByteReader& r, GamepadState& out) {
    out = GamepadState{};
    out.slot = r.read_u8();
    out.flags = r.read_u8();
    out.seq = r.read_u32();
    out.buttons = r.read_u32();
    out.lx = r.read_i16();
    out.ly = r.read_i16();
    out.rx = r.read_i16();
    out.ry = r.read_i16();
    out.lt = r.read_u16();
    out.rt = r.read_u16();
    out.battery_level = r.read_u8();
    out.battery_charging = r.read_u8();
    if (!r.ok()) return false;

    if ((out.flags & GP_STATE_HAS_IMU) != 0) {
        out.gyro_x = r.read_f32();
        out.gyro_y = r.read_f32();
        out.gyro_z = r.read_f32();
        out.accel_x = r.read_f32();
        out.accel_y = r.read_f32();
        out.accel_z = r.read_f32();
        out.sensor_timestamp_us = r.read_u32();
        if (!r.ok()) return false;
    }

    if ((out.flags & GP_STATE_HAS_TOUCH) != 0) {
        for (int i = 0; i < 2; ++i) {
            out.touch[i].active = r.read_u8();
            out.touch[i].id = r.read_u8();
            out.touch[i].x = r.read_u16();
            out.touch[i].y = r.read_u16();
        }
        if (!r.ok()) return false;
    }

    if ((out.flags & GP_STATE_HAS_RAW_HID) != 0) {
        uint16_t rlen = r.read_u16();
        if (!r.ok() || rlen > kMaxGamepadRawReportSize || r.remaining() < rlen) {
            return false;
        }
        out.raw_hid_report.resize(rlen);
        if (rlen > 0 && !r.read_bytes(out.raw_hid_report.data(), rlen)) {
            return false;
        }
    }
    return r.ok();
}

inline bool parse_gamepad_state(const uint8_t* data, size_t len, GamepadState& out) {
    ByteReader r(data, len);
    return parse_gamepad_state(r, out);
}

// ============================================================================
// GamepadFeedback serialization (TcpMsgType::GAMEPAD_FEEDBACK)
// ============================================================================
inline void serialize_gamepad_feedback(const GamepadFeedback& fb, ByteWriter& w) {
    w.write_u8(fb.slot);
    w.write_u16(fb.flags);
    w.write_u16(fb.low_freq_rumble);
    w.write_u16(fb.high_freq_rumble);
    w.write_u32(fb.duration_ms);
    w.write_u16(fb.left_trigger_rumble);
    w.write_u16(fb.right_trigger_rumble);
    w.write_u8(fb.led_r);
    w.write_u8(fb.led_g);
    w.write_u8(fb.led_b);
    w.write_u8(fb.player_leds);
    w.write_u8(fb.mute_led);
    if ((fb.flags & GP_FB_ADAPTIVE_LEFT) != 0) {
        w.write_bytes(fb.left_trigger_effect.data(), fb.left_trigger_effect.size());
    }
    if ((fb.flags & GP_FB_ADAPTIVE_RIGHT) != 0) {
        w.write_bytes(fb.right_trigger_effect.data(), fb.right_trigger_effect.size());
    }
}

inline std::vector<uint8_t> serialize_gamepad_feedback(const GamepadFeedback& fb) {
    ByteWriter w(48);
    serialize_gamepad_feedback(fb, w);
    return w.data();
}

inline bool parse_gamepad_feedback(ByteReader& r, GamepadFeedback& out) {
    out = GamepadFeedback{};
    out.slot = r.read_u8();
    out.flags = r.read_u16();
    out.low_freq_rumble = r.read_u16();
    out.high_freq_rumble = r.read_u16();
    out.duration_ms = r.read_u32();
    out.left_trigger_rumble = r.read_u16();
    out.right_trigger_rumble = r.read_u16();
    out.led_r = r.read_u8();
    out.led_g = r.read_u8();
    out.led_b = r.read_u8();
    out.player_leds = r.read_u8();
    out.mute_led = r.read_u8();
    if (!r.ok()) return false;

    if ((out.flags & GP_FB_ADAPTIVE_LEFT) != 0) {
        if (!r.read_bytes(out.left_trigger_effect.data(), out.left_trigger_effect.size())) {
            return false;
        }
    }
    if ((out.flags & GP_FB_ADAPTIVE_RIGHT) != 0) {
        if (!r.read_bytes(out.right_trigger_effect.data(), out.right_trigger_effect.size())) {
            return false;
        }
    }
    return r.ok();
}

inline bool parse_gamepad_feedback(const uint8_t* data, size_t len, GamepadFeedback& out) {
    ByteReader r(data, len);
    return parse_gamepad_feedback(r, out);
}

// ============================================================================
// UDP_GAMEPAD_HID_OUT & UDP_HAPTIC_AUDIO wire helpers
// ============================================================================
inline void serialize_gamepad_hid_out(uint8_t slot, uint32_t seq,
                                      const uint8_t* report, size_t len,
                                      ByteWriter& w) {
    uint16_t rlen = static_cast<uint16_t>(std::min<size_t>(len, kMaxGamepadRawReportSize));
    w.write_u8(static_cast<uint8_t>(UdpMsgType::UDP_GAMEPAD_HID_OUT));
    w.write_u8(slot);
    w.write_u32(seq);
    w.write_u16(rlen);
    if (rlen > 0 && report) {
        w.write_bytes(report, rlen);
    }
}

// Parses UDP_GAMEPAD_HID_OUT payload starting AFTER the leading UdpMsgType byte.
inline bool parse_gamepad_hid_out(ByteReader& r, uint8_t& out_slot, uint32_t& out_seq,
                                  std::vector<uint8_t>& out_report) {
    out_slot = r.read_u8();
    out_seq = r.read_u32();
    uint16_t rlen = r.read_u16();
    if (!r.ok() || rlen > kMaxGamepadRawReportSize || r.remaining() < rlen) {
        return false;
    }
    out_report.resize(rlen);
    if (rlen > 0 && !r.read_bytes(out_report.data(), rlen)) {
        return false;
    }
    return r.ok();
}

inline void serialize_haptic_audio_packet(const HapticAudioHeader& hdr,
                                          const uint8_t* encoded, size_t encoded_len,
                                          ByteWriter& w) {
    w.write_u8(static_cast<uint8_t>(UdpMsgType::UDP_HAPTIC_AUDIO));
    w.write_u8(hdr.slot);
    w.write_u32(hdr.seq);
    w.write_u8(static_cast<uint8_t>(hdr.codec));
    w.write_u8(hdr.channels);
    w.write_u16(hdr.frames);
    w.write_u64(hdr.timestamp_us);
    if (encoded && encoded_len > 0) {
        w.write_bytes(encoded, encoded_len);
    }
}

// Parses UDP_HAPTIC_AUDIO payload starting AFTER the leading UdpMsgType byte.
inline bool parse_haptic_audio_packet(ByteReader& r, HapticAudioHeader& out_hdr,
                                      const uint8_t*& out_data, size_t& out_len) {
    out_hdr = HapticAudioHeader{};
    out_hdr.slot = r.read_u8();
    out_hdr.seq = r.read_u32();
    out_hdr.codec = static_cast<AudioCodec>(r.read_u8());
    out_hdr.channels = r.read_u8();
    out_hdr.frames = r.read_u16();
    out_hdr.timestamp_us = r.read_u64();
    if (!r.ok()) return false;
    out_data = r.ptr();
    out_len = r.remaining();
    return true;
}

} // namespace novadesk
