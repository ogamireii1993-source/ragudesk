#import "mac_host.hpp"
#import "mac_strings.hpp"
#include "../../core/keycodes.hpp"
#include "../../core/session.hpp"

#import <Cocoa/Cocoa.h>
#import <CoreGraphics/CoreGraphics.h>
#import <CoreVideo/CoreVideo.h>
#import <ScreenCaptureKit/ScreenCaptureKit.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <dispatch/dispatch.h>

namespace {
CGEventFlags modifiers_to_cgflags(uint16_t modifiers) {
    CGEventFlags flags = 0;
    if (modifiers & (novadesk::MOD_LSHIFT | novadesk::MOD_RSHIFT)) flags |= kCGEventFlagMaskShift;
    if (modifiers & (novadesk::MOD_LCTRL | novadesk::MOD_RCTRL)) flags |= kCGEventFlagMaskControl;
    if (modifiers & (novadesk::MOD_LALT | novadesk::MOD_RALT)) flags |= kCGEventFlagMaskAlternate;
    if (modifiers & (novadesk::MOD_LGUI | novadesk::MOD_RGUI)) flags |= kCGEventFlagMaskCommand;
    if (modifiers & novadesk::MOD_CAPS) flags |= kCGEventFlagMaskAlphaShift;
    return flags;
}
} // namespace

API_AVAILABLE(macos(12.3))
@interface NDSCOutput : NSObject <SCStreamOutput>
- (void)setOwner:(novadesk::MacScreenCapture*)owner;
- (void)detachOwner;
@end

@implementation NDSCOutput {
    std::atomic<novadesk::MacScreenCapture*> _owner;
}

- (void)setOwner:(novadesk::MacScreenCapture*)owner {
    _owner.store(owner, std::memory_order_release);
}

- (void)detachOwner {
    _owner.store(nullptr, std::memory_order_release);
}

- (void)stream:(SCStream*)stream
    didOutputSampleBuffer:(CMSampleBufferRef)sampleBuffer
                   ofType:(SCStreamOutputType)type {
    (void)stream;
    novadesk::MacScreenCapture* owner = _owner.load(std::memory_order_acquire);
    if (type != SCStreamOutputTypeScreen || !owner || !sampleBuffer) return;
    if (!CMSampleBufferIsValid(sampleBuffer) || !CMSampleBufferDataIsReady(sampleBuffer)) return;
    CFArrayRef attachments = CMSampleBufferGetSampleAttachmentsArray(sampleBuffer, false);
    if (attachments && CFArrayGetCount(attachments) > 0) {
        NSDictionary* info = (__bridge NSDictionary*)CFArrayGetValueAtIndex(attachments, 0);
        NSNumber* status = info[SCStreamFrameInfoStatus];
        if (status && status.integerValue != SCFrameStatusComplete) return;
    }
    CVPixelBufferRef img = CMSampleBufferGetImageBuffer(sampleBuffer);
    if (!img || CVPixelBufferGetPixelFormatType(img) != kCVPixelFormatType_32BGRA) return;
    const size_t width = CVPixelBufferGetWidth(img);
    if (!width || !CVPixelBufferGetHeight(img) || CVPixelBufferGetBytesPerRow(img) < width * 4) return;
    owner->on_new_pixel_buffer(img);
}
@end

