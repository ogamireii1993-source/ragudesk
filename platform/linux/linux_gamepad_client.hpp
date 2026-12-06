#pragma once

#include "../../core/gamepad_protocol.hpp"

#include <SDL3/SDL.h>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace novadesk {

class LinuxGamepadClient {
public:
    LinuxGamepadClient();
    ~LinuxGamepadClient();

    LinuxGamepadClient(const LinuxGamepadClient&) = delete;
    LinuxGamepadClient& operator=(const LinuxGamepadClient&) = delete;

    std::function<void(const GamepadInfo&)> on_connect;
    std::function<void(uint8_t slot)> on_disconnect;
    std::function<void(const GamepadState&)> on_state;
    std::function<void(uint8_t slot, const uint8_t* usb64, size_t len)> on_raw_hid_in;
    std::function<void(const std::string&)> on_log;

    bool start();
    void stop();

    // Must be called from the SDL main/event thread
    void handle_sdl_event(const SDL_Event& ev);
    void poll_sdl_gamepads();

    // Thread-safe (called from TCP/UDP receiver threads)
    void handle_feedback(const GamepadFeedback& fb);
    void handle_raw_hid_out(uint8_t slot, const uint8_t* report, size_t len);
    void push_haptic_audio_4ch(uint8_t slot, const int16_t* pcm_4ch, size_t frames);

    // Pure parsing helpers exposed for unit testing
    static bool parse_hidraw_uevent(const std::string& content,
                                    uint32_t& out_bus,
                                    uint16_t& out_vid,
                                    uint16_t& out_pid,
                                    std::string& out_name,
                                    std::string& out_phys,
                                    std::string& out_uniq);
    static std::string find_dualsense_audio_sink_from_pactl(const std::string& pactl_short_sinks);

private:
    struct HidrawSlot;
    struct SdlSlot;

    void log(const std::string& msg) const;
    int alloc_slot_locked() const;
    bool is_sony_claimed_by_hidraw_locked(uint16_t vid, uint16_t pid, const std::string& serial) const;

    void scan_hidraw_devices();
    void hidraw_scan_loop();
    void hidraw_read_loop(std::shared_ptr<HidrawSlot> hs);
    void teardown_hidraw_slot(const std::shared_ptr<HidrawSlot>& hs, bool emit_disc);

    void scan_sdl_gamepads();
    void attach_sdl_gamepad(SDL_JoystickID id);
    void detach_sdl_gamepad(SDL_JoystickID id);

    void haptic_playback_loop();

    std::atomic<bool> running_{false};

    mutable std::mutex slots_mu_;
    std::array<std::shared_ptr<HidrawSlot>, kMaxGamepads> hidraw_slots_{};
    std::array<std::shared_ptr<SdlSlot>, kMaxGamepads> sdl_slots_{};
    std::vector<std::shared_ptr<HidrawSlot>> retired_hidraw_;

    std::thread hidraw_scan_thread_;
    std::mutex scan_cv_mu_;
    std::condition_variable scan_cv_;

    // Async 4ch DualSense haptic audio playback queue
    std::mutex haptic_mu_;
    std::condition_variable haptic_cv_;
    std::deque<std::vector<int16_t>> haptic_queue_;
    std::thread haptic_thread_;
};

} // namespace novadesk
