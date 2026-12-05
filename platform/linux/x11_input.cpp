#include "x11_input.hpp"
#include "x11_capture.hpp"
#include "../../core/keycodes.hpp"

#include <X11/extensions/XTest.h>
#include <algorithm>
#include <cmath>

namespace novadesk {

X11InputInjector::X11InputInjector() {
    ensure_x11_threads();
    dpy_ = XOpenDisplay(nullptr);
    if (dpy_) {
        int scr = DefaultScreen(dpy_);
        bounds_w_ = static_cast<uint32_t>(DisplayWidth(dpy_, scr));
        bounds_h_ = static_cast<uint32_t>(DisplayHeight(dpy_, scr));
    }
}

X11InputInjector::~X11InputInjector() {
    release_all();
    std::lock_guard<std::mutex> lk(mu_);
    if (dpy_) {
        XCloseDisplay(dpy_);
        dpy_ = nullptr;
    }
}

void X11InputInjector::set_display_bounds(int32_t x, int32_t y, uint32_t w, uint32_t h) {
    std::lock_guard<std::mutex> lk(mu_);
    bounds_x_ = x;
    bounds_y_ = y;
    bounds_w_ = std::max<uint32_t>(1, w);
    bounds_h_ = std::max<uint32_t>(1, h);
}

unsigned int X11InputInjector::map_button(uint8_t btn) const {
    switch (btn) {
        case 1: return 1; // Left
        case 2: return 2; // Middle
        case 3: return 3; // Right
        case 4: return 8; // Back
        case 5: return 9; // Forward
        default: return 1;
    }
}

void X11InputInjector::inject_mouse_move(float x, float y, bool relative) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!dpy_) return;
    if (relative) {
        rel_accum_x_ += x;
        rel_accum_y_ += y;
        int dx = static_cast<int>(std::trunc(rel_accum_x_));
        int dy = static_cast<int>(std::trunc(rel_accum_y_));
        if (dx != 0 || dy != 0) {
            rel_accum_x_ -= static_cast<float>(dx);
            rel_accum_y_ -= static_cast<float>(dy);
            XTestFakeRelativeMotionEvent(dpy_, dx, dy, CurrentTime);
            XFlush(dpy_);
        }
    } else {
        float nx = std::clamp(x, 0.0f, 1.0f);
        float ny = std::clamp(y, 0.0f, 1.0f);
        int px = bounds_x_ + static_cast<int>(std::lround(nx * static_cast<float>(bounds_w_ - 1)));
        int py = bounds_y_ + static_cast<int>(std::lround(ny * static_cast<float>(bounds_h_ - 1)));
        XTestFakeMotionEvent(dpy_, DefaultScreen(dpy_), px, py, CurrentTime);
        XFlush(dpy_);
    }
}

void X11InputInjector::inject_mouse_button(uint8_t button, bool down, float norm_x, float norm_y) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!dpy_) return;
    if (norm_x >= 0.0f && norm_y >= 0.0f) {
        float nx = std::clamp(norm_x, 0.0f, 1.0f);
        float ny = std::clamp(norm_y, 0.0f, 1.0f);
        int px = bounds_x_ + static_cast<int>(std::lround(nx * static_cast<float>(bounds_w_ - 1)));
        int py = bounds_y_ + static_cast<int>(std::lround(ny * static_cast<float>(bounds_h_ - 1)));
        XTestFakeMotionEvent(dpy_, DefaultScreen(dpy_), px, py, CurrentTime);
    }
    unsigned int xb = map_button(button);
    XTestFakeButtonEvent(dpy_, xb, down ? True : False, CurrentTime);
    if (down) pressed_buttons_.insert(xb);
    else pressed_buttons_.erase(xb);
    XFlush(dpy_);
}

void X11InputInjector::inject_mouse_wheel(float dx, float dy) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!dpy_) return;
    wheel_accum_y_ += dy;
    wheel_accum_x_ += dx;

    while (wheel_accum_y_ >= 1.0f) {
        XTestFakeButtonEvent(dpy_, 4, True, CurrentTime);
        XTestFakeButtonEvent(dpy_, 4, False, CurrentTime);
        wheel_accum_y_ -= 1.0f;
    }
    while (wheel_accum_y_ <= -1.0f) {
        XTestFakeButtonEvent(dpy_, 5, True, CurrentTime);
        XTestFakeButtonEvent(dpy_, 5, False, CurrentTime);
        wheel_accum_y_ += 1.0f;
    }
    while (wheel_accum_x_ >= 1.0f) {
        XTestFakeButtonEvent(dpy_, 7, True, CurrentTime);
        XTestFakeButtonEvent(dpy_, 7, False, CurrentTime);
        wheel_accum_x_ -= 1.0f;
    }
    while (wheel_accum_x_ <= -1.0f) {
        XTestFakeButtonEvent(dpy_, 6, True, CurrentTime);
        XTestFakeButtonEvent(dpy_, 6, False, CurrentTime);
        wheel_accum_x_ += 1.0f;
    }
    XFlush(dpy_);
}

void X11InputInjector::inject_key(uint16_t hid_code, bool down, uint16_t) {
    std::lock_guard<std::mutex> lk(mu_);
    if (!dpy_) return;
    uint16_t evdev = hid_to_linux_evdev(hid_code);
    if (evdev == 0) return;
    unsigned int xk = static_cast<unsigned int>(evdev + 8);
    XTestFakeKeyEvent(dpy_, xk, down ? True : False, CurrentTime);
    if (down) pressed_keys_.insert(xk);
    else pressed_keys_.erase(xk);
    XFlush(dpy_);
}

void X11InputInjector::release_all() {
    std::lock_guard<std::mutex> lk(mu_);
    if (!dpy_) return;
    for (unsigned int xk : pressed_keys_) {
        XTestFakeKeyEvent(dpy_, xk, False, CurrentTime);
    }
    for (unsigned int xb : pressed_buttons_) {
        XTestFakeButtonEvent(dpy_, xb, False, CurrentTime);
    }
    pressed_keys_.clear();
    pressed_buttons_.clear();
    rel_accum_x_ = 0.0f;
    rel_accum_y_ = 0.0f;
    XFlush(dpy_);
}

} // namespace novadesk