namespace novadesk {

MacScreenCapture::MacScreenCapture() {
    list_displays();
}

MacScreenCapture::~MacScreenCapture() {
    end_session();
}

void MacScreenCapture::end_session() {
    stop_sc_stream();
    if (in_use_) CVPixelBufferRelease(in_use_);
    in_use_ = nullptr;
}

std::vector<RemoteDisplayInfo> MacScreenCapture::list_displays() {
    std::lock_guard<std::mutex> lk(mu_);
    displays_.clear();
    display_ids_.clear();

    CGDirectDisplayID ids[16]{};
    uint32_t count = 0;
    if (CGGetActiveDisplayList(16, ids, &count) == kCGErrorSuccess) {
        for (uint32_t i = 0; i < count; ++i) {
            CGRect r = CGDisplayBounds(ids[i]);
            RemoteDisplayInfo d;
            d.index = static_cast<uint16_t>(i);
            d.x = static_cast<int32_t>(r.origin.x);
            d.y = static_cast<int32_t>(r.origin.y);
            d.width = static_cast<uint16_t>(r.size.width);
            d.height = static_cast<uint16_t>(r.size.height);
            d.is_primary = CGDisplayIsMain(ids[i]) ? 1 : 0;
            uint16_t hz = 60;
            CGDisplayModeRef mode = CGDisplayCopyDisplayMode(ids[i]);
            if (mode) {
                double rate = CGDisplayModeGetRefreshRate(mode);
                if (rate > 1.0) hz = static_cast<uint16_t>(std::lround(rate));
                CGDisplayModeRelease(mode);
            }
            d.refresh_hz = hz;
            d.name = "MacDisplay-" + std::to_string(i + 1);
            displays_.push_back(std::move(d));
            display_ids_.push_back(ids[i]);
        }
    }
    return displays_;
}

bool MacScreenCapture::select_display(uint16_t index) {
    uint32_t did = 0, w = 0, h = 0;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (displays_.empty()) return false;
        if (index >= displays_.size()) index = 0;
        did = display_ids_[index];
        w = displays_[index].width;
        h = displays_[index].height;
    }
    return start_sc_stream(did, w, h);
}

void MacScreenCapture::stop_sc_stream() {
    if (@available(macOS 12.3, *)) {
        void* raw_stream = nullptr;
        void* raw_delegate = nullptr;
        void* raw_queue = nullptr;
        {
            std::lock_guard<std::mutex> lk(sc_mu_);
            raw_stream = sc_stream_;
            raw_delegate = sc_delegate_;
            raw_queue = sc_queue_;
            sc_stream_ = nullptr;
            sc_delegate_ = nullptr;
            sc_queue_ = nullptr;
        }
        if (raw_delegate) {
            NDSCOutput* del = (__bridge_transfer NDSCOutput*)raw_delegate;
            [del detachOwner];
        }
        if (raw_stream) {
            SCStream* s = (__bridge_transfer SCStream*)raw_stream;
            dispatch_semaphore_t sem = dispatch_semaphore_create(0);
            [s stopCaptureWithCompletionHandler:^(NSError*) {
                dispatch_semaphore_signal(sem);
            }];
            dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 1 * NSEC_PER_SEC));
        }
        if (raw_queue) {
            dispatch_queue_t q = (__bridge_transfer dispatch_queue_t)raw_queue;
            dispatch_sync(q, ^{});
        }
    }
    // A newly selected display must never inherit the previous desktop.
    std::lock_guard<std::mutex> lk(frame_mu_);
    if (latest_) CVPixelBufferRelease(latest_);
    latest_ = nullptr;
}

