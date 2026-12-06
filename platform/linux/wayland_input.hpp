#pragma once

#include "../interfaces.hpp"
#include "wayland_portal.hpp"

#include <cstdint>
#include <memory>
#include <mutex>
#include <unordered_set>

struct wl_display;
struct wl_proxy;
struct wl_registry;
struct wl_seat;
struct xkb_context;
struct xkb_keymap;
struct xkb_state;

namespace novadesk {

struct DesktopRect {
    int32_t x = 0;
    int32_t y = 0;
    uint32_t w = 0;
    uint32_t h = 0;
};

// Maps display-local [0, 1] pointer coordinates into combined multi-monitor desktop [0, 1].
void map_display_norm_to_desktop(float norm_x, float norm_y,
                                 const DesktopRect& target,
                                 const DesktopRect& desktop_union,
                                 float& out_desktop_nx, float& out_desktop_ny);

// Mapping helpers exported for unit tests.
int32_t ragudesk_button_to_evdev(uint8_t button);
int32_t wayland_portal_wheel_steps(float& accum, float delta, bool invert_sign);
int32_t wayland_rel_mouse_steps(float& accum, float delta);
bool is_valid_virtual_keyboard_key(int code);
bool is_xwayland_wine_class(const char* res_name, const char* res_class);

class WaylandInputInjector : public IInputInjector {
public:
    explicit WaylandInputInjector(std::shared_ptr<WaylandPortalSession> portal = nullptr);
    ~WaylandInputInjector() override;

    void begin_session() override;
    void set_display_bounds(int32_t x, int32_t y, uint32_t w, uint32_t h) override;
    void inject_mouse_move(float x, float y, bool relative) override;
    void inject_mouse_button(uint8_t button, bool down, float norm_x, float norm_y) override;
    void inject_mouse_wheel(float dx, float dy) override;
    void inject_key(uint16_t hid_code, bool down, uint16_t modifiers) override;
    void release_all() override;

    // Internal Wayland registry callback target.
    void on_wlr_global(uint32_t name, const char* interface, uint32_t version);

private:
    bool ensure_wlr_connection_locked();
    void drain_wlr_events_locked();
    bool ensure_wlr_pointer_locked();
    bool ensure_wlr_keyboard_locked();
    void close_wlr_locked();

    bool ensure_uinput_kbd_locked();
    bool ensure_uinput_mouse_locked();
    bool ensure_uinput_abs_locked();
    void close_uinput_locked();
    void emit_event(int fd, uint16_t type, uint16_t code, int32_t value);

    bool ensure_xwayland_locked();
    void close_xwayland_locked();
    void drain_xwayland_events_locked();
    void promote_xwayland_wine_windows_locked(bool force_scan);
    void recover_xwayland_click_focus_locked();

    std::shared_ptr<WaylandPortalSession> portal_;
    std::mutex mu_;

    int32_t bounds_x_ = 0;
    int32_t bounds_y_ = 0;
    uint32_t bounds_w_ = 1920;
    uint32_t bounds_h_ = 1080;
    DesktopRect desktop_union_{0, 0, 1920, 1080};
    bool has_desktop_union_ = false;

    float wheel_accum_x_ = 0.0f;
    float wheel_accum_y_ = 0.0f;
    float rel_accum_x_ = 0.0f;
    float rel_accum_y_ = 0.0f;

    std::unordered_set<int32_t> pressed_keys_;
    std::unordered_set<int32_t> pressed_buttons_;
    bool first_key_logged_ = false;

    // Native wlroots protocols (used for zero-js0 absolute pointer + uinput-unavailable fallback)
    struct wl_display* wlr_dpy_ = nullptr;
    struct wl_registry* wlr_reg_ = nullptr;
    struct wl_seat* wlr_seat_ = nullptr;
    uint32_t wlr_seat_name_ = 0;
    uint32_t wlr_seat_ver_ = 0;

    struct wl_proxy* wlr_vp_mgr_ = nullptr;
    struct wl_proxy* wlr_vp_ = nullptr;
    bool wlr_vp_checked_ = false;
    uint32_t wlr_vp_mgr_name_ = 0;
    uint32_t wlr_vp_mgr_ver_ = 0;

    struct wl_proxy* wlr_vk_mgr_ = nullptr;
    struct wl_proxy* wlr_vk_ = nullptr;
    bool wlr_vk_checked_ = false;
    uint32_t wlr_vk_mgr_name_ = 0;
    uint32_t wlr_vk_mgr_ver_ = 0;

    struct xkb_context* xkb_ctx_ = nullptr;
    struct xkb_keymap* xkb_keymap_ = nullptr;
    struct xkb_state* xkb_state_ = nullptr;

    // Pre-warmed Sunshine/inputtino-style kernel /dev/uinput USB-profile devices
    int uinput_kbd_fd_ = -1;
    int uinput_mouse_fd_ = -1;
    int uinput_abs_fd_ = -1;
    bool uinput_kbd_failed_ = false;
    bool uinput_mouse_failed_ = false;
    bool uinput_abs_failed_ = false;

    // XWayland Wine/Proton WM_TAKE_FOCUS helper (flips WM_HINTS.input=True on ICCCM GLOBAL windows)
    void* x11_dpy_ = nullptr;
    void* xi_lib_ = nullptr;
    int xi_opcode_ = -1;
    uint64_t last_x11_connect_attempt_ms_ = 0;
    uint64_t last_x11_scan_ms_ = 0;
    uint64_t last_x11_raw_btn_ms_ = 0;
    uint64_t atom_wm_protocols_ = 0;
    uint64_t atom_wm_take_focus_ = 0;
    uint64_t atom_net_active_window_ = 0;
    uint64_t atom_steam_game_ = 0;
    uint64_t atom_wine_hwnd_style_ = 0;
    std::unordered_set<uint64_t> promoted_x11_wins_;
};

} // namespace novadesk
