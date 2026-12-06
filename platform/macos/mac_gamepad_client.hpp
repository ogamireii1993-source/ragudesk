#pragma once

#include "../../core/gamepad_protocol.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>

namespace novadesk {

struct MacGamepadCallbacks {
    std::function<void(const GamepadInfo& info)> onGamepadConnect;
    std::function<void(uint8_t slot)> onGamepadDisconnect;
    std::function<void(const GamepadState& state)> onGamepadState;
    std::function<void(uint8_t slot, const uint8_t* usb64, size_t len)> onGamepadRawHidIn;
};

// Native macOS Client Gamepad engine supporting up to kMaxGamepads (4) simultaneous controllers:
//   - Sony DualSense (054c:0ce6), DualSense Edge (054c:0df2), and DualShock 4 (054c:09cc / 054c:05c4)
//     via IOKit IOHIDManager (USB & Bluetooth raw HID passthrough, BT<->USB translation + CRC-32,
//     Adaptive Triggers, Lightbar RGB, Player LEDs, Mute LED, IMU, Touchpad)
//   - DualSense 4-channel 48kHz Voice-Coil HD Haptics + Speaker via CoreAudio AUHAL
//   - Xbox (360 / One / Series) & MFi controllers via GameController.framework + CoreHaptics
class MacGamepadClient {
public:
    MacGamepadClient();
    ~MacGamepadClient();

    MacGamepadClient(const MacGamepadClient&) = delete;
    MacGamepadClient& operator=(const MacGamepadClient&) = delete;

    // Starts IOHIDManager background CFRunLoop, GameController observers, and CoreAudio haptics.
    bool start(MacGamepadCallbacks callbacks);

    // Stops all background threads, observers, CoreAudio AUHAL, and CoreHaptics engines cleanly.
    // Idempotent and safe to call multiple times or from destructor.
    void stop();

    bool isRunning() const;

    // Host -> Client abstract feedback (Xbox/MFi CoreHaptics rumble, or DualSense/DS4 fallback).
    void handleFeedback(const GamepadFeedback& fb);

    // Host -> Client raw USB HID output report (DualSense 0x02 48B / DS4 0x05 32B).
    // Automatically translates USB -> BT (0x31 / 0x11 + Sony 0xA2 CRC-32) for wireless controllers.
    void handleRawHidOut(uint8_t slot, const uint8_t* report, size_t len);

    // Host -> Client 4-channel interleaved 48kHz PCM16 DualSense HD Haptics + Speaker audio
    // (ch0=Speaker L, ch1=Speaker R, ch2=Haptic L, ch3=Haptic R).
    void pushHapticAudio4ch(uint8_t slot, const int16_t* pcm_4ch, size_t frames);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace novadesk
