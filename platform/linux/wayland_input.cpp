#include "wayland_input.hpp"
#include "x11_capture.hpp"
#include "../../core/keycodes.hpp"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <iostream>
#include <linux/input-event-codes.h>
#include <linux/uinput.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <thread>
#include <unistd.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>

extern "C" {
#include <X11/extensions/XTest.h>
}

namespace novadesk {

namespace {

uint32_t monotonic_ms() {
    auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<uint32_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
}

// Inline wl_interface definitions for wlr-virtual-pointer-unstable-v1 (v2)
// and zwp_virtual_keyboard_v1 (v1) so no external wayland-scanner headers are needed.
const wl_interface* kWlrVpNullTypes[5] = {
    nullptr, nullptr, nullptr, nullptr, nullptr
};

const wl_message kWlrVpRequests[9] = {
    {"motion", "uff", kWlrVpNullTypes},
    {"motion_absolute", "uuuuu", kWlrVpNullTypes},
    {"button", "uuu", kWlrVpNullTypes},
    {"axis", "uuf", kWlrVpNullTypes},
    {"frame", "", kWlrVpNullTypes},
    {"axis_source", "u", kWlrVpNullTypes},
    {"axis_stop", "uu", kWlrVpNullTypes},
    {"axis_discrete", "uufi", kWlrVpNullTypes},
    {"destroy", "", kWlrVpNullTypes},
};

const wl_interface kWlrVpInterface = {
    "zwlr_virtual_pointer_v1", 2,
    9, kWlrVpRequests,
    0, nullptr
};

const wl_interface* kCreateVpTypes[2] = {
    &wl_seat_interface, &kWlrVpInterface
};
const wl_interface* kCreateVpWithOutputTypes[3] = {
    &wl_seat_interface, &wl_output_interface, &kWlrVpInterface
};

const wl_message kWlrVpMgrRequests[3] = {
    {"create_virtual_pointer", "?on", kCreateVpTypes},
    {"destroy", "", kWlrVpNullTypes},
    {"create_virtual_pointer_with_output", "2?o?on", kCreateVpWithOutputTypes},
};

const wl_interface kWlrVpMgrInterface = {
    "zwlr_virtual_pointer_manager_v1", 2,
    3, kWlrVpMgrRequests,
    0, nullptr
};

const wl_message kZwpVkRequests[4] = {
    {"keymap", "uhu", kWlrVpNullTypes},
    {"key", "uuu", kWlrVpNullTypes},
    {"modifiers", "uuuu", kWlrVpNullTypes},
    {"destroy", "", kWlrVpNullTypes},
};

const wl_interface kZwpVkInterface = {
    "zwp_virtual_keyboard_v1", 1,
    4, kZwpVkRequests,
    0, nullptr
};

const wl_interface* kCreateVkTypes[2] = {
    &wl_seat_interface, &kZwpVkInterface
};

const wl_message kZwpVkMgrRequests[1] = {
    {"create_virtual_keyboard", "on", kCreateVkTypes},
};

const wl_interface kZwpVkMgrInterface = {
    "zwp_virtual_keyboard_manager_v1", 1,
    1, kZwpVkMgrRequests,
    0, nullptr
};

void on_wlr_reg_global(void* data, wl_registry*, uint32_t name,
                       const char* interface, uint32_t version) {
    auto* self = static_cast<WaylandInputInjector*>(data);
    if (self) self->on_wlr_global(name, interface, version);
}

void on_wlr_reg_remove(void*, wl_registry*, uint32_t) {}

const wl_registry_listener kWlrRegListener = {
    on_wlr_reg_global,
    on_wlr_reg_remove,
};

} // namespace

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

int32_t wayland_rel_mouse_steps(float& accum, float delta) {
    accum += delta;
    int32_t steps = static_cast<int32_t>(std::trunc(accum));
    if (steps == 0) return 0;
    accum -= static_cast<float>(steps);
    return steps;
}

bool is_valid_virtual_keyboard_key(int code) {
    if (code < 1 || code > 246) return false;
    switch (code) {
        case KEY_POWER:     // 116
        case KEY_SLEEP:     // 142
        case KEY_WAKEUP:    // 143
        case KEY_BLUETOOTH: // 237 -> binds rfkill-input
        case KEY_WLAN:      // 238 -> binds rfkill-input
        case KEY_UWB:       // 239 -> binds rfkill-input
        case KEY_WWAN:      // 246 -> binds rfkill-input
            return false;
        default:
            return true;
    }
}

WaylandInputInjector::WaylandInputInjector(std::shared_ptr<WaylandPortalSession> portal)
    : portal_(portal ? std::move(portal) : std::make_shared<WaylandPortalSession>()) {}

WaylandInputInjector::~WaylandInputInjector() {
    release_all();
    std::lock_guard<std::mutex> lk(mu_);
    close_xwayland_locked();
    close_wlr_locked();
    close_uinput_locked();
}

void WaylandInputInjector::on_wlr_global(uint32_t name, const char* interface, uint32_t version) {
    if (!interface) return;
    if (std::strcmp(interface, wl_seat_interface.name) == 0 && wlr_seat_name_ == 0) {
        wlr_seat_name_ = name;
        wlr_seat_ver_ = std::min<uint32_t>(version, 1u);
    } else if (std::strcmp(interface, kWlrVpMgrInterface.name) == 0) {
        wlr_vp_mgr_name_ = name;
        wlr_vp_mgr_ver_ = std::min<uint32_t>(version, 2u);
    } else if (std::strcmp(interface, kZwpVkMgrInterface.name) == 0) {
        wlr_vk_mgr_name_ = name;
        wlr_vk_mgr_ver_ = std::min<uint32_t>(version, 1u);
    }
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

void WaylandInputInjector::close_xwayland_locked() {
    if (xwayland_dpy_) {
        XCloseDisplay(static_cast<Display*>(xwayland_dpy_));
        xwayland_dpy_ = nullptr;
    }
    xwayland_xtest_ok_ = false;
}

void WaylandInputInjector::ensure_xwayland_locked() {
    if (xwayland_checked_) return;
    xwayland_checked_ = true;

    std::string disp_name;
    Display* xd = open_live_x11_display(&disp_name);
    if (!xd) return;

    int ev_base = 0, err_base = 0, maj = 0, min = 0;
    if (XTestQueryExtension(xd, &ev_base, &err_base, &maj, &min)) {
        xwayland_dpy_ = xd;
        xwayland_xtest_ok_ = true;
        std::cout << "[WaylandInput] XWayland XTest keyboard fast-path ready on DISPLAY="
                  << disp_name << std::endl;
    } else {
        XCloseDisplay(xd);
    }
}

bool WaylandInputInjector::try_xwayland_key_locked(uint16_t evdev, bool down, unsigned long* out_focus) {
    ensure_xwayland_locked();
    if (!xwayland_dpy_ || !xwayland_xtest_ok_) return false;

    Display* xd = static_cast<Display*>(xwayland_dpy_);
    Window focus_win = None;
    int revert_to = 0;
    XGetInputFocus(xd, &focus_win, &revert_to);
    if (out_focus) *out_focus = static_cast<unsigned long>(focus_win);

    bool was_xtest_pressed = (!down && pressed_xtest_keys_.count(static_cast<int32_t>(evdev)) > 0);
    bool xwayland_focused = (focus_win != None && focus_win != PointerRoot);
    if (!xwayland_focused && !was_xtest_pressed) {
        return false;
    }

    unsigned int xk = static_cast<unsigned int>(evdev + 8);
    XTestFakeKeyEvent(xd, xk, down ? True : False, CurrentTime);
    XFlush(xd);
    if (down) pressed_xtest_keys_.insert(static_cast<int32_t>(evdev));
    else pressed_xtest_keys_.erase(static_cast<int32_t>(evdev));
    return true;
}

void WaylandInputInjector::close_wlr_locked() {
    if (wlr_vk_) {
        wl_proxy_marshal_flags(wlr_vk_, 3 /* destroy */, nullptr,
                               wl_proxy_get_version(wlr_vk_), WL_MARSHAL_FLAG_DESTROY);
        wlr_vk_ = nullptr;
    }
    if (wlr_vk_mgr_) {
        wl_proxy_destroy(wlr_vk_mgr_);
        wlr_vk_mgr_ = nullptr;
    }
    if (xkb_state_) {
        xkb_state_unref(xkb_state_);
        xkb_state_ = nullptr;
    }
    if (xkb_keymap_) {
        xkb_keymap_unref(xkb_keymap_);
        xkb_keymap_ = nullptr;
    }
    if (xkb_ctx_) {
        xkb_context_unref(xkb_ctx_);
        xkb_ctx_ = nullptr;
    }
    if (wlr_vp_) {
        wl_proxy_marshal_flags(wlr_vp_, 8 /* destroy */, nullptr,
                               wl_proxy_get_version(wlr_vp_), WL_MARSHAL_FLAG_DESTROY);
        wlr_vp_ = nullptr;
    }
    if (wlr_vp_mgr_) {
        wl_proxy_marshal_flags(wlr_vp_mgr_, 1 /* destroy */, nullptr,
                               wl_proxy_get_version(wlr_vp_mgr_), WL_MARSHAL_FLAG_DESTROY);
        wlr_vp_mgr_ = nullptr;
    }
    if (wlr_seat_) {
        wl_seat_destroy(wlr_seat_);
        wlr_seat_ = nullptr;
    }
    if (wlr_reg_) {
        wl_registry_destroy(wlr_reg_);
        wlr_reg_ = nullptr;
    }
    if (wlr_dpy_) {
        wl_display_disconnect(wlr_dpy_);
        wlr_dpy_ = nullptr;
    }
    wlr_seat_name_ = 0;
    wlr_seat_ver_ = 0;
    wlr_vp_mgr_name_ = 0;
    wlr_vp_mgr_ver_ = 0;
    wlr_vk_mgr_name_ = 0;
    wlr_vk_mgr_ver_ = 0;
}

void WaylandInputInjector::drain_wlr_events_locked() {
    if (!wlr_dpy_) return;
    while (wl_display_prepare_read(wlr_dpy_) != 0) {
        wl_display_dispatch_pending(wlr_dpy_);
    }
    struct pollfd pfd{ wl_display_get_fd(wlr_dpy_), POLLIN, 0 };
    if (::poll(&pfd, 1, 0) > 0 && (pfd.revents & POLLIN)) {
        wl_display_read_events(wlr_dpy_);
        wl_display_dispatch_pending(wlr_dpy_);
    } else {
        wl_display_cancel_read(wlr_dpy_);
    }
}

bool WaylandInputInjector::ensure_wlr_connection_locked() {
    if (wlr_dpy_) {
        drain_wlr_events_locked();
        if (wl_display_get_error(wlr_dpy_) == 0) {
            return true;
        }
        close_wlr_locked();
        wlr_vp_checked_ = false;
        wlr_vk_checked_ = false;
    }

    wlr_dpy_ = wl_display_connect(nullptr);
    if (!wlr_dpy_) {
        return false;
    }

    wlr_reg_ = wl_display_get_registry(wlr_dpy_);
    if (!wlr_reg_) {
        close_wlr_locked();
        return false;
    }

    wl_registry_add_listener(wlr_reg_, &kWlrRegListener, this);
    if (wl_display_roundtrip(wlr_dpy_) < 0 || wl_display_get_error(wlr_dpy_) != 0) {
        close_wlr_locked();
        return false;
    }

    if (wlr_seat_name_ != 0 && wlr_seat_ver_ != 0) {
        wlr_seat_ = static_cast<wl_seat*>(
            wl_registry_bind(wlr_reg_, wlr_seat_name_, &wl_seat_interface, wlr_seat_ver_));
    }
    return true;
}

bool WaylandInputInjector::ensure_wlr_pointer_locked() {
    if (wlr_vp_ && ensure_wlr_connection_locked()) {
        return true;
    }
    if (wlr_vp_checked_) return false;
    wlr_vp_checked_ = true;

    if (!ensure_wlr_connection_locked() || wlr_vp_mgr_name_ == 0 || wlr_vp_mgr_ver_ == 0) {
        return false;
    }

    wlr_vp_mgr_ = static_cast<wl_proxy*>(
        wl_registry_bind(wlr_reg_, wlr_vp_mgr_name_, &kWlrVpMgrInterface, wlr_vp_mgr_ver_));
    if (!wlr_vp_mgr_) {
        return false;
    }

    wlr_vp_ = wl_proxy_marshal_flags(
        wlr_vp_mgr_, 0 /* create_virtual_pointer */,
        &kWlrVpInterface, wlr_vp_mgr_ver_, 0, wlr_seat_, nullptr);
    if (!wlr_vp_ || wl_display_roundtrip(wlr_dpy_) < 0 || wl_display_get_error(wlr_dpy_) != 0) {
        if (wlr_vp_) {
            wl_proxy_destroy(wlr_vp_);
            wlr_vp_ = nullptr;
        }
        return false;
    }

    std::cout << "[WaylandInput] Using native wlroots zwlr_virtual_pointer_v1 "
                 "(zero js0, sub-pixel gaming pointer)"
              << std::endl;
    return true;
}

bool WaylandInputInjector::ensure_wlr_keyboard_locked() {
    if (wlr_vk_ && xkb_state_ && ensure_wlr_connection_locked()) {
        return true;
    }
    if (wlr_vk_checked_) return false;
    wlr_vk_checked_ = true;

    if (!ensure_wlr_connection_locked() || !wlr_seat_ ||
        wlr_vk_mgr_name_ == 0 || wlr_vk_mgr_ver_ == 0) {
        return false;
    }

    wlr_vk_mgr_ = static_cast<wl_proxy*>(
        wl_registry_bind(wlr_reg_, wlr_vk_mgr_name_, &kZwpVkMgrInterface, wlr_vk_mgr_ver_));
    if (!wlr_vk_mgr_) {
        return false;
    }

    wlr_vk_ = wl_proxy_marshal_flags(
        wlr_vk_mgr_, 0 /* create_virtual_keyboard */,
        &kZwpVkInterface, wlr_vk_mgr_ver_, 0, wlr_seat_, nullptr);
    if (!wlr_vk_) {
        return false;
    }

    xkb_ctx_ = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    if (xkb_ctx_) {
        xkb_keymap_ = xkb_keymap_new_from_names(xkb_ctx_, nullptr, XKB_KEYMAP_COMPILE_NO_FLAGS);
    }
    if (xkb_keymap_) {
        xkb_state_ = xkb_state_new(xkb_keymap_);
    }
    char* km_str = xkb_keymap_
        ? xkb_keymap_get_as_string(xkb_keymap_, XKB_KEYMAP_FORMAT_TEXT_V1)
        : nullptr;
    if (!xkb_state_ || !km_str) {
        if (km_str) std::free(km_str);
        if (wlr_vk_) { wl_proxy_destroy(wlr_vk_); wlr_vk_ = nullptr; }
        return false;
    }

    size_t km_size = std::strlen(km_str) + 1;
    int fd = ::memfd_create("ragudesk-xkb", MFD_CLOEXEC);
    bool wrote_ok = false;
    if (fd >= 0) {
        size_t off = 0;
        while (off < km_size) {
            ssize_t w = ::write(fd, km_str + off, km_size - off);
            if (w <= 0) break;
            off += static_cast<size_t>(w);
        }
        wrote_ok = (off == km_size) && (::lseek(fd, 0, SEEK_SET) == 0);
    }
    std::free(km_str);

    if (!wrote_ok) {
        if (fd >= 0) ::close(fd);
        if (wlr_vk_) { wl_proxy_destroy(wlr_vk_); wlr_vk_ = nullptr; }
        return false;
    }

    wl_proxy_marshal_flags(
        wlr_vk_, 0 /* keymap */, nullptr, wlr_vk_mgr_ver_, 0,
        1u /* WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1 */, fd, static_cast<uint32_t>(km_size));
    bool ok = (wl_display_roundtrip(wlr_dpy_) >= 0 && wl_display_get_error(wlr_dpy_) == 0);
    ::close(fd);

    if (!ok) {
        if (wlr_vk_) { wl_proxy_destroy(wlr_vk_); wlr_vk_ = nullptr; }
        return false;
    }

    std::cout << "[WaylandInput] Using native wlroots zwp_virtual_keyboard_v1 "
                 "(compositor-native XKB keyboard)"
              << std::endl;
    return true;
}

void WaylandInputInjector::close_uinput_locked() {
    if (uinput_kbd_fd_ >= 0) {
        ::ioctl(uinput_kbd_fd_, UI_DEV_DESTROY);
        ::close(uinput_kbd_fd_);
        uinput_kbd_fd_ = -1;
    }
    if (uinput_mouse_fd_ >= 0) {
        ::ioctl(uinput_mouse_fd_, UI_DEV_DESTROY);
        ::close(uinput_mouse_fd_);
        uinput_mouse_fd_ = -1;
    }
    if (uinput_abs_fd_ >= 0) {
        ::ioctl(uinput_abs_fd_, UI_DEV_DESTROY);
        ::close(uinput_abs_fd_);
        uinput_abs_fd_ = -1;
    }
}

bool WaylandInputInjector::ensure_uinput_kbd_locked() {
    if (uinput_kbd_fd_ >= 0) return true;
    if (uinput_kbd_failed_) return false;

    int kbd_fd = ::open("/dev/uinput", O_WRONLY | O_NONBLOCK);
    if (kbd_fd < 0) {
        uinput_kbd_failed_ = true;
        std::cerr << "[WaylandInput] Cannot open /dev/uinput (" << std::strerror(errno)
                  << "). On wlroots/Hyprland/Sway, run: sudo bash scripts/setup_wayland_uinput.sh"
                  << std::endl;
        return false;
    }

    ::ioctl(kbd_fd, UI_SET_EVBIT, EV_KEY);
    ::ioctl(kbd_fd, UI_SET_EVBIT, EV_MSC);
    ::ioctl(kbd_fd, UI_SET_EVBIT, EV_REP);
    ::ioctl(kbd_fd, UI_SET_EVBIT, EV_SYN);
    ::ioctl(kbd_fd, UI_SET_MSCBIT, MSC_SCAN);
    for (int code = 1; code <= 246; ++code) {
        if (is_valid_virtual_keyboard_key(code)) {
            ::ioctl(kbd_fd, UI_SET_KEYBIT, code);
        }
    }

    uinput_setup kbd_setup{};
    kbd_setup.id.bustype = BUS_USB;
    kbd_setup.id.vendor = 0x1D6B;
    kbd_setup.id.product = 0x5241;
    kbd_setup.id.version = 2;
    std::snprintf(kbd_setup.name, sizeof(kbd_setup.name), "RaguDesk Virtual Keyboard");
    if (::ioctl(kbd_fd, UI_DEV_SETUP, &kbd_setup) < 0 || ::ioctl(kbd_fd, UI_DEV_CREATE) < 0) {
        ::close(kbd_fd);
        uinput_kbd_failed_ = true;
        return false;
    }

    uinput_kbd_fd_ = kbd_fd;
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    return true;
}

bool WaylandInputInjector::ensure_uinput_mouse_locked() {
    if (uinput_mouse_fd_ >= 0) return true;
    if (uinput_mouse_failed_) return false;

    int mouse_fd = ::open("/dev/uinput", O_WRONLY | O_NONBLOCK);
    if (mouse_fd < 0) {
        uinput_mouse_failed_ = true;
        return false;
    }

    ::ioctl(mouse_fd, UI_SET_EVBIT, EV_KEY);
    ::ioctl(mouse_fd, UI_SET_EVBIT, EV_REL);
    ::ioctl(mouse_fd, UI_SET_EVBIT, EV_SYN);
    for (int btn : {BTN_LEFT, BTN_RIGHT, BTN_MIDDLE, BTN_SIDE, BTN_EXTRA}) {
        ::ioctl(mouse_fd, UI_SET_KEYBIT, btn);
    }
    ::ioctl(mouse_fd, UI_SET_RELBIT, REL_X);
    ::ioctl(mouse_fd, UI_SET_RELBIT, REL_Y);
    ::ioctl(mouse_fd, UI_SET_RELBIT, REL_WHEEL);
    ::ioctl(mouse_fd, UI_SET_RELBIT, REL_HWHEEL);

    uinput_setup mouse_setup{};
    mouse_setup.id.bustype = BUS_USB;
    mouse_setup.id.vendor = 0x1D6B;
    mouse_setup.id.product = 0x5243;
    mouse_setup.id.version = 2;
    std::snprintf(mouse_setup.name, sizeof(mouse_setup.name), "RaguDesk Virtual Mouse");
    if (::ioctl(mouse_fd, UI_DEV_SETUP, &mouse_setup) < 0 || ::ioctl(mouse_fd, UI_DEV_CREATE) < 0) {
        ::close(mouse_fd);
        uinput_mouse_failed_ = true;
        return false;
    }

    uinput_mouse_fd_ = mouse_fd;
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    return true;
}

bool WaylandInputInjector::ensure_uinput_abs_locked() {
    if (uinput_abs_fd_ >= 0) return true;
    if (uinput_abs_failed_) return false;

    int abs_fd = ::open("/dev/uinput", O_WRONLY | O_NONBLOCK);
    if (abs_fd < 0) {
        uinput_abs_failed_ = true;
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
    ax.absinfo.resolution = 0;
    ::ioctl(abs_fd, UI_ABS_SETUP, &ax);

    uinput_abs_setup ay{};
    ay.code = ABS_Y;
    ay.absinfo.minimum = 0;
    ay.absinfo.maximum = 65535;
    ay.absinfo.resolution = 0;
    ::ioctl(abs_fd, UI_ABS_SETUP, &ay);

    uinput_setup abs_setup{};
    abs_setup.id.bustype = BUS_USB;
    abs_setup.id.vendor = 0x1D6B;
    abs_setup.id.product = 0x5242;
    abs_setup.id.version = 2;
    std::snprintf(abs_setup.name, sizeof(abs_setup.name), "RaguDesk Virtual Pointer");
    if (::ioctl(abs_fd, UI_DEV_SETUP, &abs_setup) < 0 || ::ioctl(abs_fd, UI_DEV_CREATE) < 0) {
        ::close(abs_fd);
        uinput_abs_failed_ = true;
        return false;
    }

    uinput_abs_fd_ = abs_fd;
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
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
    if (ensure_wlr_pointer_locked()) {
        uint32_t t = monotonic_ms();
        if (relative) {
            wl_fixed_t fx = wl_fixed_from_double(static_cast<double>(x));
            wl_fixed_t fy = wl_fixed_from_double(static_cast<double>(y));
            if (fx != 0 || fy != 0) {
                wl_proxy_marshal_flags(wlr_vp_, 0 /* motion */, nullptr,
                                       wlr_vp_mgr_ver_, 0, t, fx, fy);
                wl_proxy_marshal_flags(wlr_vp_, 4 /* frame */, nullptr,
                                       wlr_vp_mgr_ver_, 0);
                wl_display_flush(wlr_dpy_);
            }
        } else {
            float nx = std::clamp(x, 0.0f, 1.0f);
            float ny = std::clamp(y, 0.0f, 1.0f);
            uint32_t ax = static_cast<uint32_t>(std::lround(nx * 65535.0f));
            uint32_t ay = static_cast<uint32_t>(std::lround(ny * 65535.0f));
            wl_proxy_marshal_flags(wlr_vp_, 1 /* motion_absolute */, nullptr,
                                   wlr_vp_mgr_ver_, 0, t, ax, ay, 65535u, 65535u);
            wl_proxy_marshal_flags(wlr_vp_, 4 /* frame */, nullptr,
                                   wlr_vp_mgr_ver_, 0);
            wl_display_flush(wlr_dpy_);
        }
        return;
    }

    // Uinput fallback
    if (relative) {
        if (!ensure_uinput_mouse_locked()) return;
        int32_t dx = wayland_rel_mouse_steps(rel_accum_x_, x);
        int32_t dy = wayland_rel_mouse_steps(rel_accum_y_, y);
        if (dx != 0 || dy != 0) {
            if (dx != 0) emit_event(uinput_mouse_fd_, EV_REL, REL_X, dx);
            if (dy != 0) emit_event(uinput_mouse_fd_, EV_REL, REL_Y, dy);
            emit_event(uinput_mouse_fd_, EV_SYN, SYN_REPORT, 0);
        }
    } else {
        if (!ensure_uinput_abs_locked()) return;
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
    if (ensure_wlr_pointer_locked()) {
        uint32_t t = monotonic_ms();
        if (norm_x >= 0.0f && norm_y >= 0.0f) {
            uint32_t ax = static_cast<uint32_t>(std::lround(std::clamp(norm_x, 0.0f, 1.0f) * 65535.0f));
            uint32_t ay = static_cast<uint32_t>(std::lround(std::clamp(norm_y, 0.0f, 1.0f) * 65535.0f));
            wl_proxy_marshal_flags(wlr_vp_, 1 /* motion_absolute */, nullptr,
                                   wlr_vp_mgr_ver_, 0, t, ax, ay, 65535u, 65535u);
        }
        wl_proxy_marshal_flags(wlr_vp_, 2 /* button */, nullptr,
                               wlr_vp_mgr_ver_, 0, t,
                               static_cast<uint32_t>(ev_btn), down ? 1u : 0u);
        wl_proxy_marshal_flags(wlr_vp_, 4 /* frame */, nullptr,
                               wlr_vp_mgr_ver_, 0);
        wl_display_flush(wlr_dpy_);
        if (down) pressed_buttons_.insert(ev_btn);
        else pressed_buttons_.erase(ev_btn);
        return;
    }

    if (norm_x >= 0.0f && norm_y >= 0.0f && ensure_uinput_abs_locked()) {
        int32_t ax = static_cast<int32_t>(std::lround(std::clamp(norm_x, 0.0f, 1.0f) * 65535.0f));
        int32_t ay = static_cast<int32_t>(std::lround(std::clamp(norm_y, 0.0f, 1.0f) * 65535.0f));
        emit_event(uinput_abs_fd_, EV_ABS, ABS_X, ax);
        emit_event(uinput_abs_fd_, EV_ABS, ABS_Y, ay);
        emit_event(uinput_abs_fd_, EV_SYN, SYN_REPORT, 0);
    }
    if (!ensure_uinput_mouse_locked()) return;
    emit_event(uinput_mouse_fd_, EV_KEY, static_cast<uint16_t>(ev_btn), down ? 1 : 0);
    emit_event(uinput_mouse_fd_, EV_SYN, SYN_REPORT, 0);
    if (down) pressed_buttons_.insert(ev_btn);
    else pressed_buttons_.erase(ev_btn);
}

void WaylandInputInjector::inject_mouse_wheel(float dx, float dy) {
    bool use_portal = (portal_ && portal_->has_portal_pointer());

    std::lock_guard<std::mutex> lk(mu_);
    if (use_portal) {
        int32_t vsteps = wayland_portal_wheel_steps(wheel_accum_y_, dy, true);
        int32_t hsteps = wayland_portal_wheel_steps(wheel_accum_x_, dx, false);
        if (vsteps != 0) portal_->notify_pointer_axis_discrete(0u, vsteps);
        if (hsteps != 0) portal_->notify_pointer_axis_discrete(1u, hsteps);
        return;
    }

    if (ensure_wlr_pointer_locked()) {
        int32_t vsteps = wayland_portal_wheel_steps(wheel_accum_y_, dy, true);
        int32_t hsteps = wayland_portal_wheel_steps(wheel_accum_x_, dx, false);
        if (vsteps != 0 || hsteps != 0) {
            uint32_t t = monotonic_ms();
            wl_proxy_marshal_flags(wlr_vp_, 5 /* axis_source */, nullptr,
                                   wlr_vp_mgr_ver_, 0, 0u /* WL_POINTER_AXIS_SOURCE_WHEEL */);
            if (vsteps != 0) {
                wl_proxy_marshal_flags(wlr_vp_, 7 /* axis_discrete */, nullptr,
                                       wlr_vp_mgr_ver_, 0, t, 0u /* VERTICAL */,
                                       wl_fixed_from_double(vsteps * 15.0), vsteps);
            }
            if (hsteps != 0) {
                wl_proxy_marshal_flags(wlr_vp_, 7 /* axis_discrete */, nullptr,
                                       wlr_vp_mgr_ver_, 0, t, 1u /* HORIZONTAL */,
                                       wl_fixed_from_double(hsteps * 15.0), hsteps);
            }
            wl_proxy_marshal_flags(wlr_vp_, 4 /* frame */, nullptr,
                                   wlr_vp_mgr_ver_, 0);
            wl_display_flush(wlr_dpy_);
        }
        return;
    }

    if (!ensure_uinput_mouse_locked()) return;
    int32_t vsteps = wayland_portal_wheel_steps(wheel_accum_y_, dy, false);
    int32_t hsteps = wayland_portal_wheel_steps(wheel_accum_x_, dx, false);
    if (vsteps != 0) emit_event(uinput_mouse_fd_, EV_REL, REL_WHEEL, vsteps);
    if (hsteps != 0) emit_event(uinput_mouse_fd_, EV_REL, REL_HWHEEL, hsteps);
    if (vsteps != 0 || hsteps != 0) {
        emit_event(uinput_mouse_fd_, EV_SYN, SYN_REPORT, 0);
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
    unsigned long focus_win = 0;
    if (try_xwayland_key_locked(evdev, down, &focus_win)) {
        if (!first_key_logged_) {
            first_key_logged_ = true;
            std::cout << "[WaylandInput] First key hid=" << hid_code << " evdev=" << evdev
                      << " route=xwayland-xtest focus=0x" << std::hex << focus_win << std::dec
                      << std::endl;
        }
        return;
    }

    if (ensure_wlr_keyboard_locked()) {
        if (!first_key_logged_) {
            first_key_logged_ = true;
            std::cout << "[WaylandInput] First key hid=" << hid_code << " evdev=" << evdev
                      << " route=zwp_virtual_keyboard_v1 x11_focus=0x" << std::hex << focus_win
                      << std::dec << std::endl;
        }
        uint32_t t = monotonic_ms();
        wl_proxy_marshal_flags(
            wlr_vk_, 1 /* key */, nullptr, wlr_vk_mgr_ver_, 0,
            t, static_cast<uint32_t>(evdev), down ? 1u : 0u);
        xkb_state_update_key(xkb_state_, static_cast<xkb_keycode_t>(evdev + 8),
                             down ? XKB_KEY_DOWN : XKB_KEY_UP);
        uint32_t depressed = xkb_state_serialize_mods(xkb_state_, XKB_STATE_MODS_DEPRESSED);
        uint32_t latched = xkb_state_serialize_mods(xkb_state_, XKB_STATE_MODS_LATCHED);
        uint32_t locked = xkb_state_serialize_mods(xkb_state_, XKB_STATE_MODS_LOCKED);
        uint32_t group = xkb_state_serialize_layout(xkb_state_, XKB_STATE_LAYOUT_EFFECTIVE);
        wl_proxy_marshal_flags(
            wlr_vk_, 2 /* modifiers */, nullptr, wlr_vk_mgr_ver_, 0,
            depressed, latched, locked, group);
        wl_display_flush(wlr_dpy_);
        if (down) pressed_keys_.insert(evdev);
        else pressed_keys_.erase(evdev);
        return;
    }

    if (!ensure_uinput_kbd_locked()) return;
    emit_event(uinput_kbd_fd_, EV_MSC, MSC_SCAN, static_cast<int32_t>(evdev));
    emit_event(uinput_kbd_fd_, EV_KEY, evdev, down ? 1 : 0);
    emit_event(uinput_kbd_fd_, EV_SYN, SYN_REPORT, 0);
    if (down) pressed_keys_.insert(evdev);
    else pressed_keys_.erase(evdev);
}

void WaylandInputInjector::release_all() {
    std::unordered_set<int32_t> keys;
    std::unordered_set<int32_t> btns;
    std::unordered_set<int32_t> xtest_keys;
    {
        std::lock_guard<std::mutex> lk(mu_);
        keys.swap(pressed_keys_);
        btns.swap(pressed_buttons_);
        xtest_keys.swap(pressed_xtest_keys_);
        rel_accum_x_ = 0.0f;
        rel_accum_y_ = 0.0f;
    }

    if (!xtest_keys.empty()) {
        std::lock_guard<std::mutex> lk(mu_);
        if (xwayland_dpy_ && xwayland_xtest_ok_) {
            Display* xd = static_cast<Display*>(xwayland_dpy_);
            for (int32_t k : xtest_keys) {
                XTestFakeKeyEvent(xd, static_cast<unsigned int>(k + 8), False, CurrentTime);
            }
            XFlush(xd);
        }
    }

    if (portal_ && portal_->has_portal_keyboard()) {
        for (int32_t k : keys) portal_->notify_keyboard_keycode(k, 0u);
    } else {
        std::lock_guard<std::mutex> lk(mu_);
        if (wlr_vk_ && wlr_dpy_ && xkb_state_ && !keys.empty()) {
            drain_wlr_events_locked();
            uint32_t t = monotonic_ms();
            for (int32_t k : keys) {
                wl_proxy_marshal_flags(
                    wlr_vk_, 1 /* key */, nullptr, wlr_vk_mgr_ver_, 0,
                    t, static_cast<uint32_t>(k), 0u);
                xkb_state_update_key(xkb_state_, static_cast<xkb_keycode_t>(k + 8), XKB_KEY_UP);
            }
            uint32_t depressed = xkb_state_serialize_mods(xkb_state_, XKB_STATE_MODS_DEPRESSED);
            uint32_t latched = xkb_state_serialize_mods(xkb_state_, XKB_STATE_MODS_LATCHED);
            uint32_t locked = xkb_state_serialize_mods(xkb_state_, XKB_STATE_MODS_LOCKED);
            uint32_t group = xkb_state_serialize_layout(xkb_state_, XKB_STATE_LAYOUT_EFFECTIVE);
            wl_proxy_marshal_flags(
                wlr_vk_, 2 /* modifiers */, nullptr, wlr_vk_mgr_ver_, 0,
                depressed, latched, locked, group);
            wl_display_flush(wlr_dpy_);
        } else if (uinput_kbd_fd_ >= 0 && !keys.empty()) {
            for (int32_t k : keys) {
                emit_event(uinput_kbd_fd_, EV_MSC, MSC_SCAN, k);
                emit_event(uinput_kbd_fd_, EV_KEY, static_cast<uint16_t>(k), 0);
            }
            emit_event(uinput_kbd_fd_, EV_SYN, SYN_REPORT, 0);
        }
    }

    if (portal_ && portal_->has_portal_pointer()) {
        for (int32_t b : btns) portal_->notify_pointer_button(b, 0u);
    } else {
        std::lock_guard<std::mutex> lk(mu_);
        if (wlr_vp_ && wlr_dpy_ && !btns.empty()) {
            drain_wlr_events_locked();
            uint32_t t = monotonic_ms();
            for (int32_t b : btns) {
                wl_proxy_marshal_flags(wlr_vp_, 2 /* button */, nullptr,
                                       wlr_vp_mgr_ver_, 0, t,
                                       static_cast<uint32_t>(b), 0u);
            }
            wl_proxy_marshal_flags(wlr_vp_, 4 /* frame */, nullptr,
                                   wlr_vp_mgr_ver_, 0);
            wl_display_flush(wlr_dpy_);
        } else if (uinput_mouse_fd_ >= 0 && !btns.empty()) {
            for (int32_t b : btns) {
                emit_event(uinput_mouse_fd_, EV_KEY, static_cast<uint16_t>(b), 0);
            }
            emit_event(uinput_mouse_fd_, EV_SYN, SYN_REPORT, 0);
        }
    }
}

} // namespace novadesk
