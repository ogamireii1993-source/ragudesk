#pragma once

#include "../interfaces.hpp"
#include "x11_virtual_display.hpp"

#include <X11/Xlib.h>
#include <X11/extensions/XShm.h>
#include <atomic>
#include <mutex>
#include <thread>
#include <vector>

namespace novadesk {

void ensure_x11_threads();
Display* open_live_x11_display(std::string* out_display_name = nullptr);

class X11ScreenCapture : public IScreenCapture {
public:
    X11ScreenCapture();
    ~X11ScreenCapture() override;

    std::vector<RemoteDisplayInfo> list_displays() override;
    bool select_display(uint16_t index) override;
    bool capture_frame(CapturedFrame& out_frame) override;
    bool query_cursor(CursorImage& out_cursor, uint32_t& last_serial) override;
    void set_privacy_mode(bool enabled) override;
    bool set_resolution(uint16_t width, uint16_t height) override;
    void restore_resolution() override;
    bool ensure_virtual_display(uint16_t width,
                                uint16_t height,
                                uint16_t refresh_hz,
                                bool solo_mode,
                                RemoteDisplayInfo* out_info = nullptr) override;
    void destroy_virtual_display() override;
    bool has_virtual_display() const override;
    std::string virtual_display_backend_name() const override;

private:
    std::vector<RemoteDisplayInfo> refresh_displays_locked();
    bool select_display_locked(uint16_t index);
    bool ensure_shm(uint32_t w, uint32_t h);
    void destroy_shm();

    std::mutex mu_;
    Display* dpy_ = nullptr;
    Window root_ = 0;

    std::vector<RemoteDisplayInfo> cached_displays_;
    uint16_t selected_index_ = 0;
    int32_t cap_x_ = 0;
    int32_t cap_y_ = 0;
    uint32_t cap_w_ = 0;
    uint32_t cap_h_ = 0;

    bool has_orig_res_ = false;
    std::string orig_output_name_;
    uint16_t orig_w_ = 0;
    uint16_t orig_h_ = 0;

    X11VirtualDisplay vdisp_;

    XShmSegmentInfo shminfo_{};
    XImage* shm_img_ = nullptr;
    bool shm_attached_ = false;
    bool use_shm_ = true;
    int shm_consec_failures_ = 0;
    int geom_poll_counter_ = 0;
    std::vector<uint8_t> fallback_buf_;
    bool xfixes_ok_ = false;
    bool privacy_active_ = false;
};

class X11Clipboard : public IClipboard {
public:
    X11Clipboard() = default;
    ~X11Clipboard() override;

    void start(std::function<void(const std::string&)> on_local_change) override;
    void stop() override;
    void set_text(const std::string& text) override;

private:
    void run();

    std::atomic<bool> running_{false};
    std::thread thread_;
    std::function<void(const std::string&)> on_change_;

    std::mutex mu_;
    std::string pending_set_;
    bool has_pending_set_ = false;
    std::string owned_text_;
    std::string last_seen_text_;
};

} // namespace novadesk
