#pragma once

#include "../interfaces.hpp"
#include "wayland_portal.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct pw_thread_loop;
struct pw_context;
struct pw_core;
struct pw_stream;
struct pw_buffer;
struct pw_stream_events;
struct spa_hook;
struct spa_pod;

namespace novadesk {

// Pixel-row conversion and DRM FourCC mapping helpers exposed for unit testing.
// Supports SPA_VIDEO_FORMAT_RGBx (7), BGRx (8), RGBA (11), BGRA (12).
void convert_wayland_row_to_bgra(const uint8_t* src, uint8_t* dst,
                                 uint32_t width, uint32_t spa_video_format);
uint32_t spa_format_to_drm_fourcc(uint32_t spa_video_format);

struct WaylandOutputInfo {
    std::string name;
    std::string description;
    int32_t x = 0;
    int32_t y = 0;
    uint32_t logical_w = 0;
    uint32_t logical_h = 0;
    uint32_t physical_w = 0;
    uint32_t physical_h = 0;
    uint16_t refresh_hz = 60;
    uint32_t scale_pct = 100; // e.g. 100, 125, 150, 200
};

// Read-only wl_output + zxdg_output_manager_v1 query (never triggers portal dialogs).
std::vector<WaylandOutputInfo> probe_wayland_output_details();

class WaylandScreenCapture : public IScreenCapture {
public:
    explicit WaylandScreenCapture(std::shared_ptr<WaylandPortalSession> portal = nullptr);
    ~WaylandScreenCapture() override;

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
    void end_session() override;
    void set_zero_copy_consumer(bool enabled) override;
    bool dmabuf_negotiated() const { return dmabuf_negotiated_.load(std::memory_order_relaxed); }

    // PipeWire internal callbacks invoked from pw_thread_loop thread.
    void on_pw_state_changed(int old_state, int new_state, const char* error);
    void on_pw_param_changed(uint32_t id, const spa_pod* param);
    void on_pw_process();

private:
    friend struct WaylandFrameTest;
    bool ensure_pipewire_started();
    void stop_pipewire();
    void resync_stream_after_mode_change(uint32_t expected_w, uint32_t expected_h);
    void restore_resolution_internal(bool resync_stream);

    std::shared_ptr<WaylandPortalSession> portal_;

    mutable std::mutex state_mu_;
    uint16_t selected_index_ = 0;
    uint32_t target_node_id_ = 0;
    bool paused_ = false;
    bool cursor_hidden_sent_ = false;

    void* xwayland_dpy_ = nullptr;
    bool xwayland_checked_ = false;
    bool xwayland_xfixes_ok_ = false;
    bool last_game_cursor_hidden_ = false;
    uint64_t last_xtree_check_us_ = 0;
    bool cached_large_xwayland_win_ = false;

    pw_thread_loop* pw_loop_ = nullptr;
    pw_context* pw_ctx_ = nullptr;
    pw_core* pw_core_ = nullptr;
    pw_stream* pw_stream_ = nullptr;
    pw_stream_events* pw_events_ = nullptr;
    spa_hook* pw_hook_ = nullptr;
    std::atomic<bool> stream_broken_{false};
    std::atomic<bool> stream_ready_{false};
    // Offer DMA-BUF from frame one. The host requests pixels if import fails.
    std::atomic<bool> zero_copy_consumer_{true};
    std::atomic<bool> dmabuf_negotiated_{false};

    std::mutex frame_mu_;
    std::condition_variable frame_cv_;
    uint32_t neg_format_ = 0;
    uint32_t neg_w_ = 0;
    uint32_t neg_h_ = 0;
    uint64_t neg_drm_modifier_ = 0x00FFFFFFFFFFFFFFULL; // DRM_FORMAT_MOD_INVALID

    // A duplicated fd alone does not prevent the compositor from overwriting
    // an image. Hold the corresponding PipeWire buffer until its last use.
    struct CaptureSlot {
        CapturedFrame image{};
        std::vector<uint8_t> pixels;
        pw_buffer* lease = nullptr;
        uint32_t source_format = 0;

        // Keep the backing memory alive through an in-flight encode, but
        // do not lend an obsolete image to another capture.
        bool retired = false;
        bool valid() const { return !retired && image.width != 0 && image.height != 0; }
        void release(pw_stream* stream);
    };
    CaptureSlot pending_;
    CaptureSlot current_;
    std::vector<uint8_t> write_bgra_;
    void clear_frames(pw_stream* stream);

    std::vector<std::string> probed_output_names_;
    bool has_orig_res_ = false;
    std::string orig_output_name_;
    std::string active_res_tool_;
};

class WaylandClipboard : public IClipboard {
public:
    WaylandClipboard() = default;
    ~WaylandClipboard() override;

    void start(std::function<void(const std::string&)> on_local_change) override;
    void stop() override;
    void set_text(const std::string& text) override;

private:
    void run();

    std::atomic<bool> running_{false};
    std::thread thread_;
    std::function<void(const std::string&)> on_change_;

    std::mutex mu_;
    std::string last_seen_text_;
    bool has_wl_tools_ = false;
};

} // namespace novadesk
