#pragma once

#include "../../core/dualsense_hid.hpp"
#include "../../core/gamepad_protocol.hpp"
#include "../interfaces.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace novadesk {

// Backward-compatible "RGF1" TLV bundle embedded inside GamepadInfo::hid_report_desc
// to forward real client HID Feature Reports (DualSense 0x05/0x09/0x20, DS4 0x02/0x12/0xA3)
// alongside full compatibility with empty or raw HID report descriptors.
inline constexpr uint8_t kGamepadFeatureBundleMagic[4] = {'R', 'G', 'F', '1'};

inline bool is_gamepad_feature_bundle(const std::vector<uint8_t>& blob) {
    return blob.size() >= 4 &&
           blob[0] == kGamepadFeatureBundleMagic[0] &&
           blob[1] == kGamepadFeatureBundleMagic[1] &&
           blob[2] == kGamepadFeatureBundleMagic[2] &&
           blob[3] == kGamepadFeatureBundleMagic[3];
}

inline void append_gamepad_feature_tlv(std::vector<uint8_t>& blob,
                                       uint8_t report_id,
                                       const uint8_t* data,
                                       size_t len) {
    if (!data || len == 0 || len > 512) return;
    if (blob.empty()) {
        blob.insert(blob.end(), kGamepadFeatureBundleMagic, kGamepadFeatureBundleMagic + 4);
    }
    if (blob.size() + 3 + len > kMaxGamepadHidDescSize) return;
    blob.push_back(report_id);
    blob.push_back(static_cast<uint8_t>(len & 0xFFu));
    blob.push_back(static_cast<uint8_t>((len >> 8) & 0xFFu));
    blob.insert(blob.end(), data, data + len);
}

inline bool parse_gamepad_feature_bundle(
    const std::vector<uint8_t>& blob,
    std::unordered_map<uint8_t, std::vector<uint8_t>>& out_reports) {
    out_reports.clear();
    if (!is_gamepad_feature_bundle(blob)) return false;
    size_t pos = 4;
    while (pos + 3 <= blob.size()) {
        uint8_t rid = blob[pos];
        uint16_t rlen = static_cast<uint16_t>(blob[pos + 1]) |
                        (static_cast<uint16_t>(blob[pos + 2]) << 8);
        pos += 3;
        if (pos + rlen > blob.size()) return false;
        if (rlen > 0) {
            out_reports[rid].assign(blob.begin() + static_cast<ptrdiff_t>(pos),
                                    blob.begin() + static_cast<ptrdiff_t>(pos + rlen));
        }
        pos += rlen;
    }
    return pos == blob.size();
}

// DualShock 4 USB Report 0x01/0x05 <-> abstract GamepadState/GamepadFeedback helpers
// (complements core/dualsense_hid.hpp for DS4 UHID + uinput fallback).
void build_ds4_usb_input_from_state(const GamepadState& state,
                                    uint8_t usb64[kDs4UsbInputSize]);
bool parse_ds4_usb_input_to_state(const uint8_t usb64[kDs4UsbInputSize],
                                  GamepadState& out);
bool parse_ds4_usb_output_to_feedback(uint8_t slot,
                                      const uint8_t* usb,
                                      size_t len,
                                      GamepadFeedback& out);
size_t normalize_dualsense_uhid_output_size(bool is_ds4,
                                            const uint8_t* data,
                                            size_t len);

class LinuxGamepadHost : public IGamepadHost {
public:
    enum class SlotBackend {
        None = 0,
        UhidDualSense,
        UhidDualShock4,
        UinputXbox360,
    };

    LinuxGamepadHost();
    ~LinuxGamepadHost() override;

    LinuxGamepadHost(const LinuxGamepadHost&) = delete;
    LinuxGamepadHost& operator=(const LinuxGamepadHost&) = delete;

    void set_log_callback(std::function<void(const std::string&)> cb);
    void set_uhid_needed_callback(std::function<void()> cb);

    void set_feedback_callback(std::function<void(const GamepadFeedback&)> cb) override;
    void set_raw_hid_out_callback(
        std::function<void(uint8_t slot, const uint8_t* report, size_t len)> cb) override;
    void set_haptic_audio_callback(
        std::function<void(uint8_t slot, const int16_t* pcm_4ch, size_t frames)> cb) override;

    void on_gamepad_connect(const GamepadInfo& info) override;
    void on_gamepad_disconnect(uint8_t slot) override;
    void on_gamepad_state(const GamepadState& state) override;
    void on_gamepad_raw_hid_in(uint8_t slot, const uint8_t* report, size_t len) override;
    void release_all() override;

    // Permission & live hot-upgrade helpers
    bool has_uhid_access() const;
    void upgrade_fallback_slots();

    // Inspection helpers for diagnostics & automated tests
    bool is_slot_connected(uint8_t slot) const;
    SlotBackend slot_backend(uint8_t slot) const;
    bool has_haptic_audio_sink(uint8_t slot) const;

private:
    struct SlotState;

    void log(const std::string& msg) const;
    void emit_uhid_needed() const;
    void emit_feedback(const GamepadFeedback& fb);
    void emit_raw_hid_out(uint8_t slot, const uint8_t* data, size_t len);
    void emit_haptic_audio(uint8_t slot, const int16_t* pcm_4ch, size_t frames);

    bool setup_uhid_slot(const std::shared_ptr<SlotState>& s, const GamepadInfo& info, bool is_ds4);
    bool setup_uinput_xbox360_slot(const std::shared_ptr<SlotState>& s, const GamepadInfo& info);
    void start_haptic_audio_capture(const std::shared_ptr<SlotState>& s);
    void teardown_slot(const std::shared_ptr<SlotState>& s);

    void uhid_poll_loop(std::shared_ptr<SlotState> s);
    void uinput_ff_loop(std::shared_ptr<SlotState> s);
    void haptic_capture_loop(std::shared_ptr<SlotState> s, std::string monitor_source);

    bool write_uhid_input(const std::shared_ptr<SlotState>& s, const uint8_t* data, size_t len);
    void write_uinput_state(const std::shared_ptr<SlotState>& s, const GamepadState& st);

    mutable std::mutex cb_mu_;
    std::function<void(const std::string&)> log_cb_;
    std::function<void()> uhid_needed_cb_;
    std::function<void(const GamepadFeedback&)> feedback_cb_;
    std::function<void(uint8_t, const uint8_t*, size_t)> raw_hid_out_cb_;
    std::function<void(uint8_t, const int16_t*, size_t)> haptic_audio_cb_;

    mutable std::mutex lifecycle_mu_;
    mutable std::mutex slots_mu_;
    std::array<std::shared_ptr<SlotState>, kMaxGamepads> slots_{};
};

} // namespace novadesk
