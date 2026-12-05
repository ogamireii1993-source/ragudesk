#pragma once

#include "../interfaces.hpp"

#include <X11/Xlib.h>
#include <mutex>
#include <unordered_set>

namespace novadesk {

class X11InputInjector : public IInputInjector {
public:
    X11InputInjector();
    ~X11InputInjector() override;

    void set_display_bounds(int32_t x, int32_t y, uint32_t w, uint32_t h) override;
    void inject_mouse_move(float x, float y, bool relative) override;
    void inject_mouse_button(uint8_t button, bool down, float norm_x, float norm_y) override;
    void inject_mouse_wheel(float dx, float dy) override;
    void inject_key(uint16_t hid_code, bool down, uint16_t modifiers) override;
    void release_all() override;

private:
    unsigned int map_button(uint8_t btn) const;

    std::mutex mu_;
    Display* dpy_ = nullptr;
    int32_t bounds_x_ = 0;
    int32_t bounds_y_ = 0;
    uint32_t bounds_w_ = 1920;
    uint32_t bounds_h_ = 1080;

    float wheel_accum_x_ = 0.0f;
    float wheel_accum_y_ = 0.0f;
    float rel_accum_x_ = 0.0f;
    float rel_accum_y_ = 0.0f;

    std::unordered_set<unsigned int> pressed_keys_;
    std::unordered_set<unsigned int> pressed_buttons_;
};

} // namespace novadesk
