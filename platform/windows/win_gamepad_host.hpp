#pragma once

#include "../../core/dualsense_hid.hpp"
#include "../../core/gamepad_protocol.hpp"
#include "../interfaces.hpp"
#include "win_usbip_dualsense.hpp"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>

namespace novadesk {

struct WinGamepadDriverStatus {
    bool usbip_win2_installed = false;
    bool vigem_installed = false;
    std::string usbip_exe_path;
};

class WinGamepadHost : public IGamepadHost {
public:
    enum class SlotBackend {
        None = 0,
        UsbIpDualSense,
        VigemDualShock4,
        VigemXbox360,
    };

    WinGamepadHost();
    ~WinGamepadHost() override;

    WinGamepadHost(const WinGamepadHost&) = delete;
    WinGamepadHost& operator=(const WinGamepadHost&) = delete;

    static WinGamepadDriverStatus query_driver_status();

    void set_log_callback(std::function<void(const std::string&)> cb);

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

    bool is_slot_connected(uint8_t slot) const;
    SlotBackend slot_backend(uint8_t slot) const;

private:
    friend struct WinGamepadHostNotifyBridge;
    struct SlotState;
    struct VigemRuntime;

    void log(const std::string& msg) const;
    void emit_feedback(const GamepadFeedback& fb);
    void emit_raw_hid_out(uint8_t slot, const uint8_t* data, size_t len);
    void emit_haptic_audio(uint8_t slot, const int16_t* pcm_4ch, size_t frames);

    bool ensure_vigem_connected();
    bool setup_usbip_dualsense_slot(const std::shared_ptr<SlotState>& s, const GamepadInfo& info);
    bool setup_vigem_ds4_slot(const std::shared_ptr<SlotState>& s);
    bool setup_vigem_x360_slot(const std::shared_ptr<SlotState>& s);
    void teardown_slot(const std::shared_ptr<SlotState>& s);
    void update_vigem_from_state(const std::shared_ptr<SlotState>& s, const GamepadState& st);

    mutable std::mutex cb_mu_;
    std::function<void(const std::string&)> log_cb_;
    std::function<void(const GamepadFeedback&)> feedback_cb_;
    std::function<void(uint8_t, const uint8_t*, size_t)> raw_hid_out_cb_;
    std::function<void(uint8_t, const int16_t*, size_t)> haptic_audio_cb_;

    std::unique_ptr<VigemRuntime> vigem_;

    mutable std::mutex lifecycle_mu_;
    mutable std::mutex slots_mu_;
    std::array<std::shared_ptr<SlotState>, kMaxGamepads> slots_{};
};

} // namespace novadesk
