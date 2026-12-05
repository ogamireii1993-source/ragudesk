#pragma once

#include "../interfaces.hpp"

#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

namespace novadesk {

class MacScreenCapture : public IScreenCapture {
public:
    MacScreenCapture();
    ~MacScreenCapture() override;

    std::vector<RemoteDisplayInfo> list_displays() override;
    bool select_display(uint16_t index) override;
    bool capture_frame(CapturedFrame& out_frame) override;
    bool query_cursor(CursorImage& out_cursor, uint32_t& last_serial) override;
    void set_privacy_mode(bool enabled) override;

    void on_new_bgra_frame(const uint8_t* bgra, uint32_t w, uint32_t h, uint32_t stride);

private:
    void start_sc_stream(uint32_t display_id, uint32_t w, uint32_t h);
    void stop_sc_stream();

    std::mutex mu_;
    std::vector<RemoteDisplayInfo> displays_;
    std::vector<uint32_t> display_ids_;
    uint16_t selected_idx_ = 0;

    std::shared_ptr<std::atomic<bool>> alive_ = std::make_shared<std::atomic<bool>>(true);
    std::mutex sc_mu_;
    void* sc_stream_ = nullptr;   // SCStream* bridged retained
    void* sc_delegate_ = nullptr; // NDSCOutput* bridged retained
    void* sc_queue_ = nullptr;    // dispatch_queue_t bridged retained

    std::mutex frame_mu_;
    std::vector<uint8_t> frame_buf_;
    std::vector<uint8_t> out_copy_;
    uint32_t frame_w_ = 0;
    uint32_t frame_h_ = 0;
    uint32_t frame_stride_ = 0;
    uint64_t frame_ts_us_ = 0;
    bool has_frame_ = false;
};

class MacInputInjector : public IInputInjector {
public:
    MacInputInjector() = default;
    ~MacInputInjector() override { release_all(); }

    void set_display_bounds(int32_t x, int32_t y, uint32_t w, uint32_t h) override;
    void inject_mouse_move(float x, float y, bool relative) override;
    void inject_mouse_button(uint8_t button, bool down, float norm_x, float norm_y) override;
    void inject_mouse_wheel(float dx, float dy) override;
    void inject_key(uint16_t hid_code, bool down, uint16_t modifiers) override;
    void release_all() override;

private:
    std::mutex mu_;
    int32_t bounds_x_ = 0;
    int32_t bounds_y_ = 0;
    uint32_t bounds_w_ = 1920;
    uint32_t bounds_h_ = 1080;
    double cur_x_ = 500.0;
    double cur_y_ = 500.0;
    bool left_down_ = false;
    bool right_down_ = false;
    bool mid_down_ = false;
    uint8_t last_click_btn_ = 0;
    int64_t click_count_ = 1;
    double last_click_x_ = 0.0;
    double last_click_y_ = 0.0;
    std::chrono::steady_clock::time_point last_click_ts_{};
    std::unordered_set<uint16_t> pressed_keys_;
};

class MacClipboard : public IClipboard {
public:
    MacClipboard() = default;
    ~MacClipboard() override { stop(); }

    void start(std::function<void(const std::string&)> on_local_change) override;
    void stop() override;
    void set_text(const std::string& text) override;

private:
    void run();
    std::atomic<bool> running_{false};
    std::thread thread_;
    std::function<void(const std::string&)> on_change_;
    std::mutex mu_;
    std::string last_text_;
};

} // namespace novadesk