bool MacScreenCapture::start_sc_stream(uint32_t display_id, uint32_t w, uint32_t h) {
    stop_sc_stream();
    if (@available(macOS 12.3, *)) {
        @autoreleasepool {
            // After a timeout an old completion may still run. Never capture
            // this or install a stream from that asynchronous callback.
            __block SCShareableContent* content = nil;
            dispatch_semaphore_t sem = dispatch_semaphore_create(0);
            [SCShareableContent getShareableContentExcludingDesktopWindows:NO
                                                      onScreenWindowsOnly:YES
                                                        completionHandler:^(SCShareableContent* result, NSError*) {
                content = result;
                dispatch_semaphore_signal(sem);
            }];
            if (dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 2 * NSEC_PER_SEC))) return false;
            SCDisplay* target = nil;
            for (SCDisplay* d in content.displays) {
                if (d.displayID == display_id) {
                    target = d;
                    break;
                }
            }
            if (!target) return false;

            SCContentFilter* filter = [[SCContentFilter alloc] initWithDisplay:target excludingWindows:@[]];
            SCStreamConfiguration* cfg = [[SCStreamConfiguration alloc] init];
            cfg.width = std::max<uint32_t>(2, w & ~1u);
            cfg.height = std::max<uint32_t>(2, h & ~1u);
            cfg.pixelFormat = kCVPixelFormatType_32BGRA;
            cfg.colorSpaceName = kCGColorSpaceSRGB;
            // The host paces encoding at the requested FPS. One surface may
            // still be encoding while another awaits the next capture.
            cfg.minimumFrameInterval = CMTimeMake(1, 144);
            cfg.queueDepth = 4;
            cfg.showsCursor = YES;
            cfg.scalesToFit = YES;

            NDSCOutput* del = [[NDSCOutput alloc] init];
            SCStream* stream = [[SCStream alloc] initWithFilter:filter configuration:cfg delegate:nil];
            dispatch_queue_t q = dispatch_queue_create("com.novadesk.sc", DISPATCH_QUEUE_SERIAL);
            NSError* addErr = nil;
            if (![stream addStreamOutput:del type:SCStreamOutputTypeScreen sampleHandlerQueue:q error:&addErr]) {
                return false;
            }
            [del setOwner:this];
            __block BOOL started = NO;
            [stream startCaptureWithCompletionHandler:^(NSError* error) {
                started = (error == nil);
                dispatch_semaphore_signal(sem);
            }];
            if (dispatch_semaphore_wait(sem, dispatch_time(DISPATCH_TIME_NOW, 2 * NSEC_PER_SEC)) || !started) {
                [del detachOwner];
                [stream stopCaptureWithCompletionHandler:^(NSError*) {}];
                dispatch_sync(q, ^{});
                return false;
            }
            std::lock_guard<std::mutex> lk(sc_mu_);
            sc_delegate_ = (__bridge_retained void*)del;
            sc_stream_ = (__bridge_retained void*)stream;
            sc_queue_ = (__bridge_retained void*)q;
            return true;
        }
    }
    return false;
}

void MacScreenCapture::on_new_pixel_buffer(CVPixelBufferRef buffer) {
    std::lock_guard<std::mutex> lk(frame_mu_);
    if (latest_) CVPixelBufferRelease(latest_);
    latest_ = CVPixelBufferRetain(buffer);
    frame_ts_us_ = steady_now_us();
}

bool MacScreenCapture::capture_frame(CapturedFrame& out_frame) {
    std::lock_guard<std::mutex> lk(frame_mu_);
    if (in_use_) CVPixelBufferRelease(in_use_);
    in_use_ = nullptr;
    if (!latest_) return false;
    // Hold a second reference independently of incoming captures. Idle
    // desktops may still need a fresh keyframe in response to a client PLI.
    in_use_ = CVPixelBufferRetain(latest_);
    out_frame.width = static_cast<uint32_t>(CVPixelBufferGetWidth(in_use_));
    out_frame.height = static_cast<uint32_t>(CVPixelBufferGetHeight(in_use_));
    out_frame.stride = static_cast<uint32_t>(CVPixelBufferGetBytesPerRow(in_use_));
    out_frame.capture_ts_us = frame_ts_us_;
    out_frame.bgra_data = nullptr;
    out_frame.native_pixel_buffer = in_use_;
    return true;
}

bool MacScreenCapture::query_cursor(CursorImage&, uint32_t&) {
    return false; // ScreenCaptureKit draws cursor directly when showsCursor=YES
}

void MacScreenCapture::set_privacy_mode(bool) {}

// ============================================================================
// MacInputInjector
// ============================================================================
void MacInputInjector::set_display_bounds(int32_t x, int32_t y, uint32_t w, uint32_t h) {
    std::lock_guard<std::mutex> lk(mu_);
    bounds_x_ = x;
    bounds_y_ = y;
    bounds_w_ = std::max<uint32_t>(1, w);
    bounds_h_ = std::max<uint32_t>(1, h);
}

