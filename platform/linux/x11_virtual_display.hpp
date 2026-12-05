#pragma once

#include "../../core/protocol.hpp"

#include <X11/Xlib.h>
#include <cstdint>
#include <string>
#include <vector>

namespace novadesk {

// Re-syncs picom GLX viewport and RaguOS shell bars/wallpaper after any XRandR mode/layout change.
void refresh_x11_compositor_and_shell();

struct SavedPhysicalOutput {
    std::string name;
    std::string mode_name;
    int32_t x = 0;
    int32_t y = 0;
    uint16_t mode_w = 0;
    uint16_t mode_h = 0;
    uint16_t crtc_w = 0;
    uint16_t crtc_h = 0;
    bool is_primary = false;
};

class X11VirtualDisplay {
public:
    X11VirtualDisplay() = default;
    ~X11VirtualDisplay() = default;

    // Creates or resizes a dedicated XRandR virtual output backed by VKMS (or AMDGPU DP fallback).
    // Caller must hold no conflicting lock or pass valid X11 Display*/root.
    bool ensure(Display* dpy,
                Window root,
                uint16_t width,
                uint16_t height,
                uint16_t refresh_hz,
                bool solo_mode,
                RemoteDisplayInfo* out_info);

    // Turns off the virtual output, deletes temporary modelines, and restores physical layout if needed.
    void destroy(Display* dpy, Window root);

    bool is_active() const { return active_; }
    const std::string& output_name() const { return virt_output_; }
    const std::string& backend_name() const { return backend_name_; }

private:
    bool ensure_vkms_output(Display* dpy, Window root);
    bool ensure_amdgpu_fallback_output(Display* dpy, Window root, uint16_t w, uint16_t h, uint16_t hz);
    void snapshot_physical_outputs(Display* dpy, Window root);
    bool add_cvt_mode(Display* dpy, Window root, uint16_t w, uint16_t h, uint16_t hz,
                      std::string& out_mode_name, uint16_t& out_actual_w, uint16_t& out_actual_h);
    void cleanup_old_modes(const std::string& keep_mode);

    bool active_ = false;
    bool solo_active_ = false;
    bool physical_snapshot_taken_ = false;
    std::string virt_output_;
    std::string amdgpu_drm_conn_;
    std::string amdgpu_edid_path_;
    std::string backend_name_ = "none";
    std::string active_mode_;
    std::vector<std::string> created_modes_;
    std::vector<SavedPhysicalOutput> saved_physical_;
};

} // namespace novadesk
