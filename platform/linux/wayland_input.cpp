#include "wayland_input.hpp"
#include "../../core/keycodes.hpp"

#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <linux/input-event-codes.h>
#include <linux/uinput.h>
#include <sys/ioctl.h>
#include <unistd.h>

namespace novadesk {

int32_t ragudesk_button_to_evdev(uint8_t button) {
    switch (button) {
        case 1: return BTN_LEFT;
        case 2: return BTN_MIDDLE;
        case 3: return BTN_RIGHT;
        case 4: return BTN_SIDE;
        case 5: return BTN_EXTRA;
        default: return BTN_LEFT;
    }
}

int32_t wayland_portal_wheel_steps(float& accum, float delta, bool invert_sign) {
    accum += delta;
    int32_t steps = static_cast<int32_t>(std::trunc(accum));
    if (steps == 0) return 0;
    accum -= static_cast<float>(steps);
    return invert_sign ? -steps : steps;
}

WaylandInputInjector::WaylandInputInjector(std::shared_ptr<WaylandPortalSession> portal)
    : portal_(portal ? std::move(portal) : std::make_shared<WaylandPortalSession>()) {}

WaylandInputInjector::~WaylandInputInjector() {
    release_all();
    std::lock_guard<std::mutex> lk(mu_);
    close_uinput_locked();
}

void WaylandInputInjector::set_display_bounds(int32_t x, int32_t y, uint32_t w, uint32_t h) {
    std::lock_guard<std::mutex> lk(mu_);
    bounds_x_ = x;
    bounds_y_ = y;
    bounds_w_ = std::max<uint32_t>(1, w);
    bounds_h_ = std::max<uint32_t>(1, h);
}

void WaylandInputInjector::emit_event(int fd, uint16_t type, uint16_t code, int32_t value) {
    if (fd < 0) return;
    input_event ev{};
    ev.type = type;
    ev.code = code;
    ev.value = value;
    ssize_t unused = ::write(fd, &ev, sizeof(ev));
    (void)unused;
}

void WaylandInputInjector::close_uinput_locked() {
    if (uinput_kbd_rel_fd_ >= 0) {
        ::ioctl(uinput_kbd_rel_fd_, UI_DEV_DESTROY);
        ::close(uinput_kbd_rel_fd_);
        uinput_kbd_rel_fd_ = -1;
    }
    if (uinput_abs_fd_ >= 0) {
        ::ioctl(uinput_abs_fd_, UI_DEV_DESTROY);
        ::close(uinput_abs_fd_);
        uinput_abs_fd_ = -1;
    }
}

bool WaylandInputInjector::ensure_uinput_locked() {
    if (uinput_kbd_rel_fd_ >= 0 && uinput_abs_fd_ >= 0) return true;
    if (uinput_failed_) return false;

    // Device 1: Keyboard + Relative Mouse + Wheel (clean libinput classification)
    int kbd_fd = ::open("/dev/uinput", O_WRONLY | O_NONBLOCK);
    if (kbd_fd < 0) {
        uinput_failed_ = true;
        std::cerr << "[WaylandInput] Cannot open /dev/uinput (" << std::strerror(errno)
                  << "). On wlroots/Hyprland/Sway, run: sudo bash scripts/setup_wayland_uinput.sh"
                  << std::endl;
        return false;
    }

    ::ioctl(kbd_fd, UI_SET_EVBIT, EV_KEY);
    ::ioctl(kbd_fd, UI_SET_EVBIT, EV_REL);
    ::ioctl(kbd_fd, UI_SET_EVBIT, EV_SYN);
    for (int code = 1; code <= 248; ++code) {
        ::ioctl(kbd_fd, UI_SET_KEYBIT, code);
    }
    for (int btn : {BTN_LEFT, BTN_RIGHT, BTN_MIDDLE, BTN_SIDE, BTN_EXTRA}) {
        ::ioctl(kbd_fd, UI_SET_KEYBIT, btn);
    }
    ::ioctl(kbd_fd, UI_SET_RELBIT, REL_X);
    ::ioctl(kbd_fd, UI_SET_RELBIT, REL_Y);
    ::ioctl(kbd_fd, UI_SET_RELBIT, REL_WHEEL);
    ::ioctl(kbd_fd, UI_SET_RELBIT, REL_HWHEEL);

    uinput_setup kbd_setup{};
    kbd_setup.id.bustype = BUS_USB;
    kbd_setup.id.vendor = 0x1D6B;
    kbd_setup.id.product = 0x5241;
    kbd_setup.id.version = 1;
    std::snprintf(kbd_setup.name, sizeof(kbd_setup.name), "RaguDesk Virtual Input");
    if (::ioctl(kbd_fd, UI_DEV_SETUP, &kbd_setup) < 0 || ::ioctl(kbd_fd, UI_DEV_CREATE) < 0) {
        ::close(kbd_fd);
        uinput_failed_ = true;
        return false;
    }

    // Device 2: Separate EV_ABS Pointer (0..65535)
    int abs_fd = ::open("/dev/uinput", O_WRONLY | O_NONBLOCK);
    if (abs_fd < 0) {
        ::ioctl(kbd_fd, UI_DEV_DESTROY);
        ::close(kbd_fd);
        uinput_failed_ = true;
        return false;
    }

    ::ioctl(abs_fd, UI_SET_EVBIT, EV_KEY);
    ::ioctl(abs_fd, UI_SET_EVBIT, EV_ABS);
    ::ioctl(abs_fd, UI_SET_EVBIT, EV_SYN);
    for (int btn : {BTN_LEFT, BTN_RIGHT, BTN_MIDDLE, BTN_SIDE, BTN_EXTRA}) {
        ::ioctl(abs_fd, UI_SET_KEYBIT, btn);
    }
    ::ioctl(abs_fd, UI_SET_ABSBIT, ABS_X);
    ::ioctl(abs_fd, UI_SET_ABSBIT, ABS_Y);

    uinput_abs_setup ax{};
    ax.code = ABS_X;
    ax.absinfo.minimum = 0;
    ax.absinfo.maximum = 65535;
    ax.absinfo.resolution = 1;
    ::ioctl(abs_fd, UI_ABS_SETUP, &ax);

    uinput_abs_setup ay{};
    ay.code = ABS_Y;
    ay.absinfo.minimum = 0;
    ay.absinfo.maximum = 65535;
    ay.absinfo.resolution = 1;
    ::ioctl(abs_fd, UI_ABS_SETUP, &ay);

    uinput_setup abs_setup{};
    abs_setup.id.bustype = BUS_USB;
    abs_setup.id.vendor = 0x1D6B;
    abs_setup.id.product = 0x5242;
    abs_setup.id.version = 1;
    std::snprintf(abs_setup.name, sizeof(abs_setup.name), "RaguDesk Virtual Pointer");
    if (::ioctl(abs_fd, UI_DEV_SETUP, &abs_setup) < 0 || ::ioctl(abs_fd, UI_DEV_CREATE) < 0) {
        ::close(abs_fd);
        ::ioctl(kbd_fd, UI_DEV_DESTROY);
        ::close(kbd_fd);
        uinput_failed_ = true;
        return false;
    }

    uinput_kbd_rel_fd_ = kbd_fd;
    uinput_abs_fd_ = abs_fd;
    return true;
}

void WaylandInputInjector::inject_mouse_move(float x, float y, bool relative) {
    if (portal_ && portal_->has_portal_pointer()) {
        if (relative) {
            portal_->notify_pointer_motion(static_cast<double>(x), static_cast<double>(y));
        } else {
            auto st = portal_->active_stream(0);
            uint32_t w = 1920, h = 1080;
            {
                std::lock_guard<std::mutex> lk(mu_);
                w = st.width ? st.width : bounds_w_;
                h = st.height ? st.height : bounds_h_;
            }
            float nx = std::clamp(x, 0.0f, 1.0f);
            float ny = std::clamp(y, 0.0f, 1.0f);
            double px = static_cast<double>(nx) * static_cast<double>(w > 1 ? w - 1 : 1);
            double py = static_cast<double>(ny) * static_cast<double>(h > 1 ? h - 1 : 1);
            portal_->notify_pointer_motion_absolute(st.node_id, px, py);
        }
        return;
    }

    std::lock_guard<std::mutex> lk(mu_);
    if (!ensure_uinput_locked()) return;
    if (relative) {
        int32_t dx = static_cast<int32_t>(std::lround(x));
        int32_t dy = static_cast<int32_t>(std::lround(y));
        if (dx != 0 || dy != 0) {
            if (dx != 0) emit_event(uinput_kbd_rel_fd_, EV_REL, REL_X, dx);
            if (dy != 0) emit_event(uinput_kbd_rel_fd_, EV_REL, REL_Y, dy);
            emit_event(uinput_kbd_rel_fd_, EV_SYN, SYN_REPORT, 0);
        }
    } else {
        float nx = std::clamp(x, 0.0f, 1.0f);
        float ny = std::clamp(y, 0.0f, 1.0f);
        int32_t ax = static_cast<int32_t>(std::lround(nx * 65535.0f));
        int32_t ay = static_cast<int32_t>(std::lround(ny * 65535.0f));
        emit_event(uinput_abs_fd_, EV_ABS, ABS_X, ax);
        emit_event(uinput_abs_fd_, EV_ABS, ABS_Y, ay);
        emit_event(uinput_abs_fd_, EV_SYN, SYN_REPORT, 0);
    }
}

void WaylandInputInjector::inject_mouse_button(uint8_t button, bool down, float norm_x, float norm_y) {
    int32_t ev_btn = ragudesk_button_to_evdev(button);

    if (portal_ && portal_->has_portal_pointer()) {
        if (norm_x >= 0.0f && norm_y >= 0.0f) {
            auto st = portal_->active_stream(0);
            uint32_t w = 1920, h = 1080;
            {
                std::lock_guard<std::mutex> lk(mu_);
                w = st.width ? st.width : bounds_w_;
                h = st.height ? st.height : bounds_h_;
            }
            double px = std::clamp(norm_x, 0.0f, 1.0f) * static_cast<double>(w > 1 ? w - 1 : 1);
            double py = std::clamp(norm_y, 0.0f, 1.0f) * static_cast<double>(h > 1 ? h - 1 : 1);
            portal_->notify_pointer_motion_absolute(st.node_id, px, py);
        }
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (down) pressed_buttons_.insert(ev_btn);
            else pressed_buttons_.erase(ev_btn);
        }
        portal_->notify_pointer_button(ev_btn, down ? 1u : 0u);
        return;
    }