void MacInputInjector::inject_mouse_move(float x, float y, bool relative) {
    std::lock_guard<std::mutex> lk(mu_);
    if (relative) {
        cur_x_ = std::clamp<double>(cur_x_ + x, bounds_x_, bounds_x_ + bounds_w_ - 1.0);
        cur_y_ = std::clamp<double>(cur_y_ + y, bounds_y_, bounds_y_ + bounds_h_ - 1.0);
    } else {
        cur_x_ = bounds_x_ + std::clamp(x, 0.0f, 1.0f) * (bounds_w_ - 1.0);
        cur_y_ = bounds_y_ + std::clamp(y, 0.0f, 1.0f) * (bounds_h_ - 1.0);
    }
    CGEventType t = left_down_ ? kCGEventLeftMouseDragged
                  : (right_down_ ? kCGEventRightMouseDragged : kCGEventMouseMoved);
    CGEventRef ev = CGEventCreateMouseEvent(nullptr, t, CGPointMake(cur_x_, cur_y_), kCGMouseButtonLeft);
    if (ev) {
        if (relative) {
            CGEventSetDoubleValueField(ev, kCGMouseEventDeltaX, x);
            CGEventSetDoubleValueField(ev, kCGMouseEventDeltaY, y);
        }
        CGEventPost(kCGHIDEventTap, ev);
        CFRelease(ev);
    }
}

void MacInputInjector::inject_mouse_button(uint8_t button, bool down, float norm_x, float norm_y) {
    std::lock_guard<std::mutex> lk(mu_);
    if (norm_x >= 0.0f && norm_y >= 0.0f) {
        cur_x_ = bounds_x_ + std::clamp(norm_x, 0.0f, 1.0f) * (bounds_w_ - 1.0);
        cur_y_ = bounds_y_ + std::clamp(norm_y, 0.0f, 1.0f) * (bounds_h_ - 1.0);
    }
    if (down) {
        auto now = std::chrono::steady_clock::now();
        if (button == last_click_btn_ &&
            (now - last_click_ts_) <= std::chrono::milliseconds(500) &&
            std::hypot(cur_x_ - last_click_x_, cur_y_ - last_click_y_) <= 5.0) {
            click_count_ = std::min<int64_t>(click_count_ + 1, 3);
        } else {
            click_count_ = 1;
        }
        last_click_btn_ = button;
        last_click_x_ = cur_x_;
        last_click_y_ = cur_y_;
        last_click_ts_ = now;
    }

    CGEventType t = kCGEventLeftMouseDown;
    CGMouseButton b = kCGMouseButtonLeft;
    if (button == 3) {
        b = kCGMouseButtonRight;
        t = down ? kCGEventRightMouseDown : kCGEventRightMouseUp;
        right_down_ = down;
    } else if (button == 2) {
        b = kCGMouseButtonCenter;
        t = down ? kCGEventOtherMouseDown : kCGEventOtherMouseUp;
        mid_down_ = down;
    } else {
        b = kCGMouseButtonLeft;
        t = down ? kCGEventLeftMouseDown : kCGEventLeftMouseUp;
        left_down_ = down;
    }
    CGEventRef ev = CGEventCreateMouseEvent(nullptr, t, CGPointMake(cur_x_, cur_y_), b);
    if (ev) {
        CGEventSetIntegerValueField(ev, kCGMouseEventClickState, click_count_);
        CGEventPost(kCGHIDEventTap, ev);
        CFRelease(ev);
    }
}

void MacInputInjector::inject_mouse_wheel(float dx, float dy) {
    CGEventRef ev = CGEventCreateScrollWheelEvent(
        nullptr, kCGScrollEventUnitLine, 2,
        static_cast<int32_t>(std::lround(dy)),
        static_cast<int32_t>(std::lround(dx)));
    if (ev) {
        CGEventPost(kCGHIDEventTap, ev);
        CFRelease(ev);
    }
}

