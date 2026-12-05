#pragma once

#include "../interfaces.hpp"
#include "wayland_portal.hpp"

#include <cstdint>
#include <memory>
#include <mutex>
#include <unordered_set>

namespace novadesk {

// Mapping helpers exported for unit tests.
int32_t ragudesk_button_to_evdev(uint8_t button);
int32_t wayland_portal_wheel_steps(float& accum, float delta, bool invert_sign);

class WaylandInputInjector : public IInputInjector {
public:
    explicit WaylandInputInjector(std::shared_ptr<WaylandPortalSession> portal = nullptr);
    ~WaylandInputInjector() override;

    void set_display_bounds(int32_t x, int32_t y, uint32_t w, uint32_t h) override;
    void inject_mouse_move(float x, float y, bool relative) override;
    void inject_mouse_button(uint8_t button, bool down, float norm_x, float norm_y) override;
    void inject_mouse_wheel(float dx, float dy) override;
    void inject_key(uint16_t hid_code, bool down, uint16_t modifiers) override;
    void release_all() override;

private:
    bool ensure_uinput_locked();
    void close_uinput_locked();
    void emit_event(int fd, uint16_t type, uint16_t code, int32_t value);

    std::shared_ptr<WaylandPortalSession> portal_;
    std::mutex mu_;

    int32_t bounds_x_ = 0;
    int32_t bounds_y_ = 0;
    uint32_t bounds_w_ = 1920;
    uint32_t bounds_h_ = 1080;

    float wheel_accum_x_ = 0.0f;
    float wheel_accum_y_ = 0.0f;

    std::unordered_set<int32_t> pressed_keys_;
    std::unordered_set<int32_t> pressed_buttons_;

    int uinput_kbd_rel_fd_ = -1;
    int uinput_abs_fd_ = -1;
    bool uinput_failed_ = false;
};

} // namespace novadesk
