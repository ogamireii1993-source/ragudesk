#pragma once

#include "../../core/gamepad_protocol.hpp"

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace novadesk {

class WinGamepadClient {
public:
    WinGamepadClient();
    ~WinGamepadClient();

    WinGamepadClient(const WinGamepadClient&) = delete;
    WinGamepadClient& operator=(const WinGamepadClient&) = delete;

    std::function<void(const GamepadInfo&)> on_connect;
    std::function<void(uint8_t slot)> on_disconnect;
    std::function<void(const GamepadState&)> on_state;
    std::function<void(uint8_t slot, const uint8_t* usb64, size_t len)> on_raw_hid_in;
    std::function<void(const std::string&)> on_log;

    bool start();
    void stop();

    // Thread-safe (called from TCP/UDP receiver threads)
    void handle_feedback(const GamepadFeedback& fb);
    void handle_raw_hid_out(uint8_t slot, const uint8_t* report, size_t len);
    void push_haptic_audio_4ch(uint8_t slot, const int16_t* pcm_4ch, size_t frames);

private:
    struct HidSlot;
    struct XInputSlot;
    struct XInputRuntime;
    struct HapticAudioState;

    void log(const std::string& msg) const;
    int alloc_slot_locked() const;

    void scan_hid_devices();
    void hid_scan_loop();
    void hid_read_loop(std::shared_ptr<HidSlot> hs);
    void hid_write_loop(std::shared_ptr<HidSlot> hs);
    void teardown_hid_slot(const std::shared_ptr<HidSlot>& hs, bool emit_disc);

    void xinput_poll_loop();
    void haptic_playback_loop();

    std::atomic<bool> running_{false};

    mutable std::mutex slots_mu_;
    std::array<std::shared_ptr<HidSlot>, kMaxGamepads> hid_slots_{};
    std::array<std::shared_ptr<XInputSlot>, kMaxGamepads> xinput_slots_{};
    std::vector<std::shared_ptr<HidSlot>> retired_hid_;

    std::thread hid_scan_thread_;
    std::mutex scan_cv_mu_;
    std::condition_variable scan_cv_;

    std::unique_ptr<XInputRuntime> xinput_;
    std::thread xinput_thread_;

    std::unique_ptr<HapticAudioState> haptic_audio_;
    std::mutex haptic_mu_;
    std::condition_variable haptic_cv_;
    std::deque<std::vector<int16_t>> haptic_queue_;
    std::thread haptic_thread_;
};

} // namespace novadesk
