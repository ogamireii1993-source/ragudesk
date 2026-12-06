#include "win_clipboard.hpp"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <atomic>
#include <condition_variable>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>

namespace novadesk {

namespace {

constexpr UINT kMsgApplyClipboard = WM_APP + 1;
constexpr wchar_t kClipboardClassName[] = L"RaguDeskClipboardMsgWindow";

std::string wide_to_utf8(const wchar_t* ws) {
    if (!ws || !*ws) return {};
    int needed = WideCharToMultiByte(CP_UTF8, 0, ws, -1, nullptr, 0, nullptr, nullptr);
    if (needed <= 1) return {};
    std::string out(static_cast<size_t>(needed - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws, -1, out.data(), needed, nullptr, nullptr);
    return out;
}

std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) return {};
    int needed = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), needed);
    return out;
}

} // namespace

struct WinClipboard::Impl {
    std::mutex mu;
    std::condition_variable ready_cv;
    bool ready = false;

    std::atomic<bool> running{false};
    std::thread worker;
    HWND hwnd = nullptr;

    std::function<void(const std::string&)> on_change;
    std::string pending_set;
    bool has_pending_set = false;
    std::string last_seen_text;
    DWORD own_seq = 0;

    static LRESULT CALLBACK wnd_proc(HWND wnd, UINT msg, WPARAM wp, LPARAM lp) {
        Impl* self = nullptr;
        if (msg == WM_NCCREATE) {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
            self = static_cast<Impl*>(cs->lpCreateParams);
            SetWindowLongPtrW(wnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
            return DefWindowProcW(wnd, msg, wp, lp);
        }
        self = reinterpret_cast<Impl*>(GetWindowLongPtrW(wnd, GWLP_USERDATA));
        if (!self) {
            return DefWindowProcW(wnd, msg, wp, lp);
        }

        switch (msg) {
            case WM_CLIPBOARDUPDATE:
                self->handle_clipboard_update(wnd);
                return 0;
            case kMsgApplyClipboard:
                self->apply_pending_text(wnd);
                return 0;
            case WM_CLOSE:
                DestroyWindow(wnd);
                return 0;
            case WM_DESTROY:
                RemoveClipboardFormatListener(wnd);
                PostQuitMessage(0);
                return 0;
            default:
                return DefWindowProcW(wnd, msg, wp, lp);
        }
    }

    void handle_clipboard_update(HWND wnd) {
        {
            std::lock_guard<std::mutex> lk(mu);
            if (own_seq != 0 && GetClipboardSequenceNumber() == own_seq) {
                return;
            }
        }
        if (!IsClipboardFormatAvailable(CF_UNICODETEXT)) {
            return;
        }

        std::string text;
        bool opened = false;
        for (int attempt = 0; attempt < 3; ++attempt) {
            if (OpenClipboard(wnd)) {
                opened = true;
                break;
            }
            Sleep(2);
        }
        if (!opened) return;

        HANDLE hdata = GetClipboardData(CF_UNICODETEXT);
        if (hdata) {
            const wchar_t* wstr = static_cast<const wchar_t*>(GlobalLock(hdata));
            if (wstr) {
                text = wide_to_utf8(wstr);
                GlobalUnlock(hdata);
            }
        }
        CloseClipboard();

        if (text.empty()) return;

        std::function<void(const std::string&)> cb;
        {
            std::lock_guard<std::mutex> lk(mu);
            if (text == last_seen_text) {
                return;
            }
            last_seen_text = text;
            cb = on_change;
        }
        if (cb) {
            cb(text);
        }
    }

    void apply_pending_text(HWND wnd) {
        std::string text;
        {
            std::lock_guard<std::mutex> lk(mu);
            if (!has_pending_set) return;
            text = std::move(pending_set);
            pending_set.clear();
            has_pending_set = false;
        }

        std::wstring wstr = utf8_to_wide(text);
        size_t bytes = (wstr.size() + 1u) * sizeof(wchar_t);
        HGLOBAL hmem = GlobalAlloc(GMEM_MOVEABLE, bytes);
        if (!hmem) return;

        void* locked = GlobalLock(hmem);
        if (!locked) {
            GlobalFree(hmem);
            return;
        }
        std::memcpy(locked, wstr.c_str(), bytes);
        GlobalUnlock(hmem);

        bool opened = false;
        for (int attempt = 0; attempt < 5; ++attempt) {
            if (OpenClipboard(wnd)) {
                opened = true;
                break;
            }
            Sleep(2);
        }
        if (!opened) {
            GlobalFree(hmem);
            return;
        }

        EmptyClipboard();
        if (!SetClipboardData(CF_UNICODETEXT, hmem)) {
            GlobalFree(hmem);
            CloseClipboard();
            return;
        }

        {
            std::lock_guard<std::mutex> lk(mu);
            last_seen_text = text;
            own_seq = GetClipboardSequenceNumber();
        }
        CloseClipboard();
    }

    void run() {
        static std::once_flag s_reg_once;
        HINSTANCE hinst = GetModuleHandleW(nullptr);
        std::call_once(s_reg_once, [hinst]() {
            WNDCLASSEXW wc{};
            wc.cbSize = sizeof(wc);
            wc.lpfnWndProc = &Impl::wnd_proc;
            wc.hInstance = hinst;
            wc.lpszClassName = kClipboardClassName;
            RegisterClassExW(&wc);
        });

        HWND wnd = CreateWindowExW(
            0,
            kClipboardClassName,
            L"RaguDeskClipboard",
            0,
            0, 0, 0, 0,
            HWND_MESSAGE,
            nullptr,
            hinst,
            this);

        if (wnd) {
            AddClipboardFormatListener(wnd);
        }

        {
            std::lock_guard<std::mutex> lk(mu);
            hwnd = wnd;
            ready = true;
            if (wnd && has_pending_set) {
                PostMessageW(wnd, kMsgApplyClipboard, 0, 0);
            }
        }
        ready_cv.notify_all();

        if (!wnd) {
            running = false;
            return;
        }

        MSG msg{};
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }

        std::lock_guard<std::mutex> lk(mu);
        hwnd = nullptr;
    }
};

WinClipboard::WinClipboard() : impl_(std::make_unique<Impl>()) {}

WinClipboard::~WinClipboard() {
    stop();
}

void WinClipboard::start(std::function<void(const std::string&)> on_local_change) {
    stop();
    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        impl_->on_change = std::move(on_local_change);
        impl_->ready = false;
        impl_->hwnd = nullptr;
        impl_->has_pending_set = false;
        impl_->pending_set.clear();
        impl_->last_seen_text.clear();
        impl_->own_seq = 0;
    }
    impl_->running = true;
    impl_->worker = std::thread(&Impl::run, impl_.get());

    std::unique_lock<std::mutex> lk(impl_->mu);
    impl_->ready_cv.wait(lk, [&]() { return impl_->ready; });
}

void WinClipboard::stop() {
    if (!impl_) return;
    impl_->running = false;
    HWND target = nullptr;
    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        target = impl_->hwnd;
    }
    if (target) {
        PostMessageW(target, WM_CLOSE, 0, 0);
    }
    if (impl_->worker.joinable()) {
        impl_->worker.join();
    }
}

void WinClipboard::set_text(const std::string& text) {
    if (!impl_) return;
    HWND target = nullptr;
    {
        std::lock_guard<std::mutex> lk(impl_->mu);
        impl_->pending_set = text;
        impl_->has_pending_set = true;
        target = impl_->hwnd;
    }
    if (target) {
        PostMessageW(target, kMsgApplyClipboard, 0, 0);
    }
}

} // namespace novadesk
