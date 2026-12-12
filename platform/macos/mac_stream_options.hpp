#pragma once

#import <Cocoa/Cocoa.h>
#include "../../core/protocol.hpp"

#include <algorithm>
#include <array>

namespace ragudesk_ui {

// The persisted resolution selector orders logical and Retina first, then
// fixed sizes, host-native and custom. Both Cocoa windows use that ordering.
struct StreamSize {
    uint16_t width;
    uint16_t height;
    bool operator==(const StreamSize&) const = default;
};

inline constexpr std::array<StreamSize, 12> resolutions{{
    {1280, 800}, {1440, 900}, {1600, 1000}, {1680, 1050},
    {1920, 1080}, {1920, 1200}, {2048, 1280}, {2560, 1440},
    {2560, 1600}, {2880, 1800}, {3440, 1440}, {3840, 2160}
}};
inline constexpr NSInteger hostNative = 2 + resolutions.size();
inline constexpr NSInteger customResolution = hostNative + 1;

inline NSArray<NSString*>* resolutionTitles() {
    NSMutableArray<NSString*>* titles = [NSMutableArray arrayWithObjects:
        @"Match Mac (logical)", @"Match Mac (Retina)", nil];
    for (const auto& size : resolutions) {
        [titles addObject:[NSString stringWithFormat:@"%u × %u", size.width, size.height]];
    }
    [titles addObject:@"Host native"];
    [titles addObject:@"Custom resolution…"];
    return titles;
}

inline StreamSize normalizedSize(int width, int height) {
    if (width <= 0 || height <= 0) return {1920, 1200};
    auto w = static_cast<uint16_t>(std::min(width, 65535));
    auto h = static_cast<uint16_t>(std::min(height, 65535));
    novadesk::sanitize_stream_resolution(w, h);
    return {w, h};
}

inline StreamSize selectedSize(NSInteger index, NSScreen* screen, int width, int height) {
    if (index == customResolution) return normalizedSize(width, height);
    if (index >= 2 && index < hostNative) return resolutions[index - 2];
    if ((index == 0 || index == 1) && screen) {
        const CGFloat scale = index == 1 ? std::max<CGFloat>(1, screen.backingScaleFactor) : 1;
        return normalizedSize(static_cast<int>(screen.frame.size.width * scale),
                              static_cast<int>(screen.frame.size.height * scale));
    }
    return {0, 0};
}

inline NSInteger indexForSize(StreamSize size, NSScreen* screen) {
    if (!size.width || !size.height) return hostNative;
    for (NSInteger i = 0; i < hostNative; ++i) {
        if (selectedSize(i, screen, 0, 0) == size) return i;
    }
    return customResolution;
}

inline constexpr std::array<uint16_t, 4> frameRates = {30, 60, 75, 120};
inline NSInteger indexForFps(uint16_t fps) {
    return fps >= 100 ? 3 : fps >= 70 ? 2 : fps >= 50 ? 1 : 0;
}

inline novadesk::StreamPreset selectedPreset(NSInteger index) {
    return (index > 0 && index <= static_cast<NSInteger>(novadesk::StreamPreset::WAN_SAVER))
        ? static_cast<novadesk::StreamPreset>(index) : novadesk::StreamPreset::CUSTOM;
}

} // namespace ragudesk_ui
