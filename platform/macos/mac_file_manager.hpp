#pragma once

#import <Cocoa/Cocoa.h>
#include "../../core/protocol.hpp"
#include <string>
#include <vector>

@interface NDFileManagerWindowController : NSWindowController <NSTableViewDataSource, NSTableViewDelegate, NSWindowDelegate>

// Attached mode (uses parent streaming session's SecureTcpChannel)
@property(nonatomic, copy) void (^onRequestList)(NSString* remotePath);
@property(nonatomic, copy) void (^onRequestMkdir)(NSString* remotePath);
@property(nonatomic, copy) void (^onRequestDelete)(NSString* remotePath);
@property(nonatomic, copy) void (^onRequestUpload)(NSString* localPath, NSString* remoteDir);
@property(nonatomic, copy) void (^onRequestDownload)(NSString* remotePath, NSString* localDestDir);
@property(nonatomic, copy) void (^onClosed)(void);
@property(nonatomic, copy) void (^onDevicePaired)(void);

- (instancetype)initWithRemoteHostName:(NSString*)hostName;
- (void)connectStandaloneHost:(const std::string&)host
                         port:(uint16_t)port
                          pin:(const std::string&)pin
                   completion:(void (^)(BOOL ok, NSString* errorMsg))completion;
- (void)connectStandaloneHost:(const std::string&)host
                         port:(uint16_t)port
                          pin:(const std::string&)pin
                     clientId:(const std::string&)clientId
                 trustedToken:(const std::string&)trustedToken
                   completion:(void (^)(BOOL ok, NSString* errorMsg))completion;

- (void)openAndRefresh;
- (NSString*)currentLocalDirectory;
- (void)handleRemoteListResponseOk:(BOOL)ok
                              path:(NSString*)resolvedPath
                           entries:(const std::vector<novadesk::FsEntry>&)entries;
- (void)handleRemoteOpResultOk:(BOOL)ok message:(NSString*)msg;
- (void)updateTransferProgressBytes:(uint64_t)done total:(uint64_t)total label:(NSString*)label;
- (void)handleTransferFinishedOk:(BOOL)ok message:(NSString*)msg;

@end
