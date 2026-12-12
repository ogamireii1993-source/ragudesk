#pragma once

#include "../interfaces.hpp"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace novadesk::win_pixels {

// Full-range BGRA to limited-range BT.709, with a single rounding at
// destination precision. P010 stores ten significant bits in the high bits
// of each word. The source is SDR even when a 10-bit encoder is selected.
template <typename Sample>
void bgra_to_420_bt709(const uint8_t* bgra, uint32_t src_stride,
                       uint32_t width, uint32_t height, Sample* y_plane) {
    static_assert(sizeof(Sample) == 1 || sizeof(Sample) == 2);
    constexpr int depth_shift = sizeof(Sample) == 1 ? 0 : 2;
    constexpr int pack_shift = sizeof(Sample) == 1 ? 0 : 6;
    // Coefficients in Q16, Kr=0.2126, Kb=0.0722. The chroma coefficients
    // sum to zero so a gray ramp always has exact neutral chroma.
    auto luma = [](const uint8_t* pixel) -> Sample {
        constexpr int shift = 16 - depth_shift;
        int y = 11966 * pixel[2] + 40254 * pixel[1] + 4064 * pixel[0];
        int code = (16 << depth_shift) + ((y + (1 << (shift - 1))) >> shift);
        return static_cast<Sample>(code << pack_shift);
    };
    auto chroma = [](int sum) -> Sample {
        constexpr int shift = 18 - depth_shift;  // Divide by four for the 2x2 box.
        int code = (128 << depth_shift) + ((sum + (1 << (shift - 1))) >> shift);
        return static_cast<Sample>(code << pack_shift);
    };
    Sample* uv_plane = y_plane + static_cast<size_t>(width) * height;
    for (uint32_t y = 0; y + 1 < height; y += 2) {
        const uint8_t* row0 = bgra + static_cast<size_t>(y) * src_stride;
        const uint8_t* row1 = row0 + src_stride;
        Sample* y_dst0 = y_plane + static_cast<size_t>(y) * width;
        Sample* y_dst1 = y_dst0 + width;
        Sample* uv_dst = uv_plane + static_cast<size_t>(y / 2) * width;
        for (uint32_t x = 0; x + 1 < width; x += 2) {
            const uint8_t* p00 = row0 + static_cast<size_t>(x) * 4u;
            const uint8_t* p01 = p00 + 4u;
            const uint8_t* p10 = row1 + static_cast<size_t>(x) * 4u;
            const uint8_t* p11 = p10 + 4u;
            y_dst0[x]     = luma(p00);
            y_dst0[x + 1] = luma(p01);
            y_dst1[x]     = luma(p10);
            y_dst1[x + 1] = luma(p11);
            int b = p00[0] + p01[0] + p10[0] + p11[0];
            int g = p00[1] + p01[1] + p10[1] + p11[1];
            int r = p00[2] + p01[2] + p10[2] + p11[2];
            uv_dst[x]     = chroma(-6596 * r - 22188 * g + 28784 * b);
            uv_dst[x + 1] = chroma(28784 * r - 26145 * g - 2639 * b);
        }
    }
}

// MF output can have both a padded stride and a padded luma plane. NV12
// chroma begins after all storage rows, not after the visible image.
inline bool copy_nv12(const uint8_t* src, uint32_t pitch, uint32_t storage_height,
                      uint32_t x, uint32_t y, uint32_t width, uint32_t height,
                      DecodedFrame& frame) {
    if (!src || width == 0 || height == 0 || ((x | y | width | height) & 1u) ||
        x > pitch || width > pitch - x || y > storage_height || height > storage_height - y) {
        return false;
    }
    frame.width = frame.y_stride = frame.u_stride = width;
    frame.height = height;
    frame.is_nv12 = true;
    frame.v_stride = 0;
    frame.v.clear();
    auto copy_rows = [&](std::vector<uint8_t>& dst, size_t first, uint32_t rows) {
        dst.resize(static_cast<size_t>(width) * rows);
        const uint8_t* base = src + first * pitch + x;
        if (width == pitch) {
            std::memcpy(dst.data(), base, dst.size());
            return;
        }
        for (size_t row = 0; row < rows; ++row) {
            std::memcpy(dst.data() + row * width, base + row * pitch, width);
        }
    };
    copy_rows(frame.y, y, height);
    copy_rows(frame.u, static_cast<size_t>(storage_height) + y / 2, height / 2);
    return true;
}

} // namespace novadesk::win_pixels
