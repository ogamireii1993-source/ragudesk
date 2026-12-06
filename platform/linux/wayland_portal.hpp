#pragma once

#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

typedef struct _GDBusConnection GDBusConnection;

namespace novadesk {

struct PortalStreamInfo {
    uint32_t node_id = 0;
    int32_t x = 0;
    int32_t y = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t source_type = 1; // 1 = Monitor, 2 = Window, 4 = Virtual
    std::string mapping_id;
};

// Persistence helpers for xdg-desktop-portal restore_token (chmod 0600).
// Honors RAGUDESK_CONFIG_DIR override, then XDG_CONFIG_HOME, then $HOME/.config.
std::string wayland_restore_token_path();
std::string load_wayland_restore_token();
bool save_wayland_restore_token(const std::string& token);
void clear_wayland_restore_token();

// Read-only desktop & portal diagnostic helpers (never show portal popups).
std::string detect_wayland_desktop_family();

struct PortalProbeInfo {
    bool dbus_connected = false;
    bool portal_present = false;
    uint32_t remotedesktop_version = 0;
    uint32_t screencast_version = 0;
    uint32_t available_source_types = 0;
    uint32_t available_cursor_modes = 0;
    bool has_restore_token = false;
    std::string error;
};

PortalProbeInfo probe_wayland_portal_info();

class WaylandPortalSession {
public:
    WaylandPortalSession() = default;
    ~WaylandPortalSession();

    WaylandPortalSession(const WaylandPortalSession&) = delete;
    WaylandPortalSession& operator=(const WaylandPortalSession&) = delete;

    // Lazily negotiates RemoteDesktop+ScreenCast (or standalone ScreenCast fallback)
    // and opens the PipeWire remote FD. Thread-safe.
    bool ensure_started(bool prefer_virtual = false);
    void close();

    // Returns a duplicated FD owned by caller (-1 if inactive).
    int dup_pipewire_fd() const;
    std::vector<PortalStreamInfo> streams() const;
    PortalStreamInfo active_stream(uint16_t idx) const;
    void set_selected_stream_index(uint16_t idx);
    uint16_t selected_stream_index() const;
    PortalStreamInfo active_selected_stream() const;

    bool has_portal_pointer() const;
    bool has_portal_keyboard() const;
    bool cursor_embedded() const;
    bool is_active() const;
    std::string last_error() const;

    // Async fire-and-forget D-Bus input notifications (thread-safe).
    void notify_pointer_motion(double dx, double dy);
    void notify_pointer_motion_absolute(uint32_t node_id, double x, double y);
    void notify_pointer_button(int32_t evdev_btn, uint32_t state);
    void notify_pointer_axis_discrete(uint32_t axis, int32_t steps);
    void notify_keyboard_keycode(int32_t evdev_key, uint32_t state);

private:
    bool start_combined_locked(bool prefer_virtual, const std::string& restore_token,
                               bool& user_cancelled, bool& invalid_token_suspected);
    bool start_screencast_only_locked(bool prefer_virtual, const std::string& restore_token,
                                      bool& user_cancelled, bool& invalid_token_suspected);
    uint32_t query_portal_u32_prop_locked(const char* iface, const char* prop_name, uint32_t fallback_val);
    uint32_t query_screencast_u32_prop_locked(const char* prop_name, uint32_t fallback_val);
    void close_locked();

    mutable std::mutex mu_;
    GDBusConnection* conn_ = nullptr;
    std::string session_handle_;
    int pw_fd_ = -1;
    uint32_t portal_devices_ = 0; // 1=keyboard, 2=pointer, 4=touchscreen
    bool cursor_embedded_ = false;
    uint16_t selected_stream_idx_ = 0;
    std::vector<PortalStreamInfo> streams_;
    std::string last_error_;
    bool has_cancel_ts_ = false;
    std::chrono::steady_clock::time_point last_cancel_ts_{};
};

} // namespace novadesk
