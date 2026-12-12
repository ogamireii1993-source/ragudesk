#pragma once

#import <Cocoa/Cocoa.h>
#import <CoreVideo/CoreVideo.h>
#import <Metal/Metal.h>
#import <QuartzCore/QuartzCore.h>

#include <cstdint>

@interface NDMetalView : NSView

@property(nonatomic, assign) BOOL mapCmdToCtrl;
@property(nonatomic, assign) BOOL relativeMouseMode;

@property(nonatomic, copy) void (^onMouseMove)(float x, float y, BOOL relative);
@property(nonatomic, copy) void (^onMouseButton)(uint8_t button, BOOL down, float normX, float normY);
@property(nonatomic, copy) void (^onMouseWheel)(float dx, float dy);
@property(nonatomic, copy) void (^onKeyEvent)(uint16_t hidCode, BOOL down, uint16_t mods);
@property(nonatomic, copy) void (^onDropFiles)(NSArray<NSString*>* filePaths);
@property(nonatomic, copy) void (^onHotkey)(NSString* action);

// Thread-safe non-blocking frame submission (retains + swaps into latest-frame slot)
- (void)submitPixelBuffer:(CVPixelBufferRef)pixelBuffer hdr10:(BOOL)hdr10;

- (void)updateRemoteCursorRGBA:(const uint8_t*)rgba
                         width:(uint16_t)width
                        height:(uint16_t)height
                          hotX:(uint16_t)hotX
                          hotY:(uint16_t)hotY
                       visible:(BOOL)visible;

- (void)handleKeyDownEvent:(NSEvent*)event;
- (void)handleKeyUpEvent:(NSEvent*)event;
- (void)handleFlagsChangedEvent:(NSEvent*)event;

- (void)releaseAllPressedKeys;
- (void)shutdown;

@end
