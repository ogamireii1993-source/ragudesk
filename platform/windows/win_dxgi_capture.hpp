#pragma once

#include "../interfaces.hpp"

#include <memory>
#include <string>
#include <vector>

namespace novadesk {

struct WinVddStatus {
    bool detected = false;
    std::string driver_name;
    int display_index = -1;
};

class WinDxgiCapture : public IScreenCapture {
public:
    WinDxgiCapture();
    ~WinDxgiCapture() override;

    WinDxgiCapture(const WinDxgiCapture&) = delete;
    WinDxgiCapture& operator=(const WinDxgiCapture&) = delete;

    static WinVddStatus query_vdd_status();
    bool select_virtual_display(bool prefer_virtual);

    std::vector<RemoteDisplayInfo> list_displays() override;
    bool select_display(uint16_t index) override;
    bool capture_frame(CapturedFrame& out_frame) override;
    bool query_cursor(CursorImage& out_cursor, uint32_t& last_serial) override;
    void set_privacy_mode(bool enabled) override;
    bool set_resolution(uint16_t width, uint16_t height) override;
    void restore_resolution() override;
    void end_session() override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace novadesk
