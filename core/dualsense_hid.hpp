#pragma once

#include "gamepad_protocol.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>

namespace novadesk {

// Sony PlayStation Bluetooth HID CRC-32 header seed bytes (IEEE 802.3 poly 0xEDB88320)
inline constexpr uint8_t kPsCrcSeedBtInput = 0xA1;
inline constexpr uint8_t kPsCrcSeedBtOutput = 0xA2;
inline constexpr uint8_t kPsCrcSeedBtFeature = 0xA3;
// DualSense Bluetooth output report 0x31 tag byte (DS_OUTPUT_TAG in Linux hid-playstation.c)
inline constexpr uint8_t kDsBtOutputTag = 0x10;

// DualSense report lengths (matching Linux drivers/hid/hid-playstation.c)
inline constexpr size_t kDualSenseUsbInputSize = 64;
inline constexpr size_t kDualSenseBtInputSize = 78;
inline constexpr size_t kDualSenseBtBasicInputSize = 10;
inline constexpr size_t kDualSenseUsbOutputSize = 48;
inline constexpr size_t kDualSenseBtOutputSize = 78;
inline constexpr size_t kDualSenseCalib05Size = 41;
inline constexpr size_t kDualSensePairing09Size = 20;
inline constexpr size_t kDualSenseFirmware20Size = 64;

// DualShock 4 report lengths (matching Linux drivers/hid/hid-playstation.c)
inline constexpr size_t kDs4UsbInputSize = 64;
inline constexpr size_t kDs4BtInputSize = 78;
inline constexpr size_t kDs4BtBasicInputSize = 10;
inline constexpr size_t kDs4UsbOutputSize = 32;
inline constexpr size_t kDs4BtOutputSize = 78;
inline constexpr size_t kDs4Calib02Size = 37;
inline constexpr size_t kDs4Mac12Size = 16;
inline constexpr size_t kDs4FirmwareA3Size = 49;

// DualSense output report valid_flag0 / valid_flag1 / valid_flag2 bitmasks
inline constexpr uint8_t kDsOutFlag0CompatibleVibration = 1u << 0;
inline constexpr uint8_t kDsOutFlag0HapticsSelect = 1u << 1;
inline constexpr uint8_t kDsOutFlag0RightTrigger = 1u << 2;
inline constexpr uint8_t kDsOutFlag0LeftTrigger = 1u << 3;
inline constexpr uint8_t kDsOutFlag1MicMuteLed = 1u << 0;
inline constexpr uint8_t kDsOutFlag1PowerSave = 1u << 1;
inline constexpr uint8_t kDsOutFlag1Lightbar = 1u << 2;
inline constexpr uint8_t kDsOutFlag1ReleaseLeds = 1u << 3;
inline constexpr uint8_t kDsOutFlag1PlayerIndicator = 1u << 4;
inline constexpr uint8_t kDsOutFlag2LightbarSetup = 1u << 1;

// Authentic Sony DualSense USB HID Report Descriptor (054c:0ce6, exact 273 bytes).
// Matches Linux drivers/hid/hid-playstation.c:
//   Input   0x01 (64B)
//   Output  0x02 (48B)
//   Feature 0x05 (41B), 0x08 (48B), 0x09 (20B), 0x0A (27B), 0x20 (64B), 0x21 (5B),
//           0x22 (64B), 0x80 (64B), 0x81 (64B), 0x82 (10B), 0x83 (64B), 0x84 (64B),
//           0x85 (3B),  0xA0 (2B),  0xE0 (64B), 0xF0 (64B), 0xF1 (64B), 0xF2 (16B),
//           0xF4 (64B), 0xF5 (4B).
inline constexpr uint8_t kDualSenseUsbHidReportDesc[273] = {
    0x05, 0x01,       // Usage Page (Generic Desktop Ctrls)
    0x09, 0x05,       // Usage (Game Pad)
    0xA1, 0x01,       // Collection (Application)
    0x85, 0x01,       //   Report ID (1) - USB Input Report (64B total)
    0x09, 0x30,       //   Usage (X)
    0x09, 0x31,       //   Usage (Y)
    0x09, 0x32,       //   Usage (Z)
    0x09, 0x35,       //   Usage (Rz)
    0x09, 0x33,       //   Usage (Rx)
    0x09, 0x34,       //   Usage (Ry)
    0x15, 0x00,       //   Logical Minimum (0)
    0x26, 0xFF, 0x00, //   Logical Maximum (255)
    0x75, 0x08,       //   Report Size (8)
    0x95, 0x06,       //   Report Count (6)
    0x81, 0x02,       //   Input (Data,Var,Abs)
    0x06, 0x00, 0xFF, //   Usage Page (Vendor Defined 0xFF00)
    0x09, 0x20,       //   Usage (0x20)
    0x95, 0x01,       //   Report Count (1)
    0x81, 0x02,       //   Input (Data,Var,Abs)
    0x05, 0x01,       //   Usage Page (Generic Desktop Ctrls)
    0x09, 0x39,       //   Usage (Hat switch)
    0x15, 0x00,       //   Logical Minimum (0)
    0x25, 0x07,       //   Logical Maximum (7)
    0x35, 0x00,       //   Physical Minimum (0)
    0x46, 0x3B, 0x01, //   Physical Maximum (315)
    0x65, 0x14,       //   Unit (System: English Rotation, Length: Centimeter)
    0x75, 0x04,       //   Report Size (4)
    0x95, 0x01,       //   Report Count (1)
    0x81, 0x42,       //   Input (Data,Var,Abs,Null State)
    0x65, 0x00,       //   Unit (None)
    0x05, 0x09,       //   Usage Page (Button)
    0x19, 0x01,       //   Usage Minimum (0x01)
    0x29, 0x0F,       //   Usage Maximum (0x0F)
    0x15, 0x00,       //   Logical Minimum (0)
    0x25, 0x01,       //   Logical Maximum (1)
    0x75, 0x01,       //   Report Size (1)
    0x95, 0x0F,       //   Report Count (15)
    0x81, 0x02,       //   Input (Data,Var,Abs)
    0x06, 0x00, 0xFF, //   Usage Page (Vendor Defined 0xFF00)
    0x09, 0x21,       //   Usage (0x21)
    0x95, 0x0D,       //   Report Count (13)
    0x81, 0x02,       //   Input (Data,Var,Abs)
    0x06, 0x00, 0xFF, //   Usage Page (Vendor Defined 0xFF00)
    0x09, 0x22,       //   Usage (0x22)
    0x15, 0x00,       //   Logical Minimum (0)
    0x26, 0xFF, 0x00, //   Logical Maximum (255)
    0x75, 0x08,       //   Report Size (8)
    0x95, 0x34,       //   Report Count (52)
    0x81, 0x02,       //   Input (Data,Var,Abs)
    0x85, 0x02,       //   Report ID (2) - USB Output Report (48B total)
    0x09, 0x23,       //   Usage (0x23)
    0x95, 0x2F,       //   Report Count (47)
    0x91, 0x02,       //   Output (Data,Var,Abs)
    0x85, 0x05,       //   Report ID (5) - Feature: IMU Calibration (41B total)
    0x09, 0x33,       //   Usage (0x33)
    0x95, 0x28,       //   Report Count (40)
    0xB1, 0x02,       //   Feature (Data,Var,Abs)
    0x85, 0x08,       //   Report ID (8) - Feature (48B total)
    0x09, 0x34,       //   Usage (0x34)
    0x95, 0x2F,       //   Report Count (47)
    0xB1, 0x02,       //   Feature (Data,Var,Abs)
    0x85, 0x09,       //   Report ID (9) - Feature: Pairing/MAC Info (20B total)
    0x09, 0x24,       //   Usage (0x24)
    0x95, 0x13,       //   Report Count (19)
    0xB1, 0x02,       //   Feature (Data,Var,Abs)
    0x85, 0x0A,       //   Report ID (10) - Feature (27B total)
    0x09, 0x25,       //   Usage (0x25)
    0x95, 0x1A,       //   Report Count (26)
    0xB1, 0x02,       //   Feature (Data,Var,Abs)
    0x85, 0x20,       //   Report ID (32) - Feature: Firmware Info (64B total)
    0x09, 0x26,       //   Usage (0x26)
    0x95, 0x3F,       //   Report Count (63)
    0xB1, 0x02,       //   Feature (Data,Var,Abs)
    0x85, 0x21,       //   Report ID (33) - Feature (5B total)
    0x09, 0x27,       //   Usage (0x27)
    0x95, 0x04,       //   Report Count (4)
    0xB1, 0x02,       //   Feature (Data,Var,Abs)
    0x85, 0x22,       //   Report ID (34) - Feature (64B total)
    0x09, 0x40,       //   Usage (0x40)
    0x95, 0x3F,       //   Report Count (63)
    0xB1, 0x02,       //   Feature (Data,Var,Abs)
    0x85, 0x80,       //   Report ID (128) - Feature (64B total)
    0x09, 0x28,       //   Usage (0x28)
    0x95, 0x3F,       //   Report Count (63)
    0xB1, 0x02,       //   Feature (Data,Var,Abs)
    0x85, 0x81,       //   Report ID (129) - Feature (64B total)
    0x09, 0x29,       //   Usage (0x29)
    0x95, 0x3F,       //   Report Count (63)
    0xB1, 0x02,       //   Feature (Data,Var,Abs)
    0x85, 0x82,       //   Report ID (130) - Feature (10B total)
    0x09, 0x2A,       //   Usage (0x2A)
    0x95, 0x09,       //   Report Count (9)
    0xB1, 0x02,       //   Feature (Data,Var,Abs)
    0x85, 0x83,       //   Report ID (131) - Feature (64B total)
    0x09, 0x2B,       //   Usage (0x2B)
    0x95, 0x3F,       //   Report Count (63)
    0xB1, 0x02,       //   Feature (Data,Var,Abs)
    0x85, 0x84,       //   Report ID (132) - Feature (64B total)
    0x09, 0x2C,       //   Usage (0x2C)
    0x95, 0x3F,       //   Report Count (63)
    0xB1, 0x02,       //   Feature (Data,Var,Abs)
    0x85, 0x85,       //   Report ID (133) - Feature (3B total)
    0x09, 0x2D,       //   Usage (0x2D)
    0x95, 0x02,       //   Report Count (2)
    0xB1, 0x02,       //   Feature (Data,Var,Abs)
    0x85, 0xA0,       //   Report ID (160) - Feature (2B total)
    0x09, 0x2E,       //   Usage (0x2E)
    0x95, 0x01,       //   Report Count (1)
    0xB1, 0x02,       //   Feature (Data,Var,Abs)
    0x85, 0xE0,       //   Report ID (224) - Feature (64B total)
    0x09, 0x2F,       //   Usage (0x2F)
    0x95, 0x3F,       //   Report Count (63)
    0xB1, 0x02,       //   Feature (Data,Var,Abs)
    0x85, 0xF0,       //   Report ID (240) - Feature (64B total)
    0x09, 0x30,       //   Usage (0x30)
    0x95, 0x3F,       //   Report Count (63)
    0xB1, 0x02,       //   Feature (Data,Var,Abs)
    0x85, 0xF1,       //   Report ID (241) - Feature (64B total)
    0x09, 0x31,       //   Usage (0x31)
    0x95, 0x3F,       //   Report Count (63)
    0xB1, 0x02,       //   Feature (Data,Var,Abs)
    0x85, 0xF2,       //   Report ID (242) - Feature (16B total)
    0x09, 0x32,       //   Usage (0x32)
    0x95, 0x0F,       //   Report Count (15)
    0xB1, 0x02,       //   Feature (Data,Var,Abs)
    0x85, 0xF4,       //   Report ID (244) - Feature (64B total)
    0x09, 0x35,       //   Usage (0x35)
    0x95, 0x3F,       //   Report Count (63)
    0xB1, 0x02,       //   Feature (Data,Var,Abs)
    0x85, 0xF5,       //   Report ID (245) - Feature (4B total)
    0x09, 0x36,       //   Usage (0x36)
    0x95, 0x03,       //   Report Count (3)
    0xB1, 0x02,       //   Feature (Data,Var,Abs)
    0xC0,             // End Collection
};
static_assert(sizeof(kDualSenseUsbHidReportDesc) == 273,
              "DualSense USB HID report descriptor must be exactly 273 bytes");

// Authentic Sony DualShock 4 (CUH-ZCT2x, 054c:09cc) USB HID Report Descriptor.
// Matches Linux drivers/hid/hid-playstation.c:
//   Input   0x01 (64B)
//   Output  0x05 (32B)
//   Feature 0x02 (37B), 0x12 (16B), 0xA3 (49B), plus standard DS4 vendor features.
inline constexpr uint8_t kDualShock4UsbHidReportDesc[] = {
    0x05, 0x01,       // Usage Page (Generic Desktop Ctrls)
    0x09, 0x05,       // Usage (Game Pad)
    0xA1, 0x01,       // Collection (Application)
    0x85, 0x01,       //   Report ID (1) - USB Input Report (64B total)
    0x09, 0x30,       //   Usage (X)
    0x09, 0x31,       //   Usage (Y)
    0x09, 0x32,       //   Usage (Z)
    0x09, 0x35,       //   Usage (Rz)
    0x15, 0x00,       //   Logical Minimum (0)
    0x26, 0xFF, 0x00, //   Logical Maximum (255)
    0x75, 0x08,       //   Report Size (8)
    0x95, 0x04,       //   Report Count (4)
    0x81, 0x02,       //   Input (Data,Var,Abs)
    0x09, 0x39,       //   Usage (Hat switch)
    0x15, 0x00,       //   Logical Minimum (0)
    0x25, 0x07,       //   Logical Maximum (7)
    0x35, 0x00,       //   Physical Minimum (0)
    0x46, 0x3B, 0x01, //   Physical Maximum (315)
    0x65, 0x14,       //   Unit (System: English Rotation)
    0x75, 0x04,       //   Report Size (4)
    0x95, 0x01,       //   Report Count (1)
    0x81, 0x42,       //   Input (Data,Var,Abs,Null State)
    0x65, 0x00,       //   Unit (None)
    0x05, 0x09,       //   Usage Page (Button)
    0x19, 0x01,       //   Usage Minimum (0x01)
    0x29, 0x0E,       //   Usage Maximum (0x0E)
    0x15, 0x00,       //   Logical Minimum (0)
    0x25, 0x01,       //   Logical Maximum (1)
    0x75, 0x01,       //   Report Size (1)
    0x95, 0x0E,       //   Report Count (14)
    0x81, 0x02,       //   Input (Data,Var,Abs)
    0x06, 0x00, 0xFF, //   Usage Page (Vendor Defined 0xFF00)
    0x09, 0x20,       //   Usage (0x20)
    0x75, 0x06,       //   Report Size (6)
    0x95, 0x01,       //   Report Count (1)
    0x81, 0x02,       //   Input (Data,Var,Abs)
    0x05, 0x01,       //   Usage Page (Generic Desktop Ctrls)
    0x09, 0x33,       //   Usage (Rx) - L2 analog
    0x09, 0x34,       //   Usage (Ry) - R2 analog
    0x15, 0x00,       //   Logical Minimum (0)
    0x26, 0xFF, 0x00, //   Logical Maximum (255)
    0x75, 0x08,       //   Report Size (8)
    0x95, 0x02,       //   Report Count (2)
    0x81, 0x02,       //   Input (Data,Var,Abs)
    0x06, 0x00, 0xFF, //   Usage Page (Vendor Defined 0xFF00)
    0x09, 0x21,       //   Usage (0x21)
    0x95, 0x36,       //   Report Count (54) -> 1+4+3+2+54 = 64B
    0x81, 0x02,       //   Input (Data,Var,Abs)
    0x85, 0x05,       //   Report ID (5) - USB Output Report (32B total)
    0x09, 0x22,       //   Usage (0x22)
    0x95, 0x1F,       //   Report Count (31)
    0x91, 0x02,       //   Output (Data,Var,Abs)
    0x85, 0x02,       //   Report ID (2) - Feature: IMU Calibration (37B total)
    0x09, 0x23,       //   Usage (0x23)
    0x95, 0x24,       //   Report Count (36)
    0xB1, 0x02,       //   Feature (Data,Var,Abs)
    0x85, 0x04,       //   Report ID (4) - Feature (42B total)
    0x09, 0x24,       //   Usage (0x24)
    0x95, 0x29,       //   Report Count (41)
    0xB1, 0x02,       //   Feature (Data,Var,Abs)
    0x85, 0x12,       //   Report ID (18) - Feature: Pairing/MAC Info (16B total)
    0x09, 0x25,       //   Usage (0x25)
    0x95, 0x0F,       //   Report Count (15)
    0xB1, 0x02,       //   Feature (Data,Var,Abs)
    0x85, 0x13,       //   Report ID (19) - Feature (23B total)
    0x09, 0x26,       //   Usage (0x26)
    0x95, 0x16,       //   Report Count (22)
    0xB1, 0x02,       //   Feature (Data,Var,Abs)
    0x85, 0x14,       //   Report ID (20) - Feature (17B total)
    0x09, 0x27,       //   Usage (0x27)
    0x95, 0x10,       //   Report Count (16)
    0xB1, 0x02,       //   Feature (Data,Var,Abs)
    0x85, 0x15,       //   Report ID (21) - Feature (44B total)
    0x09, 0x28,       //   Usage (0x28)
    0x95, 0x2B,       //   Report Count (43)
    0xB1, 0x02,       //   Feature (Data,Var,Abs)
    0x85, 0xA3,       //   Report ID (163) - Feature: Firmware Info (49B total)
    0x09, 0x29,       //   Usage (0x29)
    0x95, 0x30,       //   Report Count (48)
    0xB1, 0x02,       //   Feature (Data,Var,Abs)
    0x85, 0xF0,       //   Report ID (240) - Feature (64B total)
    0x09, 0x30,       //   Usage (0x30)
    0x95, 0x3F,       //   Report Count (63)
    0xB1, 0x02,       //   Feature (Data,Var,Abs)
    0x85, 0xF1,       //   Report ID (241) - Feature (64B total)
    0x09, 0x31,       //   Usage (0x31)
    0x95, 0x3F,       //   Report Count (63)
    0xB1, 0x02,       //   Feature (Data,Var,Abs)
    0x85, 0xF2,       //   Report ID (242) - Feature (16B total)
    0x09, 0x32,       //   Usage (0x32)
    0x95, 0x0F,       //   Report Count (15)
    0xB1, 0x02,       //   Feature (Data,Var,Abs)
    0xC0,             // End Collection
};

namespace detail {

inline void put_le16(uint8_t* dst, uint16_t v) {
    dst[0] = static_cast<uint8_t>(v & 0xFFu);
    dst[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
}

inline void put_le16s(uint8_t* dst, int16_t v) {
    put_le16(dst, static_cast<uint16_t>(v));
}

inline void put_le32(uint8_t* dst, uint32_t v) {
    dst[0] = static_cast<uint8_t>(v & 0xFFu);
    dst[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    dst[2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    dst[3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
}

inline uint16_t get_le16(const uint8_t* src) {
    return static_cast<uint16_t>(src[0]) |
           (static_cast<uint16_t>(src[1]) << 8);
}

inline int16_t get_le16s(const uint8_t* src) {
    return static_cast<int16_t>(get_le16(src));
}

inline uint32_t get_le32(const uint8_t* src) {
    return static_cast<uint32_t>(src[0]) |
           (static_cast<uint32_t>(src[1]) << 8) |
           (static_cast<uint32_t>(src[2]) << 16) |
           (static_cast<uint32_t>(src[3]) << 24);
}

inline int16_t clamp_i16(double v) {
    if (v > 32767.0) return 32767;
    if (v < -32768.0) return -32768;
    return static_cast<int16_t>(std::llround(v));
}

} // namespace detail

// Sony PlayStation CRC-32 (IEEE 802.3 reflected poly 0xEDB88320).
// Prepends the Bluetooth HID transaction seed byte (0xA1 input, 0xA2 output, 0xA3 feature)
// before hashing data[0..len-1]. Matches Linux hid-playstation.c and zlib crc32([seed] + data).
inline uint32_t ps_crc32(uint8_t seed, const uint8_t* data, size_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    auto update_byte = [&crc](uint8_t b) {
        crc ^= static_cast<uint32_t>(b);
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
    };
    update_byte(seed);
    if (data) {
        for (size_t i = 0; i < len; ++i) {
            update_byte(data[i]);
        }
    }
    return ~crc;
}

inline bool ps_verify_bt_crc32(uint8_t seed, const uint8_t* report, size_t len) {
    if (!report || len < 5) return false;
    uint32_t expected = ps_crc32(seed, report, len - 4);
    uint32_t actual = detail::get_le32(report + len - 4);
    return expected == actual;
}

// ============================================================================
// DualSense BT <-> USB Report Translation
// ============================================================================

// Converts DualSense BT input report 0x31 (78B, where bt[2..64] == usb[1..63])
// OR basic BT 0x01 fallback (10B) OR passthrough USB 0x01 (64B) into a valid 64B USB 0x01 report.
inline bool dualsense_bt_input_to_usb(const uint8_t* bt, size_t len,
                                      uint8_t usb64[kDualSenseUsbInputSize],
                                      bool verify_crc = false) {
    if (!bt || !usb64 || len == 0) return false;

    if (bt[0] == 0x31) {
        if (len < 65) return false;
        if (verify_crc) {
            if (len < kDualSenseBtInputSize) return false;
            if (!ps_verify_bt_crc32(kPsCrcSeedBtInput, bt, kDualSenseBtInputSize)) return false;
        }
        usb64[0] = 0x01;
        std::memcpy(usb64 + 1, bt + 2, 63);
        return true;
    }

    if (bt[0] == 0x01 && len >= kDualSenseUsbInputSize) {
        std::memcpy(usb64, bt, kDualSenseUsbInputSize);
        return true;
    }

    // Basic Bluetooth "safe mode" 10-byte report 0x01 fallback
    if (bt[0] == 0x01 && len >= kDualSenseBtBasicInputSize) {
        std::memset(usb64, 0, kDualSenseUsbInputSize);
        usb64[0] = 0x01;
        usb64[1] = bt[1];  // LX
        usb64[2] = bt[2];  // LY
        usb64[3] = bt[3];  // RX
        usb64[4] = bt[4];  // RY
        usb64[5] = bt[8];  // L2 analog
        usb64[6] = bt[9];  // R2 analog
        usb64[7] = 0x00;   // seq_number
        usb64[8] = bt[5];  // D-pad hat + Square/Cross/Circle/Triangle
        usb64[9] = bt[6];  // L1/R1/L2/R2/Create/Options/L3/R3
        usb64[10] = bt[7]; // PS/Touchpad/Mute
        usb64[33] = 0x80;  // Touch point 0 inactive (bit 7 = 1)
        usb64[37] = 0x80;  // Touch point 1 inactive (bit 7 = 1)
        usb64[53] = 0x0A;  // Battery full (10/10)
        return true;
    }

    return false;
}

// Wraps 48-byte DualSense USB Output Report 0x02 into a 78-byte BT Output Report 0x31
// matching Linux kernel drivers/hid/hid-playstation.c (struct dualsense_output_report_bt):
//   bt[0]      = 0x31
//   bt[1]      = (seq_tag & 0x0F) << 4
//   bt[2]      = kDsBtOutputTag (0x10)
//   bt[3..49]  = usb[1..47] (common payload: valid_flag0, valid_flag1, motors, audio, triggers, LEDs)
//   bt[50..73] = 0 (24 reserved bytes)
//   bt[74..77] = ps_crc32(0xA2, bt[0..73]) little-endian
inline bool dualsense_usb_output_to_bt(const uint8_t* usb, size_t len, uint8_t seq_tag,
                                       uint8_t bt78[kDualSenseBtOutputSize]) {
    if (!usb || !bt78 || len < 2 || usb[0] != 0x02) return false;
    std::memset(bt78, 0, kDualSenseBtOutputSize);
    bt78[0] = 0x31;
    bt78[1] = static_cast<uint8_t>((seq_tag & 0x0Fu) << 4);
    bt78[2] = kDsBtOutputTag;
    size_t copy_len = std::min<size_t>(len - 1, kDualSenseUsbOutputSize - 1);
    std::memcpy(bt78 + 3, usb + 1, copy_len);
    uint32_t crc = ps_crc32(kPsCrcSeedBtOutput, bt78, 74);
    detail::put_le32(bt78 + 74, crc);
    return true;
}

// Unwraps 78-byte DualSense BT Output Report 0x31 back into 48-byte USB Output Report 0x02.
// Reads common payload from bt[3..49] when bt[2] == kDsBtOutputTag (0x10), while still
// supporting legacy flag framing ((bt[1] & 0x0F) == 0x02 at bt[2..48]) when bt[2] != 0x10.
inline bool dualsense_bt_output_to_usb(const uint8_t* bt, size_t len,
                                       uint8_t usb48[kDualSenseUsbOutputSize],
                                       bool verify_crc = false) {
    if (!bt || !usb48 || len < 50 || bt[0] != 0x31) return false;
    if (verify_crc) {
        if (len < kDualSenseBtOutputSize) return false;
        if (!ps_verify_bt_crc32(kPsCrcSeedBtOutput, bt, kDualSenseBtOutputSize)) return false;
    }
    std::memset(usb48, 0, kDualSenseUsbOutputSize);
    usb48[0] = 0x02;
    size_t offset = (bt[2] == kDsBtOutputTag)
                        ? 3u
                        : (((bt[1] & 0x0Fu) == 0x02u) ? 2u : 3u);
    std::memcpy(usb48 + 1, bt + offset, kDualSenseUsbOutputSize - 1);
    return true;
}

// ============================================================================
// DualShock 4 BT <-> USB Report Translation
// ============================================================================

// Converts DualShock 4 BT input report 0x11 (78B, where bt[3..62] == usb[1..60])
// OR basic BT 0x01 (10B) OR USB 0x01 (64B) into a valid 64B USB 0x01 report.
inline bool ds4_bt_input_to_usb(const uint8_t* bt, size_t len,
                                uint8_t usb64[kDs4UsbInputSize],
                                bool verify_crc = false) {
    if (!bt || !usb64 || len == 0) return false;

    if (bt[0] == 0x11) {
        if (len < 63) return false;
        if (verify_crc) {
            if (len < kDs4BtInputSize) return false;
            if (!ps_verify_bt_crc32(kPsCrcSeedBtInput, bt, kDs4BtInputSize)) return false;
        }
        std::memset(usb64, 0, kDs4UsbInputSize);
        usb64[0] = 0x01;
        // common (32B) + num_touch_reports (1B) + 3 touch packets (27B) = 60B
        std::memcpy(usb64 + 1, bt + 3, 60);
        return true;
    }

    if (bt[0] == 0x01 && len >= kDs4UsbInputSize) {
        std::memcpy(usb64, bt, kDs4UsbInputSize);
        return true;
    }

    if (bt[0] == 0x01 && len >= kDs4BtBasicInputSize) {
        std::memset(usb64, 0, kDs4UsbInputSize);
        std::memcpy(usb64, bt, kDs4BtBasicInputSize);
        usb64[35] = 0x80; // Touch point 0 inactive
        usb64[39] = 0x80; // Touch point 1 inactive
        return true;
    }

    return false;
}

// Wraps 32-byte DualShock 4 USB Output Report 0x05 into a 78-byte BT Output Report 0x11
// with Sony 0xA2 CRC-32 stored little-endian in bt[74..77].
inline bool ds4_usb_output_to_bt(const uint8_t* usb, size_t len,
                                 uint8_t bt78[kDs4BtOutputSize]) {
    if (!usb || !bt78 || len < 2 || usb[0] != 0x05) return false;
    std::memset(bt78, 0, kDs4BtOutputSize);
    bt78[0] = 0x11;
    bt78[1] = 0xC0; // DS4_OUTPUT_HWCTL_HID (0x80) | DS4_OUTPUT_HWCTL_CRC32 (0x40)
    bt78[2] = 0x00; // audio_control
    size_t copy_len = std::min<size_t>(len - 1, kDs4UsbOutputSize - 1);
    std::memcpy(bt78 + 3, usb + 1, copy_len);
    uint32_t crc = ps_crc32(kPsCrcSeedBtOutput, bt78, 74);
    detail::put_le32(bt78 + 74, crc);
    return true;
}

inline bool ds4_bt_output_to_usb(const uint8_t* bt, size_t len,
                                 uint8_t usb32[kDs4UsbOutputSize],
                                 bool verify_crc = false) {
    if (!bt || !usb32 || len < 34 || bt[0] != 0x11) return false;
    if (verify_crc) {
        if (len < kDs4BtOutputSize) return false;
        if (!ps_verify_bt_crc32(kPsCrcSeedBtOutput, bt, kDs4BtOutputSize)) return false;
    }
    std::memset(usb32, 0, kDs4UsbOutputSize);
    usb32[0] = 0x05;
    std::memcpy(usb32 + 1, bt + 3, kDs4UsbOutputSize - 1);
    return true;
}

// ============================================================================
// Factory-Scale Default Feature Reports (safe for Linux hid-playstation probe)
// ============================================================================

// DualSense Feature Report 0x05 (41B): IMU calibration.
// Uses exact linear scales so hid-playstation never divides by zero or rejects probe:
//   Gyro:  speed_2x = 512 + 512 = 1024 deg/s, sens_denom = 8192 - (-8192) = 16384 -> 16 raw LSB / (deg/s)
//   Accel: range_2g = 8192 - (-8192) = 16384 -> 8192 raw LSB / g (1:1 with DS_ACC_RES_PER_G)
inline void dualsense_default_calibration_05(uint8_t out[kDualSenseCalib05Size]) {
    std::memset(out, 0, kDualSenseCalib05Size);
    out[0] = 0x05;
    // Gyro biases (pitch, yaw, roll) = 0
    detail::put_le16s(out + 1, 0);
    detail::put_le16s(out + 3, 0);
    detail::put_le16s(out + 5, 0);
    // Gyro plus / minus bounds (pitch, yaw, roll)
    detail::put_le16s(out + 7, 8192);
    detail::put_le16s(out + 9, -8192);
    detail::put_le16s(out + 11, 8192);
    detail::put_le16s(out + 13, -8192);
    detail::put_le16s(out + 15, 8192);
    detail::put_le16s(out + 17, -8192);
    // Gyro speed plus / minus
    detail::put_le16s(out + 19, 512);
    detail::put_le16s(out + 21, 512);
    // Accel X, Y, Z plus / minus (+1g / -1g at +/-8192)
    detail::put_le16s(out + 23, 8192);
    detail::put_le16s(out + 25, -8192);
    detail::put_le16s(out + 27, 8192);
    detail::put_le16s(out + 29, -8192);
    detail::put_le16s(out + 31, 8192);
    detail::put_le16s(out + 33, -8192);
    // Trailing CRC-32 (seed 0xA3) so report is valid on both USB and BT probes
    uint32_t crc = ps_crc32(kPsCrcSeedBtFeature, out, 37);
    detail::put_le32(out + 37, crc);
}

// DualSense Feature Report 0x09 (20B): Pairing info / Bluetooth MAC address.
// Generates a deterministic locally-administered unicast MAC unique per slot.
inline void dualsense_default_pairing_09(uint8_t out[kDualSensePairing09Size], uint8_t slot = 0) {
    std::memset(out, 0, kDualSensePairing09Size);
    out[0] = 0x09;
    // MAC stored reversed (LSB first): 02:52:44:44:53:(01 + slot) ("RDDS")
    out[1] = static_cast<uint8_t>(0x01u + (slot & 0x0Fu));
    out[2] = 0x53;
    out[3] = 0x44;
    out[4] = 0x44;
    out[5] = 0x52;
    out[6] = 0x02;
    // Device class
    out[7] = 0x08;
    out[8] = 0x25;
    out[9] = 0x00;
    uint32_t crc = ps_crc32(kPsCrcSeedBtFeature, out, 16);
    detail::put_le32(out + 16, crc);
}

// DualSense Feature Report 0x20 (64B): Hardware / Firmware version info.
inline void dualsense_default_firmware_20(uint8_t out[kDualSenseFirmware20Size]) {
    std::memset(out, 0, kDualSenseFirmware20Size);
    out[0] = 0x20;
    static constexpr char kDate[12] = "Sep 21 2023";
    static constexpr char kTime[9] = "12:00:00";
    std::memcpy(out + 1, kDate, 11);
    std::memcpy(out + 12, kTime, 8);
    detail::put_le16(out + 20, 0x0003);      // fw_type
    detail::put_le16(out + 22, 0x0000);      // sw_series
    detail::put_le32(out + 24, 0x00000314u); // hw_version (BDM-030)
    detail::put_le32(out + 28, 0x00010400u); // fw_version
    detail::put_le16(out + 44, 0x0402u);     // update_version (>= 0x0200 enables full features)
    uint32_t crc = ps_crc32(kPsCrcSeedBtFeature, out, 60);
    detail::put_le32(out + 60, crc);
}

// DualShock 4 Feature Report 0x02 (37B): USB IMU calibration.
inline void ds4_default_calibration_02(uint8_t out[kDs4Calib02Size]) {
    std::memset(out, 0, kDs4Calib02Size);
    out[0] = 0x02;
    detail::put_le16s(out + 1, 0);
    detail::put_le16s(out + 3, 0);
    detail::put_le16s(out + 5, 0);
    detail::put_le16s(out + 7, 8192);
    detail::put_le16s(out + 9, -8192);
    detail::put_le16s(out + 11, 8192);
    detail::put_le16s(out + 13, -8192);
    detail::put_le16s(out + 15, 8192);
    detail::put_le16s(out + 17, -8192);
    detail::put_le16s(out + 19, 512);
    detail::put_le16s(out + 21, 512);
    detail::put_le16s(out + 23, 8192);
    detail::put_le16s(out + 25, -8192);
    detail::put_le16s(out + 27, 8192);
    detail::put_le16s(out + 29, -8192);
    detail::put_le16s(out + 31, 8192);
    detail::put_le16s(out + 33, -8192);
}

// DualShock 4 Feature Report 0x12 (16B): USB MAC / pairing address.
inline void ds4_default_mac_12(uint8_t out[kDs4Mac12Size], uint8_t slot = 0) {
    std::memset(out, 0, kDs4Mac12Size);
    out[0] = 0x12;
    out[1] = static_cast<uint8_t>(0x11u + (slot & 0x0Fu));
    out[2] = 0x34;
    out[3] = 0x44;
    out[4] = 0x44;
    out[5] = 0x52;
    out[6] = 0x02;
    out[7] = 0x08;
    out[8] = 0x25;
    out[9] = 0x00;
}

// DualShock 4 Feature Report 0xA3 (49B): Hardware / Firmware version info.
inline void ds4_default_firmware_a3(uint8_t out[kDs4FirmwareA3Size]) {
    std::memset(out, 0, kDs4FirmwareA3Size);
    out[0] = 0xA3;
    static constexpr char kDate[12] = "May 22 2020";
    static constexpr char kTime[9] = "12:00:00";
    std::memcpy(out + 1, kDate, 11);
    std::memcpy(out + 17, kTime, 8);
    detail::put_le16(out + 35, 0x1004u); // hw_version
    detail::put_le16(out + 41, 0x0140u); // fw_version
}

// ============================================================================
// Abstract GamepadState <-> DualSense USB Report 0x01 Synthesis / Parsing
// ============================================================================

inline void build_dualsense_usb_input_from_state(const GamepadState& state,
                                                 uint8_t usb64[kDualSenseUsbInputSize]) {
    std::memset(usb64, 0, kDualSenseUsbInputSize);
    usb64[0] = 0x01;

    auto axis_i16_to_u8 = [](int16_t v) -> uint8_t {
        return static_cast<uint8_t>((static_cast<int32_t>(v) + 32768) >> 8);
    };

    usb64[1] = axis_i16_to_u8(state.lx);
    usb64[2] = axis_i16_to_u8(state.ly);
    usb64[3] = axis_i16_to_u8(state.rx);
    usb64[4] = axis_i16_to_u8(state.ry);
    usb64[5] = static_cast<uint8_t>(state.lt >> 8);
    usb64[6] = static_cast<uint8_t>(state.rt >> 8);
    usb64[7] = static_cast<uint8_t>(state.seq & 0xFFu);

    // D-pad hat encoding: 0=N, 1=NE, 2=E, 3=SE, 4=S, 5=SW, 6=W, 7=NW, 8=released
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
    usb64[8] = b0;

    uint8_t b1 = 0;
    if (state.buttons & GP_BTN_LB) b1 |= 0x01u;     // L1
    if (state.buttons & GP_BTN_RB) b1 |= 0x02u;     // R1
    if (state.lt > 0x1000u) b1 |= 0x04u;            // L2 digital
    if (state.rt > 0x1000u) b1 |= 0x08u;            // R2 digital
    if (state.buttons & GP_BTN_BACK) b1 |= 0x10u;   // Create
    if (state.buttons & GP_BTN_START) b1 |= 0x20u;  // Options
    if (state.buttons & GP_BTN_LS) b1 |= 0x40u;     // L3
    if (state.buttons & GP_BTN_RS) b1 |= 0x80u;     // R3
    usb64[9] = b1;

    uint8_t b2 = 0;
    if (state.buttons & GP_BTN_GUIDE) b2 |= 0x01u;     // PS
    if (state.buttons & GP_BTN_TOUCHPAD) b2 |= 0x02u;  // Touchpad click
    if (state.buttons & GP_BTN_MUTE) b2 |= 0x04u;      // Mute
    usb64[10] = b2;

    // 6-axis IMU matching dualsense_default_calibration_05() scales:
    //   gyro: 16 raw LSB / (deg/s) = 16 * 180 / pi rad/s
    //   accel: 8192 raw LSB / (9.80665 m/s^2)
    if ((state.flags & GP_STATE_HAS_IMU) != 0) {
        constexpr double kRadToRawGyro = 16.0 * (180.0 / 3.14159265358979323846);
        constexpr double kMs2ToRawAccel = 8192.0 / 9.80665;
        detail::put_le16s(usb64 + 16, detail::clamp_i16(state.gyro_x * kRadToRawGyro));
        detail::put_le16s(usb64 + 18, detail::clamp_i16(state.gyro_y * kRadToRawGyro));
        detail::put_le16s(usb64 + 20, detail::clamp_i16(state.gyro_z * kRadToRawGyro));
        detail::put_le16s(usb64 + 22, detail::clamp_i16(state.accel_x * kMs2ToRawAccel));
        detail::put_le16s(usb64 + 24, detail::clamp_i16(state.accel_y * kMs2ToRawAccel));
        detail::put_le16s(usb64 + 26, detail::clamp_i16(state.accel_z * kMs2ToRawAccel));
        detail::put_le32(usb64 + 28, state.sensor_timestamp_us * 3u);
    }

    // Capacitive multi-touch (2 fingers, 1920x1080)
    for (int p = 0; p < 2; ++p) {
        size_t off = 33u + static_cast<size_t>(p) * 4u;
        if ((state.flags & GP_STATE_HAS_TOUCH) != 0 && state.touch[p].active != 0) {
            uint16_t tx = std::min<uint16_t>(state.touch[p].x, 1919);
            uint16_t ty = std::min<uint16_t>(state.touch[p].y, 1079);
            usb64[off + 0] = static_cast<uint8_t>(state.touch[p].id & 0x7Fu); // bit7=0 active
            usb64[off + 1] = static_cast<uint8_t>(tx & 0xFFu);
            usb64[off + 2] = static_cast<uint8_t>(((tx >> 8) & 0x0Fu) | ((ty & 0x0Fu) << 4));
            usb64[off + 3] = static_cast<uint8_t>((ty >> 4) & 0xFFu);
        } else {
            usb64[off + 0] = 0x80u; // bit7=1 inactive
        }
    }

    // Battery & status byte
    uint8_t pct = (state.battery_level == 0xFFu)
                      ? 100u
                      : std::min<uint8_t>(state.battery_level, 100u);
    uint8_t bat_lvl = std::min<uint8_t>(static_cast<uint8_t>(pct / 10u), 10u);
    uint8_t bat_chg = static_cast<uint8_t>(state.battery_charging & 0x0Fu);
    usb64[53] = static_cast<uint8_t>((bat_chg << 4) | bat_lvl);
}

// Decodes a 64-byte DualSense USB Input Report 0x01 into an abstract GamepadState.
inline bool parse_dualsense_usb_input_to_state(const uint8_t usb64[kDualSenseUsbInputSize],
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
    out.lt = static_cast<uint16_t>(static_cast<uint16_t>(usb64[5]) * 257u);
    out.rt = static_cast<uint16_t>(static_cast<uint16_t>(usb64[6]) * 257u);
    out.seq = usb64[7];

    uint32_t btns = 0;
    uint8_t hat = usb64[8] & 0x0Fu;
    if (hat == 0 || hat == 1 || hat == 7) btns |= GP_BTN_DPAD_UP;
    if (hat == 1 || hat == 2 || hat == 3) btns |= GP_BTN_DPAD_RIGHT;
    if (hat == 3 || hat == 4 || hat == 5) btns |= GP_BTN_DPAD_DOWN;
    if (hat == 5 || hat == 6 || hat == 7) btns |= GP_BTN_DPAD_LEFT;

    if (usb64[8] & 0x10u) btns |= GP_BTN_X;
    if (usb64[8] & 0x20u) btns |= GP_BTN_A;
    if (usb64[8] & 0x40u) btns |= GP_BTN_B;
    if (usb64[8] & 0x80u) btns |= GP_BTN_Y;

    if (usb64[9] & 0x01u) btns |= GP_BTN_LB;
    if (usb64[9] & 0x02u) btns |= GP_BTN_RB;
    if (usb64[9] & 0x10u) btns |= GP_BTN_BACK;
    if (usb64[9] & 0x20u) btns |= GP_BTN_START;
    if (usb64[9] & 0x40u) btns |= GP_BTN_LS;
    if (usb64[9] & 0x80u) btns |= GP_BTN_RS;

    if (usb64[10] & 0x01u) btns |= GP_BTN_GUIDE;
    if (usb64[10] & 0x02u) btns |= GP_BTN_TOUCHPAD;
    if (usb64[10] & 0x04u) btns |= GP_BTN_MUTE;
    out.buttons = btns;

    constexpr double kRawGyroToRad = (3.14159265358979323846 / 180.0) / 16.0;
    constexpr double kRawAccelToMs2 = 9.80665 / 8192.0;
    out.gyro_x = static_cast<float>(detail::get_le16s(usb64 + 16) * kRawGyroToRad);
    out.gyro_y = static_cast<float>(detail::get_le16s(usb64 + 18) * kRawGyroToRad);
    out.gyro_z = static_cast<float>(detail::get_le16s(usb64 + 20) * kRawGyroToRad);
    out.accel_x = static_cast<float>(detail::get_le16s(usb64 + 22) * kRawAccelToMs2);
    out.accel_y = static_cast<float>(detail::get_le16s(usb64 + 24) * kRawAccelToMs2);
    out.accel_z = static_cast<float>(detail::get_le16s(usb64 + 26) * kRawAccelToMs2);
    out.sensor_timestamp_us = detail::get_le32(usb64 + 28) / 3u;
    out.flags |= GP_STATE_HAS_IMU;

    for (int p = 0; p < 2; ++p) {
        size_t off = 33u + static_cast<size_t>(p) * 4u;
        uint8_t contact = usb64[off + 0];
        out.touch[p].active = ((contact & 0x80u) == 0) ? 1 : 0;
        out.touch[p].id = contact & 0x7Fu;
        out.touch[p].x = static_cast<uint16_t>(usb64[off + 1]) |
                         (static_cast<uint16_t>(usb64[off + 2] & 0x0Fu) << 8);
        out.touch[p].y = static_cast<uint16_t>((usb64[off + 2] >> 4) & 0x0Fu) |
                         (static_cast<uint16_t>(usb64[off + 3]) << 4);
    }
    out.flags |= GP_STATE_HAS_TOUCH;

    uint8_t bat_lvl = std::min<uint8_t>(usb64[53] & 0x0Fu, 10u);
    out.battery_level = static_cast<uint8_t>(bat_lvl * 10u);
    out.battery_charging = static_cast<uint8_t>((usb64[53] >> 4) & 0x0Fu);
    return true;
}

// Builds a 48-byte DualSense USB Output Report 0x02 from an abstract GamepadFeedback struct.
inline void build_dualsense_usb_output_from_feedback(const GamepadFeedback& fb,
                                                     uint8_t usb48[kDualSenseUsbOutputSize]) {
    std::memset(usb48, 0, kDualSenseUsbOutputSize);
    usb48[0] = 0x02;
    uint8_t f0 = 0;
    uint8_t f1 = 0;

    if ((fb.flags & GP_FB_RUMBLE) != 0) {
        f0 |= kDsOutFlag0CompatibleVibration | kDsOutFlag0HapticsSelect;
        usb48[3] = static_cast<uint8_t>(fb.high_freq_rumble >> 8); // motor_right (high freq)
        usb48[4] = static_cast<uint8_t>(fb.low_freq_rumble >> 8);  // motor_left  (low freq)
    }
    if ((fb.flags & GP_FB_ADAPTIVE_RIGHT) != 0) {
        f0 |= kDsOutFlag0RightTrigger;
        std::memcpy(usb48 + 11, fb.right_trigger_effect.data(), 11);
    }
    if ((fb.flags & GP_FB_ADAPTIVE_LEFT) != 0) {
        f0 |= kDsOutFlag0LeftTrigger;
        std::memcpy(usb48 + 22, fb.left_trigger_effect.data(), 11);
    }
    if ((fb.flags & GP_FB_MUTE_LED) != 0) {
        f1 |= kDsOutFlag1MicMuteLed;
        usb48[9] = fb.mute_led;
    }
    if ((fb.flags & GP_FB_PLAYER_LEDS) != 0) {
        f1 |= kDsOutFlag1PlayerIndicator;
        usb48[44] = fb.player_leds;
    }
    if ((fb.flags & GP_FB_LIGHTBAR) != 0) {
        f1 |= kDsOutFlag1Lightbar;
        usb48[45] = fb.led_r;
        usb48[46] = fb.led_g;
        usb48[47] = fb.led_b;
    }
    usb48[1] = f0;
    usb48[2] = f1;
}

// Extracts abstract GamepadFeedback fields from a DualSense USB Output Report 0x02.
inline bool parse_dualsense_usb_output_to_feedback(uint8_t slot,
                                                   const uint8_t* usb, size_t len,
                                                   GamepadFeedback& out) {
    if (!usb || len < 5 || usb[0] != 0x02) return false;
    out = GamepadFeedback{};
    out.slot = slot;
    uint8_t f0 = usb[1];
    uint8_t f1 = usb[2];

    if ((f0 & (kDsOutFlag0CompatibleVibration | kDsOutFlag0HapticsSelect)) != 0) {
        out.flags |= GP_FB_RUMBLE;
        out.high_freq_rumble = static_cast<uint16_t>(static_cast<uint16_t>(usb[3]) * 257u);
        out.low_freq_rumble = static_cast<uint16_t>(static_cast<uint16_t>(usb[4]) * 257u);
    }
    if ((f0 & kDsOutFlag0RightTrigger) != 0 && len >= 22) {
        out.flags |= GP_FB_ADAPTIVE_RIGHT;
        std::memcpy(out.right_trigger_effect.data(), usb + 11, 11);
    }
    if ((f0 & kDsOutFlag0LeftTrigger) != 0 && len >= 33) {
        out.flags |= GP_FB_ADAPTIVE_LEFT;
        std::memcpy(out.left_trigger_effect.data(), usb + 22, 11);
    }
    if ((f1 & kDsOutFlag1MicMuteLed) != 0 && len >= 10) {
        out.flags |= GP_FB_MUTE_LED;
        out.mute_led = usb[9];
    }
    if ((f1 & kDsOutFlag1PlayerIndicator) != 0 && len >= 45) {
        out.flags |= GP_FB_PLAYER_LEDS;
        out.player_leds = usb[44];
    }
    if ((f1 & kDsOutFlag1Lightbar) != 0 && len >= 48) {
        out.flags |= GP_FB_LIGHTBAR;
        out.led_r = usb[45];
        out.led_g = usb[46];
        out.led_b = usb[47];
    }
    return true;
}

} // namespace novadesk