void MacInputInjector::inject_key(uint16_t hid_code, bool down, uint16_t modifiers) {
    uint16_t vk = hid_to_macos_vk(hid_code);
    if (vk == 0xFFFF) return;
    {
        std::lock_guard<std::mutex> lk(mu_);
        if (down) {
            pressed_keys_.insert(hid_code);
        } else {
            pressed_keys_.erase(hid_code);
        }
    }
    CGEventRef ev = CGEventCreateKeyboardEvent(nullptr, static_cast<CGKeyCode>(vk), down);
    if (ev) {
        CGEventFlags cgFlags = modifiers_to_cgflags(modifiers);
        CGEventSetFlags(ev, cgFlags);
        CGEventPost(kCGHIDEventTap, ev);
        CFRelease(ev);
    }
}

void MacInputInjector::release_all() {
    std::unordered_set<uint16_t> keys_to_release;
    double cx = 0.0, cy = 0.0;
    bool rel_left = false, rel_right = false, rel_mid = false;
    {
        std::lock_guard<std::mutex> lk(mu_);
        keys_to_release.swap(pressed_keys_);
        cx = cur_x_;
        cy = cur_y_;
        rel_left = left_down_;
        rel_right = right_down_;
        rel_mid = mid_down_;
        left_down_ = false;
        right_down_ = false;
        mid_down_ = false;
    }
    for (uint16_t hid : keys_to_release) {
        uint16_t vk = hid_to_macos_vk(hid);
        if (vk == 0xFFFF) continue;
        CGEventRef ev = CGEventCreateKeyboardEvent(nullptr, static_cast<CGKeyCode>(vk), false);
        if (ev) {
            CGEventSetFlags(ev, 0);
            CGEventPost(kCGHIDEventTap, ev);
            CFRelease(ev);
        }
    }
    auto post_up = [&](CGEventType t, CGMouseButton b) {
        CGEventRef ev = CGEventCreateMouseEvent(nullptr, t, CGPointMake(cx, cy), b);
        if (ev) {
            CGEventPost(kCGHIDEventTap, ev);
            CFRelease(ev);
        }
    };
    if (rel_left) post_up(kCGEventLeftMouseUp, kCGMouseButtonLeft);
    if (rel_right) post_up(kCGEventRightMouseUp, kCGMouseButtonRight);
    if (rel_mid) post_up(kCGEventOtherMouseUp, kCGMouseButtonCenter);
}

// ============================================================================
// MacClipboard
// ============================================================================
void MacClipboard::start(std::function<void(const std::string&)> on_local_change) {
    stop();
    on_change_ = std::move(on_local_change);
    running_ = true;
    thread_ = std::thread(&MacClipboard::run, this);
}

void MacClipboard::stop() {
    running_ = false;
    if (thread_.joinable()) thread_.join();
}

void MacClipboard::set_text(const std::string& text) {
    std::lock_guard<std::mutex> lk(mu_);
    last_text_ = text;
    std::string copy = text;
    dispatch_async(dispatch_get_main_queue(), ^{
        @autoreleasepool {
            NSPasteboard* pb = [NSPasteboard generalPasteboard];
            [pb clearContents];
            [pb setString:ragudesk_ui::safeNSString(copy) forType:NSPasteboardTypeString];
        }
    });
}

void MacClipboard::run() {
    NSInteger last_count = -1;
    while (running_) {
        @autoreleasepool {
            NSPasteboard* pb = [NSPasteboard generalPasteboard];
            NSInteger cc = pb.changeCount;
            if (cc != last_count) {
                last_count = cc;
                NSString* s = [pb stringForType:NSPasteboardTypeString];
                if (s && s.length > 0) {
                    std::string txt(s.UTF8String);
                    bool notify = false;
                    {
                        std::lock_guard<std::mutex> lk(mu_);
                        if (txt != last_text_) {
                            last_text_ = txt;
                            notify = true;
                        }
                    }
                    if (notify && on_change_) on_change_(txt);
                }
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }
}

} // namespace novadesk
