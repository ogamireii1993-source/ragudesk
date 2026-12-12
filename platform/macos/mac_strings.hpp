#pragma once

#import <Foundation/Foundation.h>
#include <cstdint>
#include <string>

namespace ragudesk_ui {
inline NSString* safeNSString(const std::string& s) {
    if (s.empty()) return @"";
    NSString* str = [[NSString alloc] initWithBytes:s.data()
                                             length:s.size()
                                           encoding:NSUTF8StringEncoding];
    if (!str) {
        str = [[NSString alloc] initWithBytes:s.data()
                                       length:s.size()
                                     encoding:NSISOLatin1StringEncoding];
    }
    return str ?: @"";
}

inline NSString* formatByteCount(uint64_t b) {
    if (b < 1024ULL) return [NSString stringWithFormat:@"%llu B", static_cast<unsigned long long>(b)];
    if (b < 1024ULL * 1024ULL) return [NSString stringWithFormat:@"%.1f KB", b / 1024.0];
    if (b < 1024ULL * 1024ULL * 1024ULL) return [NSString stringWithFormat:@"%.1f MB", b / (1024.0 * 1024.0)];
    return [NSString stringWithFormat:@"%.2f GB", b / (1024.0 * 1024.0 * 1024.0)];
}

} // namespace ragudesk_ui
