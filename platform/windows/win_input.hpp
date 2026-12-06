#pragma once

#include "../interfaces.hpp"

#include <memory>

namespace novadesk {

class WinInputInjector : public IInputInjector {
public:
    WinInputInjector();
    ~WinInputInjector() override;

    WinInputInjector(const WinInputInjector&) = delete;
    WinInputInjector& operator=(const WinInputInjector&) = delete;

    void set_display_bounds(int32_t x, int32_t y, uint32_t w, uint32_t h) override;
    void inject_mouse_move(float x, float y, bool relative) override;
    void inject_mouse_button(uint8_t button, bool down, float norm_x, float norm_y) override;
    void inject_mouse_wheel(float dx, float dy) override;
    void inject_key(uint16_t hid_code, bool down, uint16_t modifiers) override;
    void release_all() override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace novadesk