    std::lock_guard<std::mutex> lk(mu_);
    if (!ensure_uinput_locked()) return;
    if (norm_x >= 0.0f && norm_y >= 0.0f) {
        int32_t ax = static_cast<int32_t>(std::lround(std::clamp(norm_x, 0.0f, 1.0f) * 65535.0f));
        int32_t ay = static_cast<int32_t>(std::lround(std::clamp(norm_y, 0.0f, 1.0f) * 65535.0f));
        emit_event(uinput_abs_fd_, EV_ABS, ABS_X, ax);
        emit_event(uinput_abs_fd_, EV_ABS, ABS_Y, ay);
    }
    emit_event(uinput_abs_fd_, EV_KEY, static_cast<uint16_t>(ev_btn), down ? 1 : 0);
    emit_event(uinput_abs_fd_, EV_SYN, SYN_REPORT, 0);
    if (down) pressed_buttons_.insert(ev_btn);
    else pressed_buttons_.erase(ev_btn);
}

void WaylandInputInjector::inject_mouse_wheel(float dx, float dy) {
    bool use_portal = (portal_ && portal_->has_portal_pointer());

    std::lock_guard<std::mutex> lk(mu_);
    if (use_portal) {
        // Portal Vertical Axis: + is scroll DOWN, - is scroll UP
        int32_t vsteps = wayland_portal_wheel_steps(wheel_accum_y_, dy, true);
        int32_t hsteps = wayland_portal_wheel_steps(wheel_accum_x_, dx, false);
        if (vsteps != 0) portal_->notify_pointer_axis_discrete(0u, vsteps);
        if (hsteps != 0) portal_->notify_pointer_axis_discrete(1u, hsteps);
        return;
    }

    if (!ensure_uinput_locked()) return;
    int32_t vsteps = wayland_portal_wheel_steps(wheel_accum_y_, dy, false);
    int32_t hsteps = wayland_portal_wheel_steps(wheel_accum_x_, dx, false);
    if (vsteps != 0) emit_event(uinput_kbd_rel_fd_, EV_REL, REL_WHEEL, vsteps);
    if (hsteps != 0) emit_event(uinput_kbd_rel_fd_, EV_REL, REL_HWHEEL, hsteps);
    if (vsteps != 0 || hsteps != 0) {
        emit_event(uinput_kbd_rel_fd_, EV_SYN, SYN_REPORT, 0);
    }
}

