#pragma once

#import <Cocoa/Cocoa.h>
#include "../../core/protocol.hpp"
#include "../../core/relay.hpp"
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
    std::string relay_server;
    uint16_t relay_port = kRelayTcpPort;
    std::string relay_token;
    std::string remote_id;
    bool force_relay = false;
};
} // namespace novadesk

@interface NDStreamWindowController : NSWindowController <NSWindowDelegate>

@property(nonatomic, copy) void (^onDevicePaired)(void);
@property(nonatomic, copy) void (^onThumbnailSaved)(void);
@property(nonatomic, copy) void (^onTransferProgress)(uint32_t transferId,
                                                     NSString* filename,
                                                     NSString* fullPath,
                                                     BOOL incoming,
                                                     uint64_t bytesDone,
                                                     uint64_t totalBytes,
                                                     BOOL completed,
                                                     BOOL failed);

- (instancetype)initWithOptions:(const novadesk::MacConnectOptions&)opts
                       onClosed:(void (^)(NSString* errorMsg))onClosed;

// Non-blocking connection on background thread; invokes completion on main queue
- (void)connectAsyncWithCompletion:(void (^)(BOOL ok, NSString* errorMsg))completion;
- (void)sendLocalFile:(NSString*)localPath;

@end
