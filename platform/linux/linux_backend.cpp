#include "linux_backend.hpp"

#include "wayland_capture.hpp"
#include "wayland_input.hpp"
#include "wayland_portal.hpp"
#include "x11_capture.hpp"
#include "x11_input.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <string>

namespace novadesk {

namespace {

std::string lower_ascii(const char* s) {
    if (!s) return "";
    std::string out(s);
    for (char& ch : out) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return out;
}

} // namespace

LinuxDisplayBackend detect_linux_display_backend(const char* override_env,
                                                 const char* xdg_session_type,
                                                 const char* wayland_display) {
    const char* ov = override_env ? override_env : std::getenv("RAGUDESK_BACKEND");
    std::string ov_s = lower_ascii(ov);
    if (ov_s == "wayland") return LinuxDisplayBackend::Wayland;
    if (ov_s == "x11") return LinuxDisplayBackend::X11;

    const char* xst = xdg_session_type ? xdg_session_type : std::getenv("XDG_SESSION_TYPE");
    std::string xst_s = lower_ascii(xst);
    if (xst_s == "wayland") return LinuxDisplayBackend::Wayland;
    if (xst_s == "x11") return LinuxDisplayBackend::X11;

    const char* wl = wayland_display ? wayland_display : std::getenv("WAYLAND_DISPLAY");
    if (wl && *wl) return LinuxDisplayBackend::Wayland;

    return LinuxDisplayBackend::X11;
}

const char* linux_backend_name(LinuxDisplayBackend b) {
    return (b == LinuxDisplayBackend::Wayland) ? "Wayland" : "X11";
}

LinuxHostBackend create_linux_host_backend(bool probe_only) {
    LinuxHostBackend out;
    out.kind = detect_linux_display_backend();

    if (out.kind == LinuxDisplayBackend::Wayland) {
        auto portal = std::make_shared<WaylandPortalSession>();
        auto cap = std::make_unique<WaylandScreenCapture>(portal);
        out.label = "Wayland (" + cap->virtual_display_backend_name() + " + PipeWire)";
        out.capture = std::move(cap);
        if (!probe_only) {
            out.input = std::make_unique<WaylandInputInjector>(portal);
            out.clipboard = std::make_unique<WaylandClipboard>();
        }
        return out;
    }

    ensure_x11_threads();
    out.capture = std::make_unique<X11ScreenCapture>();
    out.label = "X11 (MIT-SHM + VKMS/XRandR)";
    if (!probe_only) {
        out.input = std::make_unique<X11InputInjector>();
        out.clipboard = std::make_unique<X11Clipboard>();
    }
    return out;
}

} // namespace novadesk
