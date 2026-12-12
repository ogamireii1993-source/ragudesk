#pragma once

#include <d2d1.h>
#include <cstdint>

namespace novadesk::win_style {

inline constexpr uint32_t canvas = 0x090E19;
inline constexpr uint32_t panel = 0x0E1626;
inline constexpr uint32_t card = 0x131F32;
inline constexpr uint32_t field = 0x0A1221;
inline constexpr uint32_t line = 0x263751;
inline constexpr uint32_t text = 0xF1F7FF;
inline constexpr uint32_t secondary = 0x9BADCA;
inline constexpr uint32_t mint = 0x51E4CC;
inline constexpr uint32_t iris = 0xA49AFF;
inline constexpr uint32_t error = 0xFF8288;

// Used by the launcher and in-session toolbar when the app bitmap is unavailable.
inline void draw_mark(ID2D1RenderTarget* target, const D2D1_RECT_F& box,
                      ID2D1Brush* back, ID2D1Brush* front, ID2D1Brush* background) {
    const float u = (box.right - box.left) / 24.0f;
    auto screen = [&](float dx, float dy) {
        const float x = box.left + dx * u, y = box.top + dy * u;
        return D2D1::RoundedRect(D2D1::RectF(x, y, x + 12 * u, y + 9 * u), 2 * u, 2 * u);
    };
    target->DrawRoundedRectangle(screen(9, 5), back, 1.8f * u);
    target->FillRoundedRectangle(screen(4, 10), background);
    target->DrawRoundedRectangle(screen(4, 10), front, 1.8f * u);
}

} // namespace novadesk::win_style