void WaylandInputInjector::inject_key(uint16_t hid_code, bool down, uint16_t) {
    uint16_t evdev = hid_to_linux_evdev(hid_code);
    if (evdev == 0) return;

    if (portal_ && portal_->has_portal_keyboard()) {
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (down) pressed_keys_.insert(evdev);
            else pressed_keys_.erase(evdev);
        }
        portal_->notify_keyboard_keycode(static_cast<int32_t>(evdev), down ? 1u : 0u);
        return;
    }

    std::lock_guard<std::mutex> lk(mu_);
    if (!ensure_uinput_locked()) return;
    emit_event(uinput_kbd_rel_fd_, EV_KEY, evdev, down ? 1 : 0);
    emit_event(uinput_kbd_rel_fd_, EV_SYN, SYN_REPORT, 0);
    if (down) pressed_keys_.insert(evdev);
    else pressed_keys_.erase(evdev);
}

void WaylandInputInjector::release_all() {
    std::unordered_set<int32_t> keys;
    std::unordered_set<int32_t> btns;
    int abs_fd = -1;
    int kbd_fd = -1;
    {
        std::lock_guard<std::mutex> lk(mu_);
        keys.swap(pressed_keys_);
        btns.swap(pressed_buttons_);
        abs_fd = uinput_abs_fd_;
        kbd_fd = uinput_kbd_rel_fd_;
    }

    if (portal_ && portal_->has_portal_keyboard()) {
        for (int32_t k : keys) portal_->notify_keyboard_keycode(k, 0u);
    } else if (kbd_fd >= 0) {
        std::lock_guard<std::mutex> lk(mu_);
        for (int32_t k : keys) emit_event(uinput_kbd_rel_fd_, EV_KEY, static_cast<uint16_t>(k), 0);
        if (!keys.empty()) emit_event(uinput_kbd_rel_fd_, EV_SYN, SYN_REPORT, 0);
    }

    if (portal_ && portal_->has_portal_pointer()) {
        for (int32_t b : btns) portal_->notify_pointer_button(b, 0u);
    } else if (abs_fd >= 0) {
        std::lock_guard<std::mutex> lk(mu_);
        for (int32_t b : btns) emit_event(uinput_abs_fd_, EV_KEY, static_cast<uint16_t>(b), 0);
        if (!btns.empty()) emit_event(uinput_abs_fd_, EV_SYN, SYN_REPORT, 0);
    }
}

} // namespace novadesk
