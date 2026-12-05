#include "../platform/linux/linux_backend.hpp"
#include "../platform/linux/wayland_capture.hpp"
#include "../platform/linux/wayland_input.hpp"
#include "../platform/linux/wayland_portal.hpp"

extern "C" {
#include <spa/param/video/raw.h>
}

#include <cassert>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <linux/input-event-codes.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

using namespace novadesk;

int main() {
    // 1. Runtime session detection tests
    assert(detect_linux_display_backend("", "wayland", "") == LinuxDisplayBackend::Wayland);
    assert(detect_linux_display_backend("", "x11", "wayland-0") == LinuxDisplayBackend::X11);
    assert(detect_linux_display_backend("", "", "wayland-0") == LinuxDisplayBackend::Wayland);
    assert(detect_linux_display_backend("", "", "") == LinuxDisplayBackend::X11);
    assert(detect_linux_display_backend("wayland", "x11", "") == LinuxDisplayBackend::Wayland);
    assert(detect_linux_display_backend("x11", "wayland", "wayland-1") == LinuxDisplayBackend::X11);
    assert(detect_linux_display_backend("WAYLAND", "x11", "") == LinuxDisplayBackend::Wayland);
    assert(std::strcmp(linux_backend_name(LinuxDisplayBackend::Wayland), "Wayland") == 0);
    assert(std::strcmp(linux_backend_name(LinuxDisplayBackend::X11), "X11") == 0);
    std::cout << "[PASS] Runtime Wayland/X11 session detection\n";

    // 2. Restore token persistence round-trip + chmod 0600 verification
    std::string tmp_dir = "/tmp/ragudesk_wl_test_" + std::to_string(::getpid());
    std::filesystem::remove_all(tmp_dir);
    ::setenv("RAGUDESK_CONFIG_DIR", tmp_dir.c_str(), 1);
    clear_wayland_restore_token();
    assert(load_wayland_restore_token().empty());
    assert(save_wayland_restore_token("test-restore-token-123456"));
    assert(load_wayland_restore_token() == "test-restore-token-123456");

    struct stat st{};
    assert(::stat(wayland_restore_token_path().c_str(), &st) == 0);
    assert((st.st_mode & 0777) == 0600);

    clear_wayland_restore_token();
    assert(load_wayland_restore_token().empty());
    std::filesystem::remove_all(tmp_dir);
    ::unsetenv("RAGUDESK_CONFIG_DIR");
    std::cout << "[PASS] Wayland portal restore_token persistence & 0600 permissions\n";

    // 3. Pixel format conversion helper (BGRx, BGRA, RGBx, RGBA -> BGRA/BGRX)
    uint8_t src[8] = {10, 20, 30, 0, 250, 200, 150, 128}; // 2 pixels
    uint8_t dst[8]{};

    convert_wayland_row_to_bgra(src, dst, 2, SPA_VIDEO_FORMAT_BGRx);
    assert(dst[0] == 10 && dst[1] == 20 && dst[2] == 30 && dst[3] == 0xFF);
    assert(dst[4] == 250 && dst[5] == 200 && dst[6] == 150 && dst[7] == 0xFF);

    convert_wayland_row_to_bgra(src, dst, 2, SPA_VIDEO_FORMAT_BGRA);
    assert(dst[0] == 10 && dst[1] == 20 && dst[2] == 30 && dst[3] == 0);
    assert(dst[4] == 250 && dst[5] == 200 && dst[6] == 150 && dst[7] == 128);

    convert_wayland_row_to_bgra(src, dst, 2, SPA_VIDEO_FORMAT_RGBx);
    assert(dst[0] == 30 && dst[1] == 20 && dst[2] == 10 && dst[3] == 0xFF);
    assert(dst[4] == 150 && dst[5] == 200 && dst[6] == 250 && dst[7] == 0xFF);

    convert_wayland_row_to_bgra(src, dst, 2, SPA_VIDEO_FORMAT_RGBA);
    assert(dst[0] == 30 && dst[1] == 20 && dst[2] == 10 && dst[3] == 0);
    assert(dst[4] == 150 && dst[5] == 200 && dst[6] == 250 && dst[7] == 128);
    std::cout << "[PASS] Wayland PipeWire BGRx/BGRA/RGBx/RGBA -> BGRA conversion\n";

    // 4. Evdev mouse buttons & wheel sign/accumulation
    assert(ragudesk_button_to_evdev(1) == BTN_LEFT);
    assert(ragudesk_button_to_evdev(2) == BTN_MIDDLE);
    assert(ragudesk_button_to_evdev(3) == BTN_RIGHT);
    assert(ragudesk_button_to_evdev(4) == BTN_SIDE);
    assert(ragudesk_button_to_evdev(5) == BTN_EXTRA);

    float accum = 0.0f;
    assert(wayland_portal_wheel_steps(accum, 0.4f, true) == 0);
    assert(wayland_portal_wheel_steps(accum, 0.8f, true) == -1); // scroll up -> portal negative
    assert(wayland_portal_wheel_steps(accum, -1.2f, true) == 1); // scroll down -> portal positive
    float uinput_acc = 0.0f;
    assert(wayland_portal_wheel_steps(uinput_acc, 1.0f, false) == 1); // uinput REL_WHEEL +1 = up

    // Sub-pixel relative mouse accumulator & gaming keyboard key whitelist
    float rel_acc = 0.0f;
    assert(wayland_rel_mouse_steps(rel_acc, 0.35f) == 0);
    assert(wayland_rel_mouse_steps(rel_acc, 0.40f) == 0);
    assert(wayland_rel_mouse_steps(rel_acc, 0.40f) == 1); // 1.15 -> 1, rem 0.15
    assert(wayland_rel_mouse_steps(rel_acc, -0.50f) == 0); // -0.35 -> 0
    assert(wayland_rel_mouse_steps(rel_acc, -0.80f) == -1); // -1.15 -> -1

    assert(is_valid_virtual_keyboard_key(KEY_W));
    assert(is_valid_virtual_keyboard_key(KEY_SPACE));
    assert(is_valid_virtual_keyboard_key(KEY_ESC));
    assert(is_valid_virtual_keyboard_key(KEY_LEFTSHIFT));
    assert(!is_valid_virtual_keyboard_key(KEY_POWER));
    assert(!is_valid_virtual_keyboard_key(KEY_SLEEP));
    assert(!is_valid_virtual_keyboard_key(KEY_WAKEUP));
    assert(!is_valid_virtual_keyboard_key(KEY_SUSPEND));
    assert(!is_valid_virtual_keyboard_key(KEY_RFKILL));
    assert(!is_valid_virtual_keyboard_key(0));

    assert(is_xwayland_wine_class("steam_app_2357570", "steam_app_2357570"));
    assert(is_xwayland_wine_class("Overwatch.exe", "overwatch.exe"));
    assert(is_xwayland_wine_class("explorer.exe", "Wine"));
    assert(!is_xwayland_wine_class("steamwebhelper", "steam"));
    assert(!is_xwayland_wine_class("kitty", "kitty"));
    assert(!is_xwayland_wine_class(nullptr, nullptr));
    std::cout << "[PASS] Evdev button, scroll axis, sub-pixel aim, and pure gaming keyboard mask\n";

    // 5. Safe lazy construction/destruction (must not hang or open portal dialogs)
    {
        auto portal = std::make_shared<WaylandPortalSession>();
        assert(!portal->is_active());
        assert(portal->dup_pipewire_fd() == -1);
        WaylandScreenCapture cap(portal);
        assert(!cap.has_virtual_display());
        assert(cap.virtual_display_backend_name().rfind("wayland-", 0) == 0);
        cap.end_session();
        WaylandInputInjector inp(portal);
        inp.set_display_bounds(0, 0, 1920, 1080);
        inp.release_all();
        WaylandClipboard clip;
        clip.stop();
    }
    std::cout << "[PASS] Lazy Wayland backend lifecycle (zero popup on construction/destruction)\n";
    return 0;
}
