#include "../platform/windows/win_video_pixels.hpp"

#include <array>
#include <cmath>
#include <cstdio>

namespace {

using namespace novadesk;

template <typename Sample>
bool test_conversion() {
    constexpr bool ten_bit = sizeof(Sample) == 2;
    constexpr int scale = ten_bit ? 4 : 1;
    constexpr int shift = ten_bit ? 6 : 0;
    constexpr uint32_t pitch = 16;  // Deliberate padding after two pixels.
    std::array<uint8_t, 2 * pitch> pixels{};
    std::array<Sample, 6> encoded{};
    pixels.fill(255);
    auto set_pixel = [&](int i, int r, int g, int b) {
        auto* dst = pixels.data() + (i / 2) * pitch + (i % 2) * 4;
        dst[0] = static_cast<uint8_t>(b);
        dst[1] = static_cast<uint8_t>(g);
        dst[2] = static_cast<uint8_t>(r);
    };
    auto check = [&]() {
        win_pixels::bgra_to_420_bt709(pixels.data(), pitch, 2, 2, encoded.data());
        double cb = 0, cr = 0;
        for (int i = 0; i < 4; ++i) {
            const auto* src = pixels.data() + (i / 2) * pitch + (i % 2) * 4;
            double luma = 0.2126 * src[2] + 0.7152 * src[1] + 0.0722 * src[0];
            double y = 16.0 + 219.0 * luma / 255.0;
            if (std::abs((encoded[i] >> shift) - y * scale) > 0.53) return false;
            cb += (src[0] - luma) / (1.0 - 0.0722);
            cr += (src[2] - luma) / (1.0 - 0.2126);
        }
        double u = 128.0 + 112.0 * cb / (4.0 * 255.0);
        double v = 128.0 + 112.0 * cr / (4.0 * 255.0);
        for (Sample val : encoded) {
            if (val & ((1 << shift) - 1)) return false;
        }
        return std::abs((encoded[4] >> shift) - u * scale) <= 0.53 &&
               std::abs((encoded[5] >> shift) - v * scale) <= 0.53;
    };
    for (int gray = 0; gray <= 255; ++gray) {
        for (int i = 0; i < 4; ++i) set_pixel(i, gray, gray, gray);
        if (!check() || (encoded[4] >> shift) != 128 * scale ||
            (encoded[5] >> shift) != 128 * scale) return false;
    }
    for (int r = 0; r <= 255; r += 17) {
        for (int g = 0; g <= 255; g += 17) {
            for (int b = 0; b <= 255; b += 17) {
                for (int i = 0; i < 4; ++i) set_pixel(i, r, g, b);
                if (!check()) return false;
            }
        }
    }
    // A mixed cell detects premature rounding and top-left chroma sampling.
    set_pixel(0, 255, 0, 0);
    set_pixel(1, 0, 255, 0);
    set_pixel(2, 0, 0, 255);
    set_pixel(3, 25, 127, 243);
    return check();
}

bool test_surface() {
    std::array<uint8_t, 8 * 6 + 8 * 3> surface{};
    for (size_t i = 0; i < surface.size(); ++i) surface[i] = static_cast<uint8_t>(i);
    DecodedFrame frame;
    if (!win_pixels::copy_nv12(surface.data(), 8, 6, 2, 2, 4, 2, frame)) return false;
    if (frame.y != std::vector<uint8_t>{18, 19, 20, 21, 26, 27, 28, 29} ||
        frame.u != std::vector<uint8_t>{58, 59, 60, 61} || !frame.is_nv12 ||
        frame.y_stride != 4 || frame.u_stride != 4 || !frame.v.empty()) return false;
    if (win_pixels::copy_nv12(surface.data(), 8, 6, 6, 2, 4, 2, frame) ||
        win_pixels::copy_nv12(surface.data(), 8, 6, 2, 4, 4, 4, frame) ||
        win_pixels::copy_nv12(surface.data(), 8, 6, 1, 2, 4, 2, frame)) return false;
    if (!win_pixels::copy_nv12(surface.data(), 8, 6, 0, 0, 8, 6, frame)) return false;
    return frame.y.size() == 48 && frame.u.size() == 24 &&
           frame.y.back() == 47 && frame.u.front() == 48 && frame.u.back() == 71;
}

} // namespace

int main() {
    const bool nv12 = test_conversion<uint8_t>();
    const bool p010 = test_conversion<uint16_t>();
    const bool layout = test_surface();
    std::printf("BT.709 NV12 %s, P010 %s, padded NV12 crop %s\n",
                nv12 ? "PASS" : "FAIL", p010 ? "PASS" : "FAIL", layout ? "PASS" : "FAIL");
    return nv12 && p010 && layout ? 0 : 1;
}
