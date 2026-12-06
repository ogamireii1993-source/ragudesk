#include "win_input.hpp"
#include "../../core/keycodes.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <mutex>
#include <unordered_set>
#include <vector>

namespace novadesk {

struct WinInputInjector::Impl {
    std::mutex mu;
    int32_t bounds_x = 0;
    int32_t bounds_y = 0;
    uint32_t bounds_w = 1920;
    uint32_t bounds_h = 1080;

    float rel_accum_x = 0.0f;
    float rel_accum_y = 0.0f;
    std::unordered_set<uint16_t> pressed_keys;
    std::unordered_set<uint8_t> pressed_buttons;

    void map_norm_to_virtual_locked(float norm_x, float norm_y, LONG& out_x, LONG& out_y) const {
        float nx = std::clamp(norm_x, 0.0f, 1.0f);
        float ny = std::clamp(norm_y, 0.0f, 1.0f);

        double px = static_cast<double>(bounds_x) +
                    static_cast<double>(nx) * static_cast<double>(std::max<uint32_t>(1, bounds_w) - 1);
        double py = static_cast<double>(bounds_y) +
                    static_cast<double>(ny) * static_cast<double>(std::max<uint32_t>(1, bounds_h) - 1);

        int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
        int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
        int vw = std::max(1, GetSystemMetrics(SM_CXVIRTUALSCREEN));
        int vh = std::max(1, GetSystemMetrics(SM_CYVIRTUALSCREEN));

        double norm_vx = (vw > 1) ? ((px - static_cast<double>(vx)) * 65535.0 / static_cast<double>(vw - 1)) : 0.0;
        double norm_vy = (vh > 1) ? ((py - static_cast<double>(vy)) * 65535.0 / static_cast<double>(vh - 1)) : 0.0;

        out_x = static_cast<LONG>(std::clamp<long long>(std::llround(norm_vx), 0LL, 65535LL));
        out_y = static_cast<LONG>(std::clamp<long long>(std::llround(norm_vy), 0LL, 65535LL));
    }

    static bool fill_button_flags(uint8_t button, bool down, DWORD& out_flags, DWORD& out_data) {
        out_data = 0;
        switch (button) {
            case 1:
                out_flags = down ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP;
                return true;
            case 2:
                out_flags = down ? MOUSEEVENTF_MIDDLEDOWN : MOUSEEVENTF_MIDDLEUP;
                return true;
            case 3:
                out_flags = down ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_RIGHTUP;
                return true;
            case 4:
                out_flags = down ? MOUSEEVENTF_XDOWN : MOUSEEVENTF_XUP;
                out_data = XBUTTON1;
                return true;
            case 5:
                out_flags = down ? MOUSEEVENTF_XDOWN : MOUSEEVENTF_XUP;
                out_data = XBUTTON2;
                return true;
            default:
                return false;
        }
    }
};

WinInputInjector::WinInputInjector() : impl_(std::make_unique<Impl>()) {
    int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int pw = GetSystemMetrics(SM_CXSCREEN);
    int ph = GetSystemMetrics(SM_CYSCREEN);
    impl_->bounds_x = vx;
    impl_->bounds_y = vy;
    impl_->bounds_w = static_cast<uint32_t>(std::max(1, pw));
    impl_->bounds_h = static_cast<uint32_t>(std::max(1, ph));
}

WinInputInjector::~WinInputInjector() {
    release_all();
}

void WinInputInjector::set_display_bounds(int32_t x, int32_t y, uint32_t w, uint32_t h) {
    std::lock_guard<std::mutex> lk(impl_->mu);
    impl_->bounds_x = x;
    impl_->bounds_y = y;
    impl_->bounds_w = std::max<uint32_t>(1, w);
    impl_->bounds_h = std::max<uint32_t>(1, h);
}

void WinInputInjector::inject_mouse_move(float x, float y, bool relative) {
    INPUT in{};
    in.type = INPUT_MOUSE;
    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        if (relative) {
            impl_->rel_accum_x += x;
            impl_->rel_accum_y += y;
            LONG dx = static_cast<LONG>(std::trunc(impl_->rel_accum_x));
            LONG dy = static_cast<LONG>(std::trunc(impl_->rel_accum_y));
            if (dx == 0 && dy == 0) return;
            impl_->rel_accum_x -= static_cast<float>(dx);
            impl_->rel_accum_y -= static_cast<float>(dy);
            in.mi.dx = dx;
            in.mi.dy = dy;
            in.mi.dwFlags = MOUSEEVENTF_MOVE;
        } else {
            impl_->map_norm_to_virtual_locked(x, y, in.mi.dx, in.mi.dy);
            in.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
        }
    }
    SendInput(1, &in, sizeof(INPUT));
}

