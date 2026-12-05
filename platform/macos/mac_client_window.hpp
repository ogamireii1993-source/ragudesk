#pragma once

#import <Cocoa/Cocoa.h>
#include "../../core/protocol.hpp"
#include <string>

namespace novadesk {
struct MacConnectOptions {
    std::string host;
    uint16_t port = kControlPort;
    std::string pin;
    StreamConfig stream{};
    bool map_cmd_to_ctrl = true;
    std::string client_id;
    std::string trusted_token;
    bool request_pair = true;
};
} // namespace novadesk

@interface NDStreamWindowController : NSWindowController <NSWindowDelegate>

@property(nonatomic, copy) void (^onDevicePaired)(void);

- (instancetype)initWithOptions:(const novadesk::MacConnectOptions&)opts
                       onClosed:(void (^)(NSString* errorMsg))onClosed;

// Non-blocking connection on background thread; invokes completion on main queue
- (void)connectAsyncWithCompletion:(void (^)(BOOL ok, NSString* errorMsg))completion;

@end
