#pragma once

#include "../interfaces.hpp"

#include <memory>
#include <string>

namespace novadesk {

enum class LinuxDisplayBackend {
    X11,
    Wayland,
};

// Pure detection helper (reads environment when args are nullptr).
// Precedence: RAGUDESK_BACKEND ("wayland"|"x11") -> XDG_SESSION_TYPE -> WAYLAND_DISPLAY -> X11.
LinuxDisplayBackend detect_linux_display_backend(const char* override_env = nullptr,
                                                 const char* xdg_session_type = nullptr,
                                                 const char* wayland_display = nullptr);

const char* linux_backend_name(LinuxDisplayBackend b);

struct LinuxHostBackend {
    std::unique_ptr<IScreenCapture> capture;
    std::unique_ptr<IInputInjector> input;
    std::unique_ptr<IClipboard> clipboard;
    LinuxDisplayBackend kind = LinuxDisplayBackend::X11;
    std::string label;
};

// Creates matching X11 or Wayland capture/input/clipboard stack.
// When probe_only is true, input and clipboard are left null for lightweight display probing.
LinuxHostBackend create_linux_host_backend(bool probe_only = false);

} // namespace novadesk