void WinInputInjector::inject_mouse_button(uint8_t button, bool down, float norm_x, float norm_y) {
    DWORD btn_flags = 0;
    DWORD btn_data = 0;
    if (!Impl::fill_button_flags(button, down, btn_flags, btn_data)) {
        return;
    }

    std::vector<INPUT> events;
    events.reserve(2);
    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        if (norm_x >= 0.0f && norm_y >= 0.0f) {
            INPUT mv{};
            mv.type = INPUT_MOUSE;
            impl_->map_norm_to_virtual_locked(norm_x, norm_y, mv.mi.dx, mv.mi.dy);
            mv.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
            events.push_back(mv);
        }
        if (down) {
            impl_->pressed_buttons.insert(button);
        } else {
            impl_->pressed_buttons.erase(button);
        }
    }

    INPUT click{};
    click.type = INPUT_MOUSE;
    click.mi.dwFlags = btn_flags;
    click.mi.mouseData = btn_data;
    events.push_back(click);

    SendInput(static_cast<UINT>(events.size()), events.data(), sizeof(INPUT));
}

void WinInputInjector::inject_mouse_wheel(float dx, float dy) {
    std::vector<INPUT> events;
    events.reserve(2);

    long vy = std::lround(static_cast<double>(dy) * static_cast<double>(WHEEL_DELTA));
    if (vy != 0) {
        INPUT in{};
        in.type = INPUT_MOUSE;
        in.mi.dwFlags = MOUSEEVENTF_WHEEL;
        in.mi.mouseData = static_cast<DWORD>(static_cast<int32_t>(vy));
        events.push_back(in);
    }

    long vx = std::lround(static_cast<double>(dx) * static_cast<double>(WHEEL_DELTA));
    if (vx != 0) {
        INPUT in{};
        in.type = INPUT_MOUSE;
        in.mi.dwFlags = MOUSEEVENTF_HWHEEL;
        in.mi.mouseData = static_cast<DWORD>(static_cast<int32_t>(vx));
        events.push_back(in);
    }

    if (!events.empty()) {
        SendInput(static_cast<UINT>(events.size()), events.data(), sizeof(INPUT));
    }
}

void WinInputInjector::inject_key(uint16_t hid_code, bool down, uint16_t modifiers) {
    (void)modifiers;
    WinScanCode sc = hid_to_windows_scancode(hid_code);
    if (sc.scan == 0) return;

    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        if (down) {
            impl_->pressed_keys.insert(hid_code);
        } else {
            impl_->pressed_keys.erase(hid_code);
        }
    }

    INPUT in{};
    in.type = INPUT_KEYBOARD;
    in.ki.wScan = sc.scan;
    in.ki.dwFlags = KEYEVENTF_SCANCODE;
    if (sc.extended) {
        in.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
    }
    if (!down) {
        in.ki.dwFlags |= KEYEVENTF_KEYUP;
    }
    SendInput(1, &in, sizeof(INPUT));
}

void WinInputInjector::release_all() {
    std::unordered_set<uint16_t> keys;
    std::unordered_set<uint8_t> buttons;
    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        keys.swap(impl_->pressed_keys);
        buttons.swap(impl_->pressed_buttons);
        impl_->rel_accum_x = 0.0f;
        impl_->rel_accum_y = 0.0f;
    }

    std::vector<INPUT> events;
    events.reserve(keys.size() + buttons.size());

    for (uint16_t hid : keys) {
        WinScanCode sc = hid_to_windows_scancode(hid);
        if (sc.scan == 0) continue;
        INPUT in{};
        in.type = INPUT_KEYBOARD;
        in.ki.wScan = sc.scan;
        in.ki.dwFlags = KEYEVENTF_SCANCODE | KEYEVENTF_KEYUP;
        if (sc.extended) {
            in.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
        }
        events.push_back(in);
    }

    for (uint8_t btn : buttons) {
        DWORD flags = 0;
        DWORD data = 0;
        if (!Impl::fill_button_flags(btn, false, flags, data)) continue;
        INPUT in{};
        in.type = INPUT_MOUSE;
        in.mi.dwFlags = flags;
        in.mi.mouseData = data;
        events.push_back(in);
    }

    if (!events.empty()) {
        SendInput(static_cast<UINT>(events.size()), events.data(), sizeof(INPUT));
    }
}

} // namespace novadesk
