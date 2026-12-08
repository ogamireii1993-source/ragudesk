#import <ApplicationServices/ApplicationServices.h>
#import <Cocoa/Cocoa.h>
#import <QuartzCore/QuartzCore.h>
#import "mac_audio.hpp"
#import "mac_client_window.hpp"
#import "mac_file_manager.hpp"
#import "mac_host.hpp"
#import "mac_videotoolbox.hpp"

#include "../../core/discovery.hpp"
#include "../../core/host_engine.hpp"
#include "../../core/net_socket.hpp"
#include "../../core/relay.hpp"
#include "../../core/session.hpp"
#include "../../core/trust_store.hpp"
#include "../common/opus_codec.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <signal.h>
#include <string>
#include <vector>

namespace {
NSColor* ndColor(double r, double g, double b, double a = 1.0) {
    return [NSColor colorWithSRGBRed:r green:g blue:b alpha:a];
}

// Coral-Obsidian Exact sRGB Palette (matching docs/images/linux-host-ui.png)
NSColor* kBgTop()        { return ndColor(0x0E / 255.0, 0x13 / 255.0, 0x1D / 255.0); }
NSColor* kBgBottom()     { return ndColor(0x0A / 255.0, 0x0E / 255.0, 0x15 / 255.0); }
NSColor* kBgSidebar()    { return ndColor(0x11 / 255.0, 0x17 / 255.0, 0x22 / 255.0); }
NSColor* kBgSurface()    { return ndColor(0x16 / 255.0, 0x1E / 255.0, 0x2B / 255.0); }
NSColor* kBgPinHero()    { return ndColor(0x16 / 255.0, 0x1C / 255.0, 0x29 / 255.0); }
NSColor* kBgInput()      { return ndColor(0x0E / 255.0, 0x13 / 255.0, 0x1C / 255.0); }
NSColor* kBgSecondary()  { return ndColor(0x20 / 255.0, 0x28 / 255.0, 0x38 / 255.0); }
NSColor* kBgSecHover()   { return ndColor(0x29 / 255.0, 0x33 / 255.0, 0x47 / 255.0); }
NSColor* kBgNavHover()   { return ndColor(0x1A / 255.0, 0x22 / 255.0, 0x31 / 255.0); }
NSColor* kBgPillVer()    { return ndColor(0x1E / 255.0, 0x26 / 255.0, 0x34 / 255.0); }
NSColor* kBgDropZone()   { return ndColor(0x14 / 255.0, 0x1B / 255.0, 0x27 / 255.0); }
NSColor* kBorderHair(double a = 0.08) { return ndColor(1.0, 1.0, 1.0, a); }
NSColor* kCoralStart()   { return ndColor(0xE9 / 255.0, 0x53 / 255.0, 0x4F / 255.0); }
NSColor* kCoralEnd()     { return ndColor(0xF4 / 255.0, 0x7A / 255.0, 0x60 / 255.0); }
NSColor* kCoralGlowBdr() { return ndColor(0xF4 / 255.0, 0xA2 / 255.0, 0x84 / 255.0, 0.50); }
NSColor* kCoralTintTxt() { return ndColor(0xFC / 255.0, 0xA5 / 255.0, 0xA5 / 255.0); }
NSColor* kEmerald()      { return ndColor(0x34 / 255.0, 0xD3 / 255.0, 0x99 / 255.0); }
NSColor* kEmeraldBar()   { return ndColor(0x22 / 255.0, 0xC5 / 255.0, 0x94 / 255.0); }
NSColor* kEmeraldBg()    { return ndColor(0x13 / 255.0, 0x34 / 255.0, 0x29 / 255.0); }
NSColor* kEmeraldBdr()   { return ndColor(0x34 / 255.0, 0xD3 / 255.0, 0x99 / 255.0, 0.42); }
NSColor* kFailRed()      { return ndColor(0xF8 / 255.0, 0x71 / 255.0, 0x71 / 255.0); }
NSColor* kTextPrimary()  { return ndColor(0xF8 / 255.0, 0xFA / 255.0, 0xFC / 255.0); }
NSColor* kTextBody()     { return ndColor(0xF1 / 255.0, 0xF5 / 255.0, 0xF9 / 255.0); }
NSColor* kTextSec()      { return ndColor(0x94 / 255.0, 0xA3 / 255.0, 0xB8 / 255.0); }
NSColor* kTextBtnSec()   { return ndColor(0xE2 / 255.0, 0xE8 / 255.0, 0xF0 / 255.0); }
NSColor* kTextMuted()    { return ndColor(0x7D / 255.0, 0x8B / 255.0, 0x9D / 255.0); }
NSColor* kTextMono()     { return ndColor(0x8A / 255.0, 0x96 / 255.0, 0xA8 / 255.0); }
NSColor* kTextFooter()   { return ndColor(0x64 / 255.0, 0x74 / 255.0, 0x8B / 255.0); }
NSColor* kTrough()       { return ndColor(0x1F / 255.0, 0x29 / 255.0, 0x37 / 255.0); }
NSColor* kCyan()         { return ndColor(0x06 / 255.0, 0xB6 / 255.0, 0xD4 / 255.0); }
NSColor* kCyanText()     { return ndColor(0x67 / 255.0, 0xE8 / 255.0, 0xF9 / 255.0); }
NSColor* kCyanBg()       { return ndColor(0x06 / 255.0, 0xB6 / 255.0, 0xD4 / 255.0, 0.14); }
NSColor* kCyanBdr()      { return ndColor(0x06 / 255.0, 0xB6 / 255.0, 0xD4 / 255.0, 0.34); }

NSString* safeNSString(const std::string& s) {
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

NSString* formatByteCount(uint64_t b) {
    if (b < 1024ULL) return [NSString stringWithFormat:@"%llu B", static_cast<unsigned long long>(b)];
    if (b < 1024ULL * 1024ULL) return [NSString stringWithFormat:@"%.1f KB", b / 1024.0];
    if (b < 1024ULL * 1024ULL * 1024ULL) return [NSString stringWithFormat:@"%.1f MB", b / (1024.0 * 1024.0)];
    return [NSString stringWithFormat:@"%.2f GB", b / (1024.0 * 1024.0 * 1024.0)];
}

struct NDTransferRecord {
    uint32_t transferId = 0;
    std::string filename;
    std::string fullPath;
    bool incoming = true;
    uint64_t bytesDone = 0;
    uint64_t totalBytes = 0;
    bool completed = false;
    bool failed = false;
    double speedMBps = 0.0;
    std::chrono::steady_clock::time_point lastTs{};
    uint64_t lastBytes = 0;
};
} // namespace

// ============================================================================
// Custom AppKit Coral-Obsidian Components (100% Native Cocoa, Zero WebView)
// ============================================================================

@interface NDFlippedView : NSView
@end

@implementation NDFlippedView
- (BOOL)isFlipped {
    return YES;
}
@end

@interface NDGradientView : NSView
- (instancetype)initWithTopColor:(NSColor*)top bottomColor:(NSColor*)bottom
                      startPoint:(CGPoint)sp endPoint:(CGPoint)ep;
@end

@implementation NDGradientView {
    CAGradientLayer* _grad;
}

- (instancetype)initWithTopColor:(NSColor*)top bottomColor:(NSColor*)bottom
                      startPoint:(CGPoint)sp endPoint:(CGPoint)ep {
    self = [super initWithFrame:NSZeroRect];
    if (self) {
        self.wantsLayer = YES;
        _grad = [CAGradientLayer layer];
        _grad.colors = @[(id)top.CGColor, (id)bottom.CGColor];
        _grad.startPoint = sp;
        _grad.endPoint = ep;
        [self.layer addSublayer:_grad];
    }
    return self;
}

- (void)layout {
    [super layout];
    _grad.frame = self.bounds;
}

@end

@interface NDPaddedTextFieldCell : NSTextFieldCell
@property(nonatomic, assign) CGFloat leftPad;
@property(nonatomic, assign) CGFloat rightPad;
@end

@implementation NDPaddedTextFieldCell

- (NSRect)adjustedFrameForRect:(NSRect)rect {
    CGFloat lp = (_leftPad > 0.0) ? _leftPad : 9.0;
    CGFloat rp = (_rightPad > 0.0) ? _rightPad : 9.0;
    CGFloat w = std::max<CGFloat>(0.0, rect.size.width - lp - rp);
    NSFont* f = self.font ?: [NSFont systemFontOfSize:12];
    CGFloat lineH = std::ceil(f.ascender - f.descender + f.leading);
    CGFloat dy = std::max<CGFloat>(0.0, std::floor((rect.size.height - lineH) * 0.5));
    CGFloat h = std::max<CGFloat>(lineH, rect.size.height - dy);
    return NSMakeRect(rect.origin.x + lp, rect.origin.y + dy, w, h);
}

- (void)drawInteriorWithFrame:(NSRect)cellFrame inView:(NSView*)controlView {
    [super drawInteriorWithFrame:[self adjustedFrameForRect:cellFrame] inView:controlView];
}

- (void)editWithFrame:(NSRect)rect inView:(NSView*)controlView editor:(NSText*)textObj
             delegate:(id)delegate event:(NSEvent*)event {
    [super editWithFrame:[self adjustedFrameForRect:rect] inView:controlView editor:textObj delegate:delegate event:event];
}

- (void)selectWithFrame:(NSRect)rect inView:(NSView*)controlView editor:(NSText*)textObj
               delegate:(id)delegate start:(NSInteger)selStart length:(NSInteger)selLength {
    [super selectWithFrame:[self adjustedFrameForRect:rect] inView:controlView editor:textObj delegate:delegate
                     start:selStart length:selLength];
}
@end

typedef NS_ENUM(NSInteger, NDButtonStyle) {
    NDButtonStylePrimaryCoral = 0,
    NDButtonStyleSecondaryDark = 1,
    NDButtonStyleDangerSubtle = 2,
    NDButtonStyleFilterIdle = 3,
    NDButtonStyleFilterActive = 4,
    NDButtonStyleWarmSubtle = 5,
};

@interface NDPillButton : NSButton
@property(nonatomic, assign) NDButtonStyle pillStyle;
- (void)setSymbol:(NSString*)sym;
+ (instancetype)buttonWithTitle:(NSString*)title
                         symbol:(NSString*)sym
                          style:(NDButtonStyle)style
                         target:(id)target
                         action:(SEL)action;
@end

@implementation NDPillButton {
    CAGradientLayer* _grad;
    NSTrackingArea* _track;
    BOOL _hovered;
    NSImageView* _iconView;
    NSTextField* _labelView;
}

+ (instancetype)buttonWithTitle:(NSString*)title
                         symbol:(NSString*)sym
                          style:(NDButtonStyle)style
                         target:(id)target
                         action:(SEL)action {
    NDPillButton* b = [[NDPillButton alloc] initWithFrame:NSZeroRect];
    b.pillStyle = style;
    b.bordered = NO;
    b.target = target;
    b.action = action;
    b.font = [NSFont systemFontOfSize:12 weight:NSFontWeightSemibold];
    b.wantsLayer = YES;
    b.layer.masksToBounds = YES;
    b.layer.cornerRadius = (style == NDButtonStyleDangerSubtle)
        ? 10.0
        : ((style == NDButtonStyleFilterIdle || style == NDButtonStyleFilterActive) ? 6.5 : 8.0);

    b->_labelView = [NSTextField labelWithString:(title ?: @"")];
    b->_labelView.font = b.font;
    b->_labelView.alignment = NSTextAlignmentCenter;
    b->_labelView.lineBreakMode = NSLineBreakByTruncatingTail;
    b->_labelView.translatesAutoresizingMaskIntoConstraints = NO;
    b.title = title ?: @"";

    NSStackView* contentStack = nil;
    if (sym.length > 0 && (title.length > 0)) {
        b->_iconView = [[NSImageView alloc] init];
        if (@available(macOS 11.0, *)) {
            b->_iconView.image = [NSImage imageWithSystemSymbolName:sym accessibilityDescription:title];
            b->_iconView.symbolConfiguration = [NSImageSymbolConfiguration configurationWithPointSize:11.5 weight:NSFontWeightSemibold];
        }
        b->_iconView.translatesAutoresizingMaskIntoConstraints = NO;
        [b->_iconView.widthAnchor constraintEqualToConstant:14].active = YES;
        [b->_iconView.heightAnchor constraintEqualToConstant:14].active = YES;
        contentStack = [NSStackView stackViewWithViews:@[b->_iconView, b->_labelView]];
    } else if (sym.length > 0) {
        b->_iconView = [[NSImageView alloc] init];
        if (@available(macOS 11.0, *)) {
            b->_iconView.image = [NSImage imageWithSystemSymbolName:sym accessibilityDescription:@"Action"];
            b->_iconView.symbolConfiguration = [NSImageSymbolConfiguration configurationWithPointSize:12.5 weight:NSFontWeightSemibold];
        }
        b->_iconView.translatesAutoresizingMaskIntoConstraints = NO;
        [b->_iconView.widthAnchor constraintEqualToConstant:15].active = YES;
        [b->_iconView.heightAnchor constraintEqualToConstant:15].active = YES;
        contentStack = [NSStackView stackViewWithViews:@[b->_iconView]];
    } else {
        contentStack = [NSStackView stackViewWithViews:@[b->_labelView]];
    }
    contentStack.orientation = NSUserInterfaceLayoutOrientationHorizontal;
    contentStack.alignment = NSLayoutAttributeCenterY;
    contentStack.spacing = 6;
    contentStack.translatesAutoresizingMaskIntoConstraints = NO;
    [b addSubview:contentStack];

    CGFloat hPad = (style == NDButtonStyleFilterIdle || style == NDButtonStyleFilterActive) ? 9.0 : 8.0;
    [NSLayoutConstraint activateConstraints:@[
        [contentStack.centerXAnchor constraintEqualToAnchor:b.centerXAnchor],
        [contentStack.centerYAnchor constraintEqualToAnchor:b.centerYAnchor],
        [contentStack.leadingAnchor constraintGreaterThanOrEqualToAnchor:b.leadingAnchor constant:hPad],
        [contentStack.trailingAnchor constraintLessThanOrEqualToAnchor:b.trailingAnchor constant:-hPad]
    ]];

    [b refreshVisuals];
    return b;
}

- (void)setSymbol:(NSString*)sym {
    if (!_iconView) return;
    if (@available(macOS 11.0, *)) {
        _iconView.image = sym.length > 0
            ? [NSImage imageWithSystemSymbolName:sym accessibilityDescription:self.title]
            : nil;
    }
    [self refreshVisuals];
}

- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
}

- (NSView*)hitTest:(NSPoint)point {
    NSPoint local = [self convertPoint:point fromView:self.superview];
    return NSPointInRect(local, self.bounds) ? self : nil;
}

- (void)setFont:(NSFont*)font {
    [super setFont:font];
    if (_labelView && font) _labelView.font = font;
}

- (void)setTitle:(NSString*)title {
    [super setTitle:title ?: @""];
    if (_labelView) _labelView.stringValue = title ?: @"";
    [self refreshVisuals];
}

- (void)setEnabled:(BOOL)enabled {
    [super setEnabled:enabled];
    [self refreshVisuals];
}

- (void)setPillStyle:(NDButtonStyle)pillStyle {
    _pillStyle = pillStyle;
    self.wantsLayer = YES;
    self.layer.masksToBounds = YES;
    self.layer.cornerRadius = (pillStyle == NDButtonStyleDangerSubtle)
        ? 10.0
        : ((pillStyle == NDButtonStyleFilterIdle || pillStyle == NDButtonStyleFilterActive) ? 6.5 : 8.0);
    if (_grad) _grad.cornerRadius = self.layer.cornerRadius;
    [self refreshVisuals];
}

- (void)updateTrackingAreas {
    [super updateTrackingAreas];
    if (_track) [self removeTrackingArea:_track];
    _track = [[NSTrackingArea alloc]
        initWithRect:self.bounds
             options:(NSTrackingMouseEnteredAndExited | NSTrackingActiveAlways | NSTrackingInVisibleRect)
               owner:self
            userInfo:nil];
    [self addTrackingArea:_track];
}

- (void)mouseEntered:(NSEvent*)event {
    [super mouseEntered:event];
    _hovered = YES;
    [self refreshVisuals];
}

- (void)mouseExited:(NSEvent*)event {
    [super mouseExited:event];
    _hovered = NO;
    [self refreshVisuals];
}

- (void)layout {
    [super layout];
    if (_grad) _grad.frame = self.bounds;
}

- (void)refreshVisuals {
    self.wantsLayer = YES;
    self.alphaValue = self.enabled ? 1.0 : ((_pillStyle == NDButtonStyleSecondaryDark) ? 0.58 : 0.48);
    if (_pillStyle == NDButtonStylePrimaryCoral) {
        if (!_grad) {
            _grad = [CAGradientLayer layer];
            _grad.startPoint = CGPointMake(0.0, 0.5);
            _grad.endPoint = CGPointMake(1.0, 0.5);
            _grad.cornerRadius = self.layer.cornerRadius;
            [self.layer insertSublayer:_grad atIndex:0];
        }
        _grad.colors = @[(id)kCoralStart().CGColor, (id)kCoralEnd().CGColor];
        _grad.opacity = (_hovered && self.enabled) ? 0.90f : 1.0f;
        _grad.frame = self.bounds;
        self.layer.backgroundColor = [NSColor clearColor].CGColor;
        self.layer.borderWidth = 0.0;
        _labelView.textColor = [NSColor whiteColor];
        if (@available(macOS 10.14, *)) {
            _iconView.contentTintColor = [NSColor whiteColor];
        }
    } else if (_pillStyle == NDButtonStyleDangerSubtle) {
        if (_grad) {
            [_grad removeFromSuperlayer];
            _grad = nil;
        }
        BOOL hot = (_hovered && self.enabled);
        self.layer.backgroundColor = hot
            ? kCoralStart().CGColor
            : [kCoralStart() colorWithAlphaComponent:0.12].CGColor;
        self.layer.borderWidth = 1.0;
        self.layer.borderColor = hot
            ? kCoralStart().CGColor
            : [kCoralStart() colorWithAlphaComponent:0.36].CGColor;
        NSColor* fg = hot ? [NSColor whiteColor] : kCoralTintTxt();
        _labelView.textColor = fg;
        if (@available(macOS 10.14, *)) {
            _iconView.contentTintColor = fg;
        }
    } else if (_pillStyle == NDButtonStyleWarmSubtle) {
        if (_grad) {
            [_grad removeFromSuperlayer];
            _grad = nil;
        }
        BOOL hot = (_hovered && self.enabled);
        self.layer.backgroundColor = ndColor(0xE9 / 255.0, 0x53 / 255.0, 0x4F / 255.0, hot ? 0.24 : 0.14).CGColor;
        self.layer.borderWidth = 1.0;
        self.layer.borderColor = ndColor(0xF4 / 255.0, 0x7A / 255.0, 0x60 / 255.0, hot ? 0.56 : 0.34).CGColor;
        NSColor* fg = hot ? [NSColor whiteColor] : ndColor(0xFC / 255.0, 0xC5 / 255.0, 0xB8 / 255.0);
        _labelView.textColor = fg;
        if (@available(macOS 10.14, *)) {
            _iconView.contentTintColor = fg;
        }
    } else if (_pillStyle == NDButtonStyleFilterActive) {
        if (_grad) {
            [_grad removeFromSuperlayer];
            _grad = nil;
        }
        self.layer.backgroundColor = ndColor(0x28 / 255.0, 0x33 / 255.0, 0x47 / 255.0).CGColor;
        self.layer.borderWidth = 1.0;
        self.layer.borderColor = kBorderHair(0.16).CGColor;
        _labelView.textColor = [NSColor whiteColor];
        if (@available(macOS 10.14, *)) {
            _iconView.contentTintColor = [NSColor whiteColor];
        }
    } else if (_pillStyle == NDButtonStyleFilterIdle) {
        if (_grad) {
            [_grad removeFromSuperlayer];
            _grad = nil;
        }
        BOOL hot = (_hovered && self.enabled);
        self.layer.backgroundColor = hot ? ndColor(1.0, 1.0, 1.0, 0.06).CGColor : [NSColor clearColor].CGColor;
        self.layer.borderWidth = 0.0;
        NSColor* fg = hot ? kTextPrimary() : kTextSec();
        _labelView.textColor = fg;
        if (@available(macOS 10.14, *)) {
            _iconView.contentTintColor = fg;
        }
    } else {
        if (_grad) {
            [_grad removeFromSuperlayer];
            _grad = nil;
        }
        BOOL hot = (_hovered && self.enabled);
        self.layer.backgroundColor = hot ? kBgSecHover().CGColor : kBgSecondary().CGColor;
        self.layer.borderWidth = 1.0;
        self.layer.borderColor = kBorderHair(hot ? 0.18 : 0.10).CGColor;
        _labelView.textColor = kTextBtnSec();
        if (@available(macOS 10.14, *)) {
            _iconView.contentTintColor = kTextBtnSec();
        }
    }
}

@end

@interface NDNavButton : NSButton
@property(nonatomic, assign) BOOL navActive;
@property(nonatomic, assign) BOOL drawerOpen;
@property(nonatomic, assign) BOOL compactTopStyle;
@property(nonatomic, assign) NSInteger badgeCount;
+ (instancetype)navWithTitle:(NSString*)title
                      symbol:(NSString*)sym
                         tag:(NSInteger)tag
                      target:(id)target
                      action:(SEL)action;
+ (instancetype)topNavWithTitle:(NSString*)title
                         symbol:(NSString*)sym
                            tag:(NSInteger)tag
                         target:(id)target
                         action:(SEL)action;
@end

@implementation NDNavButton {
    CAGradientLayer* _grad;
    NSTrackingArea* _track;
    BOOL _hovered;
    NSImageView* _iconView;
    NSTextField* _labelView;
    NSView* _badgePill;
    NSTextField* _badgeView;
}

+ (instancetype)buildNavWithTitle:(NSString*)title
                           symbol:(NSString*)sym
                              tag:(NSInteger)tag
                           target:(id)target
                           action:(SEL)action
                          compact:(BOOL)compact {
    NDNavButton* b = [[NDNavButton alloc] initWithFrame:NSZeroRect];
    b.tag = tag;
    b.target = target;
    b.action = action;
    b.compactTopStyle = compact;
    b.bordered = NO;
    b.title = @"";
    b.wantsLayer = YES;
    b.layer.cornerRadius = compact ? 8.0 : 10.0;
    b.translatesAutoresizingMaskIntoConstraints = NO;
    [b.heightAnchor constraintEqualToConstant:(compact ? 30.0 : 38.0)].active = YES;

    b->_iconView = [[NSImageView alloc] init];
    if (@available(macOS 11.0, *)) {
        b->_iconView.image = [NSImage imageWithSystemSymbolName:sym accessibilityDescription:title];
        b->_iconView.symbolConfiguration = [NSImageSymbolConfiguration
            configurationWithPointSize:(compact ? 12.5 : 14.0) weight:NSFontWeightMedium];
    }
    b->_iconView.translatesAutoresizingMaskIntoConstraints = NO;
    [b->_iconView.widthAnchor constraintEqualToConstant:(compact ? 14 : 16)].active = YES;
    [b->_iconView.heightAnchor constraintEqualToConstant:(compact ? 14 : 16)].active = YES;

    b->_labelView = [NSTextField labelWithString:title];
    b->_labelView.font = [NSFont systemFontOfSize:(compact ? 12.0 : 13.0) weight:NSFontWeightSemibold];
    b->_labelView.lineBreakMode = NSLineBreakByTruncatingTail;
    b->_labelView.translatesAutoresizingMaskIntoConstraints = NO;
    [b->_labelView setContentCompressionResistancePriority:compact ? NSLayoutPriorityRequired : NSLayoutPriorityDefaultLow
                                            forOrientation:NSLayoutConstraintOrientationHorizontal];

    b->_badgePill = [[NSView alloc] init];
    b->_badgePill.wantsLayer = YES;
    b->_badgePill.layer.cornerRadius = 8.5;
    b->_badgePill.layer.backgroundColor = kBgSecondary().CGColor;
    b->_badgePill.layer.borderWidth = 1.0;
    b->_badgePill.layer.borderColor = kBorderHair(0.12).CGColor;
    b->_badgePill.hidden = YES;
    b->_badgePill.translatesAutoresizingMaskIntoConstraints = NO;
    [b->_badgePill.widthAnchor constraintGreaterThanOrEqualToConstant:19].active = YES;
    [b->_badgePill.heightAnchor constraintEqualToConstant:17].active = YES;

    b->_badgeView = [NSTextField labelWithString:@""];
    b->_badgeView.font = [NSFont monospacedDigitSystemFontOfSize:10 weight:NSFontWeightBold];
    b->_badgeView.alignment = NSTextAlignmentCenter;
    b->_badgeView.textColor = kTextBtnSec();
    b->_badgeView.translatesAutoresizingMaskIntoConstraints = NO;
    [b->_badgePill addSubview:b->_badgeView];
    [NSLayoutConstraint activateConstraints:@[
        [b->_badgeView.centerXAnchor constraintEqualToAnchor:b->_badgePill.centerXAnchor],
        [b->_badgeView.centerYAnchor constraintEqualToAnchor:b->_badgePill.centerYAnchor],
        [b->_badgeView.leadingAnchor constraintGreaterThanOrEqualToAnchor:b->_badgePill.leadingAnchor constant:5],
        [b->_badgeView.trailingAnchor constraintLessThanOrEqualToAnchor:b->_badgePill.trailingAnchor constant:-5]
    ]];

    if (compact) {
        NSStackView* row = [NSStackView stackViewWithViews:@[b->_iconView, b->_labelView, b->_badgePill]];
        row.orientation = NSUserInterfaceLayoutOrientationHorizontal;
        row.alignment = NSLayoutAttributeCenterY;
        row.spacing = 6;
        row.detachesHiddenViews = YES;
        row.translatesAutoresizingMaskIntoConstraints = NO;
        [b addSubview:row];
        [NSLayoutConstraint activateConstraints:@[
            [row.centerYAnchor constraintEqualToAnchor:b.centerYAnchor],
            [row.leadingAnchor constraintEqualToAnchor:b.leadingAnchor constant:11],
            [row.trailingAnchor constraintEqualToAnchor:b.trailingAnchor constant:-11]
        ]];
    } else {
        [b addSubview:b->_iconView];
        [b addSubview:b->_labelView];
        [b addSubview:b->_badgePill];
        [NSLayoutConstraint activateConstraints:@[
            [b->_iconView.leadingAnchor constraintEqualToAnchor:b.leadingAnchor constant:12],
            [b->_iconView.centerYAnchor constraintEqualToAnchor:b.centerYAnchor],
            [b->_labelView.leadingAnchor constraintEqualToAnchor:b->_iconView.trailingAnchor constant:10],
            [b->_labelView.trailingAnchor constraintLessThanOrEqualToAnchor:b->_badgePill.leadingAnchor constant:-6],
            [b->_labelView.centerYAnchor constraintEqualToAnchor:b.centerYAnchor],
            [b->_badgePill.trailingAnchor constraintEqualToAnchor:b.trailingAnchor constant:-10],
            [b->_badgePill.centerYAnchor constraintEqualToAnchor:b.centerYAnchor]
        ]];
    }

    [b refreshVisuals];
    return b;
}

+ (instancetype)navWithTitle:(NSString*)title
                      symbol:(NSString*)sym
                         tag:(NSInteger)tag
                      target:(id)target
                      action:(SEL)action {
    return [self buildNavWithTitle:title symbol:sym tag:tag target:target action:action compact:NO];
}

+ (instancetype)topNavWithTitle:(NSString*)title
                         symbol:(NSString*)sym
                            tag:(NSInteger)tag
                         target:(id)target
                         action:(SEL)action {
    return [self buildNavWithTitle:title symbol:sym tag:tag target:target action:action compact:YES];
}

- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
}

- (NSView*)hitTest:(NSPoint)point {
    NSPoint local = [self convertPoint:point fromView:self.superview];
    return NSPointInRect(local, self.bounds) ? self : nil;
}

- (void)setBadgeCount:(NSInteger)badgeCount {
    _badgeCount = badgeCount;
    if (badgeCount > 0) {
        _badgeView.stringValue = [NSString stringWithFormat:@"%ld", (long)badgeCount];
        _badgePill.hidden = NO;
    } else {
        _badgePill.hidden = YES;
    }
}

- (void)setNavActive:(BOOL)navActive {
    _navActive = navActive;
    [self refreshVisuals];
}

- (void)setDrawerOpen:(BOOL)drawerOpen {
    _drawerOpen = drawerOpen;
    [self refreshVisuals];
}

- (void)updateTrackingAreas {
    [super updateTrackingAreas];
    if (_track) [self removeTrackingArea:_track];
    _track = [[NSTrackingArea alloc]
        initWithRect:self.bounds
             options:(NSTrackingMouseEnteredAndExited | NSTrackingActiveAlways | NSTrackingInVisibleRect)
               owner:self
            userInfo:nil];
    [self addTrackingArea:_track];
}

- (void)mouseEntered:(NSEvent*)event {
    [super mouseEntered:event];
    _hovered = YES;
    [self refreshVisuals];
}

- (void)mouseExited:(NSEvent*)event {
    [super mouseExited:event];
    _hovered = NO;
    [self refreshVisuals];
}

- (void)layout {
    [super layout];
    if (_grad) _grad.frame = self.bounds;
}

- (void)refreshVisuals {
    self.wantsLayer = YES;
    if (_navActive) {
        if (!_grad) {
            _grad = [CAGradientLayer layer];
            _grad.startPoint = CGPointMake(0.5, 1.0);
            _grad.endPoint = CGPointMake(0.5, 0.0);
            _grad.cornerRadius = 10.0;
            [self.layer insertSublayer:_grad atIndex:0];
        }
        _grad.colors = @[
            (id)ndColor(0xE9 / 255.0, 0x53 / 255.0, 0x4F / 255.0, 0.10).CGColor,
            (id)ndColor(0xF4 / 255.0, 0x7A / 255.0, 0x60 / 255.0, 0.20).CGColor
        ];
        _grad.cornerRadius = _compactTopStyle ? 8.0 : 10.0;
        _grad.frame = self.bounds;
        self.layer.backgroundColor = [NSColor clearColor].CGColor;
        self.layer.borderWidth = 1.0;
        self.layer.borderColor = ndColor(0xF4 / 255.0, 0x7A / 255.0, 0x60 / 255.0, 0.45).CGColor;
        self.layer.shadowColor = kCoralStart().CGColor;
        self.layer.shadowOpacity = 0.22f;
        self.layer.shadowRadius = 10.0;
        self.layer.shadowOffset = CGSizeMake(0.0, -2.0);
        _labelView.textColor = [NSColor whiteColor];
        if (@available(macOS 10.14, *)) {
            _iconView.contentTintColor = kCoralEnd();
        }
    } else {
        if (_grad) {
            [_grad removeFromSuperlayer];
            _grad = nil;
        }
        self.layer.shadowOpacity = 0.0f;
        if (_hovered) {
            self.layer.backgroundColor = (_compactTopStyle
                ? ndColor(0x23 / 255.0, 0x2D / 255.0, 0x40 / 255.0)
                : kBgNavHover()).CGColor;
            self.layer.borderWidth = _compactTopStyle ? 1.0 : 0.0;
            self.layer.borderColor = kBorderHair(0.14).CGColor;
            _labelView.textColor = kTextPrimary();
            if (@available(macOS 10.14, *)) _iconView.contentTintColor = kTextPrimary();
        } else if (_drawerOpen) {
            self.layer.backgroundColor = [kBgNavHover() colorWithAlphaComponent:0.85].CGColor;
            self.layer.borderWidth = 1.0;
            self.layer.borderColor = ndColor(0xF4 / 255.0, 0x7A / 255.0, 0x60 / 255.0, 0.35).CGColor;
            _labelView.textColor = kTextBody();
            if (@available(macOS 10.14, *)) _iconView.contentTintColor = kCoralEnd();
        } else {
            self.layer.backgroundColor = (_compactTopStyle
                ? ndColor(0x18 / 255.0, 0x20 / 255.0, 0x2E / 255.0)
                : [NSColor clearColor]).CGColor;
            self.layer.borderWidth = _compactTopStyle ? 1.0 : 0.0;
            self.layer.borderColor = kBorderHair(0.09).CGColor;
            _labelView.textColor = _compactTopStyle ? ndColor(0xCB / 255.0, 0xD5 / 255.0, 0xE1 / 255.0) : kTextSec();
            if (@available(macOS 10.14, *)) _iconView.contentTintColor = kTextSec();
        }
    }
}

@end

@interface NDIconButton : NSButton
+ (instancetype)iconButtonWithSymbol:(NSString*)sym
                             tooltip:(NSString*)tip
                              target:(id)target
                              action:(SEL)action;
@end

@implementation NDIconButton {
    NSTrackingArea* _track;
    BOOL _hovered;
}

+ (instancetype)iconButtonWithSymbol:(NSString*)sym
                             tooltip:(NSString*)tip
                              target:(id)target
                              action:(SEL)action {
    NDIconButton* b = [[NDIconButton alloc] initWithFrame:NSZeroRect];
    b.bordered = NO;
    b.title = @"";
    b.target = target;
    b.action = action;
    b.toolTip = tip;
    if (@available(macOS 11.0, *)) {
        b.image = [NSImage imageWithSystemSymbolName:sym accessibilityDescription:tip];
    }
    b.wantsLayer = YES;
    b.layer.cornerRadius = 7.0;
    b.translatesAutoresizingMaskIntoConstraints = NO;
    [b.widthAnchor constraintEqualToConstant:26].active = YES;
    [b.heightAnchor constraintEqualToConstant:26].active = YES;
    [b refreshVisuals];
    return b;
}

- (void)updateTrackingAreas {
    [super updateTrackingAreas];
    if (_track) [self removeTrackingArea:_track];
    _track = [[NSTrackingArea alloc]
        initWithRect:self.bounds
             options:(NSTrackingMouseEnteredAndExited | NSTrackingActiveAlways | NSTrackingInVisibleRect)
               owner:self
            userInfo:nil];
    [self addTrackingArea:_track];
}

- (void)mouseEntered:(NSEvent*)event {
    [super mouseEntered:event];
    _hovered = YES;
    [self refreshVisuals];
}

- (void)mouseExited:(NSEvent*)event {
    [super mouseExited:event];
    _hovered = NO;
    [self refreshVisuals];
}

- (void)refreshVisuals {
    self.wantsLayer = YES;
    self.layer.backgroundColor = _hovered ? kBgPillVer().CGColor : [NSColor clearColor].CGColor;
    if (@available(macOS 10.14, *)) {
        self.contentTintColor = _hovered ? kTextPrimary() : kTextMono();
    }
}

@end

@interface NDToggleSwitch : NSButton
@property(nonatomic, assign) BOOL emeraldStyle;
+ (instancetype)switchWithOn:(BOOL)on
                     emerald:(BOOL)emerald
                      target:(id)target
                      action:(SEL)action;
@end

@implementation NDToggleSwitch {
    NSView* _knob;
    NSLayoutConstraint* _knobLead;
}

+ (instancetype)switchWithOn:(BOOL)on
                     emerald:(BOOL)emerald
                      target:(id)target
                      action:(SEL)action {
    NDToggleSwitch* sw = [[NDToggleSwitch alloc] initWithFrame:NSMakeRect(0, 0, 42, 22)];
    sw.emeraldStyle = emerald;
    sw.bordered = NO;
    sw.title = @"";
    sw.target = target;
    sw.action = action;
    sw.wantsLayer = YES;
    sw.layer.cornerRadius = 11.0;
    sw.translatesAutoresizingMaskIntoConstraints = NO;
    [sw.widthAnchor constraintEqualToConstant:42].active = YES;
    [sw.heightAnchor constraintEqualToConstant:22].active = YES;

    sw->_knob = [[NSView alloc] init];
    sw->_knob.wantsLayer = YES;
    sw->_knob.layer.backgroundColor = [NSColor whiteColor].CGColor;
    sw->_knob.layer.cornerRadius = 8.0;
    sw->_knob.translatesAutoresizingMaskIntoConstraints = NO;
    [sw addSubview:sw->_knob];

    sw->_knobLead = [sw->_knob.leadingAnchor constraintEqualToAnchor:sw.leadingAnchor constant:(on ? 23 : 3)];
    [NSLayoutConstraint activateConstraints:@[
        sw->_knobLead,
        [sw->_knob.centerYAnchor constraintEqualToAnchor:sw.centerYAnchor],
        [sw->_knob.widthAnchor constraintEqualToConstant:16],
        [sw->_knob.heightAnchor constraintEqualToConstant:16]
    ]];

    sw.state = on ? NSControlStateValueOn : NSControlStateValueOff;
    return sw;
}

- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
}

- (NSView*)hitTest:(NSPoint)point {
    NSPoint local = [self convertPoint:point fromView:self.superview];
    return NSPointInRect(local, self.bounds) ? self : nil;
}

- (void)setState:(NSControlStateValue)state {
    [super setState:state];
    [self refreshVisuals];
}

- (void)refreshVisuals {
    self.wantsLayer = YES;
    BOOL on = (self.state == NSControlStateValueOn);
    if (on) {
        NSColor* c = _emeraldStyle ? kEmeraldBar() : kCoralStart();
        self.layer.backgroundColor = c.CGColor;
        self.layer.borderWidth = 1.0;
        self.layer.borderColor = c.CGColor;
    } else {
        self.layer.backgroundColor = kBgSecondary().CGColor;
        self.layer.borderWidth = 1.0;
        self.layer.borderColor = kBorderHair(0.12).CGColor;
    }
    _knobLead.constant = on ? 23.0 : 3.0;
}

- (void)mouseDown:(NSEvent*)event {
    (void)event;
}

- (void)mouseUp:(NSEvent*)event {
    NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
    if (NSPointInRect(p, self.bounds) && self.enabled) {
        self.state = (self.state == NSControlStateValueOn) ? NSControlStateValueOff : NSControlStateValueOn;
        [self sendAction:self.action to:self.target];
    }
}

@end

@interface NDProgressBarView : NSView
@property(nonatomic, assign) double fraction; // 0.0 .. 1.0
@end

@implementation NDProgressBarView {
    CALayer* _fillLayer;
}

- (instancetype)initWithFrame:(NSRect)frame {
    self = [super initWithFrame:frame];
    if (self) {
        self.wantsLayer = YES;
        self.layer.backgroundColor = kTrough().CGColor;
        self.layer.cornerRadius = 2.5;
        self.layer.masksToBounds = YES;
        self.translatesAutoresizingMaskIntoConstraints = NO;
        [self.heightAnchor constraintEqualToConstant:5].active = YES;

        _fillLayer = [CALayer layer];
        _fillLayer.backgroundColor = kEmeraldBar().CGColor;
        _fillLayer.cornerRadius = 2.5;
        [self.layer addSublayer:_fillLayer];
    }
    return self;
}

- (void)setFraction:(double)fraction {
    _fraction = std::clamp(fraction, 0.0, 1.0);
    [self updateFillFrame];
}

- (void)layout {
    [super layout];
    [self updateFillFrame];
}

- (void)updateFillFrame {
    CGFloat w = self.bounds.size.width;
    CGFloat h = self.bounds.size.height;
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    _fillLayer.frame = CGRectMake(0.0, 0.0, (w > 0.0) ? (w * _fraction) : 0.0, h);
    [CATransaction commit];
}

@end

@interface NDDropZoneView : NSView <NSDraggingDestination>
@property(nonatomic, copy) void (^onClicked)(void);
@property(nonatomic, copy) void (^onFilesDropped)(NSArray<NSString*>* paths);
@end

@implementation NDDropZoneView {
    CAShapeLayer* _dash;
    NSImageView* _iconView;
    NSTextField* _label;
    NSTextField* _subLabel;
    NSTrackingArea* _track;
    BOOL _hovered;
    BOOL _dragActive;
}

- (instancetype)initWithFrame:(NSRect)frame {
    self = [super initWithFrame:frame];
    if (self) {
        self.wantsLayer = YES;
        self.layer.cornerRadius = 10.0;
        self.translatesAutoresizingMaskIntoConstraints = NO;
        [self.heightAnchor constraintEqualToConstant:92].active = YES;

        _dash = [CAShapeLayer layer];
        _dash.fillColor = [NSColor clearColor].CGColor;
        _dash.lineWidth = 1.25;
        _dash.lineDashPattern = @[@5, @4];
        [self.layer addSublayer:_dash];

        _iconView = [[NSImageView alloc] init];
        if (@available(macOS 11.0, *)) {
            _iconView.image = [NSImage imageWithSystemSymbolName:@"square.and.arrow.up"
                                        accessibilityDescription:@"Upload files"];
            _iconView.symbolConfiguration = [NSImageSymbolConfiguration configurationWithPointSize:16 weight:NSFontWeightMedium];
        }
        _iconView.translatesAutoresizingMaskIntoConstraints = NO;
        [_iconView.widthAnchor constraintEqualToConstant:18].active = YES;
        [_iconView.heightAnchor constraintEqualToConstant:18].active = YES;

        _label = [NSTextField labelWithString:@"Drop files here to send"];
        _label.font = [NSFont systemFontOfSize:12 weight:NSFontWeightMedium];
        _label.textColor = kTextSec();
        _label.alignment = NSTextAlignmentCenter;
        _label.lineBreakMode = NSLineBreakByTruncatingTail;
        _label.translatesAutoresizingMaskIntoConstraints = NO;

        _subLabel = [NSTextField labelWithString:@"E2EE · SHA-256 verified"];
        _subLabel.font = [NSFont monospacedSystemFontOfSize:10 weight:NSFontWeightRegular];
        _subLabel.textColor = kTextMuted();
        _subLabel.alignment = NSTextAlignmentCenter;
        _subLabel.lineBreakMode = NSLineBreakByTruncatingTail;
        _subLabel.translatesAutoresizingMaskIntoConstraints = NO;

        NSStackView* content = [NSStackView stackViewWithViews:@[_iconView, _label, _subLabel]];
        content.orientation = NSUserInterfaceLayoutOrientationVertical;
        content.alignment = NSLayoutAttributeCenterX;
        content.spacing = 4;
        content.translatesAutoresizingMaskIntoConstraints = NO;
        [self addSubview:content];

        [NSLayoutConstraint activateConstraints:@[
            [content.centerXAnchor constraintEqualToAnchor:self.centerXAnchor],
            [content.centerYAnchor constraintEqualToAnchor:self.centerYAnchor],
            [content.leadingAnchor constraintGreaterThanOrEqualToAnchor:self.leadingAnchor constant:12],
            [content.trailingAnchor constraintLessThanOrEqualToAnchor:self.trailingAnchor constant:-12]
        ]];

        [self registerForDraggedTypes:@[NSPasteboardTypeFileURL]];
        [self refreshStyle];
    }
    return self;
}

- (void)updateTrackingAreas {
    [super updateTrackingAreas];
    if (_track) [self removeTrackingArea:_track];
    _track = [[NSTrackingArea alloc]
        initWithRect:self.bounds
             options:(NSTrackingMouseEnteredAndExited | NSTrackingActiveAlways | NSTrackingInVisibleRect)
               owner:self
            userInfo:nil];
    [self addTrackingArea:_track];
}

- (void)mouseEntered:(NSEvent*)event {
    [super mouseEntered:event];
    _hovered = YES;
    [self refreshStyle];
}

- (void)mouseExited:(NSEvent*)event {
    [super mouseExited:event];
    _hovered = NO;
    [self refreshStyle];
}

- (void)mouseDown:(NSEvent*)event {
    (void)event;
}

- (void)mouseUp:(NSEvent*)event {
    NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
    if (NSPointInRect(p, self.bounds) && self.onClicked) {
        self.onClicked();
    }
}

- (void)layout {
    [super layout];
    _dash.frame = self.bounds;
    NSRect inset = NSInsetRect(self.bounds, 0.75, 0.75);
    if (inset.size.width > 2.0 && inset.size.height > 2.0) {
        CGFloat r = std::min<CGFloat>(10.0, std::min(inset.size.width, inset.size.height) * 0.5);
        CGPathRef path = CGPathCreateWithRoundedRect(inset, r, r, nullptr);
        _dash.path = path;
        CGPathRelease(path);
    }
}

- (void)refreshStyle {
    BOOL hot = (_hovered || _dragActive);
    self.layer.backgroundColor = hot
        ? [kCoralEnd() colorWithAlphaComponent:0.12].CGColor
        : kBgDropZone().CGColor;
    _dash.strokeColor = hot
        ? kCoralEnd().CGColor
        : [kCoralEnd() colorWithAlphaComponent:0.42].CGColor;
    _label.textColor = hot ? kTextPrimary() : kTextSec();
    if (@available(macOS 10.14, *)) {
        _iconView.contentTintColor = hot ? kCoralEnd() : kTextSec();
    }
}

- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)sender {
    (void)sender;
    _dragActive = YES;
    [self refreshStyle];
    return NSDragOperationCopy;
}

- (void)draggingExited:(id<NSDraggingInfo>)sender {
    (void)sender;
    _dragActive = NO;
    [self refreshStyle];
}

- (BOOL)performDragOperation:(id<NSDraggingInfo>)sender {
    _dragActive = NO;
    [self refreshStyle];
    NSPasteboard* pb = sender.draggingPasteboard;
    NSArray<NSURL*>* urls = [pb readObjectsForClasses:@[[NSURL class]]
                                              options:@{NSPasteboardURLReadingFileURLsOnlyKey: @YES}];
    if (urls.count == 0) return NO;
    NSMutableArray<NSString*>* paths = [NSMutableArray array];
    for (NSURL* u in urls) {
        if (u.path.length > 0) [paths addObject:u.path];
    }
    if (paths.count > 0 && self.onFilesDropped) {
        self.onFilesDropped(paths);
        return YES;
    }
    return NO;
}

@end

// ============================================================================
// RaguDesk 2.0 Sparkline & Desktop Thumbnail Preview Views
// ============================================================================

@interface NDMiniSparklineView : NSView
@property(nonatomic, copy) NSArray<NSNumber*>* samples;
@property(nonatomic, strong) NSColor* strokeColor;
@end

@implementation NDMiniSparklineView

- (BOOL)isFlipped { return NO; }

- (void)setSamples:(NSArray<NSNumber*>*)samples {
    _samples = [samples copy];
    [self setNeedsDisplay:YES];
}

- (void)setStrokeColor:(NSColor*)strokeColor {
    _strokeColor = strokeColor;
    [self setNeedsDisplay:YES];
}

- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    NSRect b = self.bounds;
    if (b.size.width < 4 || b.size.height < 4) return;
    NSColor* c = _strokeColor ?: ndColor(0x22 / 255.0, 0xC5 / 255.0, 0x5E / 255.0);

    [[NSColor colorWithSRGBRed:1.0 green:1.0 blue:1.0 alpha:0.06] setStroke];
    NSBezierPath* base = [NSBezierPath bezierPath];
    [base setLineWidth:1.0];
    [base moveToPoint:NSMakePoint(0, 2.0)];
    [base lineToPoint:NSMakePoint(b.size.width, 2.0)];
    [base stroke];

    if (_samples.count == 0) return;

    std::vector<double> pts;
    pts.reserve(_samples.count + 1);
    for (NSNumber* n in _samples) {
        pts.push_back(n.doubleValue);
    }
    if (pts.size() == 1) pts.push_back(pts[0]);

    double lo = pts[0], hi = pts[0];
    for (double v : pts) {
        if (v < lo) lo = v;
        if (v > hi) hi = v;
    }
    if (hi - lo < 1.5) {
        double mid = (lo + hi) * 0.5;
        lo = mid - 0.75;
        hi = mid + 0.75;
    }

    NSBezierPath* line = [NSBezierPath bezierPath];
    [line setLineWidth:1.5];
    [line setLineJoinStyle:NSLineJoinStyleRound];
    [line setLineCapStyle:NSLineCapStyleRound];

    NSBezierPath* fill = [NSBezierPath bezierPath];
    size_t count = pts.size();
    CGFloat w = b.size.width - 2.0;
    CGFloat h = b.size.height - 4.0;

    for (size_t i = 0; i < count; ++i) {
        double v = pts[i];
        CGFloat x = 1.0 + w * (static_cast<CGFloat>(i) / static_cast<CGFloat>(count - 1));
        CGFloat norm = std::clamp<CGFloat>(static_cast<CGFloat>((v - lo) / (hi - lo)), 0.0, 1.0);
        CGFloat y = 2.0 + h * (0.15 + 0.78 * norm);
        NSPoint pt = NSMakePoint(x, y);
        if (i == 0) {
            [line moveToPoint:pt];
            [fill moveToPoint:NSMakePoint(x, 1.0)];
            [fill lineToPoint:pt];
        } else {
            [line lineToPoint:pt];
            [fill lineToPoint:pt];
        }
        if (i + 1 == count) {
            [fill lineToPoint:NSMakePoint(x, 1.0)];
            [fill closePath];
        }
    }

    [[c colorWithAlphaComponent:0.16] setFill];
    [fill fill];
    [c setStroke];
    [line stroke];
}

@end

@interface NDDevicePreviewView : NSView
@property(nonatomic, strong) NSImage* thumbnailImage;
@property(nonatomic, strong) NSImage* fallbackPreviewImage;
@property(nonatomic, strong) NSImage* osIconImage;
@property(nonatomic, copy) NSString* osName;
@property(nonatomic, copy) NSString* customRouteBadge;
@property(nonatomic, assign) BOOL online;
@property(nonatomic, assign) BOOL isRemoteRoute;
@end

@implementation NDDevicePreviewView

- (instancetype)initWithFrame:(NSRect)frame {
    self = [super initWithFrame:frame];
    if (self) {
        self.wantsLayer = YES;
        self.layer.cornerRadius = 10.0;
        self.layer.masksToBounds = YES;
        self.layer.borderWidth = 1.0;
        self.layer.borderColor = kBorderHair(0.08).CGColor;
    }
    return self;
}

- (void)setThumbnailImage:(NSImage*)thumbnailImage {
    _thumbnailImage = thumbnailImage;
    [self setNeedsDisplay:YES];
}

- (void)setFallbackPreviewImage:(NSImage*)fallbackPreviewImage {
    _fallbackPreviewImage = fallbackPreviewImage;
    [self setNeedsDisplay:YES];
}

- (void)setOsIconImage:(NSImage*)osIconImage {
    _osIconImage = osIconImage;
    [self setNeedsDisplay:YES];
}

- (void)setOnline:(BOOL)online {
    _online = online;
    [self setNeedsDisplay:YES];
}

- (void)setIsRemoteRoute:(BOOL)isRemoteRoute {
    _isRemoteRoute = isRemoteRoute;
    [self setNeedsDisplay:YES];
}

- (void)setOsName:(NSString*)osName {
    _osName = [osName copy];
    [self setNeedsDisplay:YES];
}

- (CGFloat)pillWidthForString:(NSString*)text icon:(NSImage*)icon {
    NSDictionary* attrs = @{
        NSFontAttributeName: [NSFont systemFontOfSize:10.5 weight:NSFontWeightBold]
    };
    NSSize sz = [text sizeWithAttributes:attrs];
    BOOL hasIcon = (icon && icon.size.width > 0 && icon.size.height > 0);
    CGFloat iconW = hasIcon ? 15.0 : 0.0;
    CGFloat iconGap = hasIcon ? 5.0 : 0.0;
    CGFloat padL = hasIcon ? 7.0 : 9.0;
    CGFloat padR = 9.0;
    return std::ceil(padL + iconW + iconGap + sz.width + padR);
}

- (void)drawPillString:(NSString*)text
                  icon:(NSImage*)icon
                  atPt:(NSPoint)origin
                    bg:(NSColor*)bg
                   bdr:(NSColor*)bdr
             textColor:(NSColor*)fg {
    NSDictionary* attrs = @{
        NSFontAttributeName: [NSFont systemFontOfSize:10.5 weight:NSFontWeightBold],
        NSForegroundColorAttributeName: fg
    };
    NSSize sz = [text sizeWithAttributes:attrs];
    BOOL hasIcon = (icon && icon.size.width > 0 && icon.size.height > 0);
    CGFloat iconW = hasIcon ? 15.0 : 0.0;
    CGFloat iconGap = hasIcon ? 5.0 : 0.0;
    CGFloat padL = hasIcon ? 7.0 : 9.0;
    CGFloat pillH = 23.0;
    CGFloat pillW = [self pillWidthForString:text icon:icon];
    NSRect pill = NSMakeRect(origin.x, origin.y, pillW, pillH);

    NSBezierPath* fillBp = [NSBezierPath bezierPathWithRoundedRect:pill xRadius:7.0 yRadius:7.0];
    [bg setFill];
    [fillBp fill];

    NSBezierPath* strokeBp = [NSBezierPath bezierPathWithRoundedRect:NSInsetRect(pill, 0.5, 0.5) xRadius:6.5 yRadius:6.5];
    [bdr setStroke];
    [strokeBp setLineWidth:1.0];
    [strokeBp stroke];

    if (hasIcon) {
        NSSize isz = icon.size;
        CGFloat scale = std::min(iconW / isz.width, iconW / isz.height);
        CGFloat dw = isz.width * scale;
        CGFloat dh = isz.height * scale;
        NSRect iconRect = NSMakeRect(origin.x + padL + (iconW - dw) * 0.5,
                                     origin.y + (pillH - dh) * 0.5,
                                     dw, dh);
        [icon drawInRect:iconRect
                fromRect:NSZeroRect
               operation:NSCompositingOperationSourceOver
                fraction:1.0
          respectFlipped:YES
                   hints:nil];
    }
    CGFloat textY = origin.y + std::round((pillH - sz.height) * 0.5);
    [text drawAtPoint:NSMakePoint(origin.x + padL + iconW + iconGap, textY) withAttributes:attrs];
}

- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    NSRect b = self.bounds;
    if (b.size.width < 10 || b.size.height < 10) return;

    [NSGraphicsContext saveGraphicsState];
    [NSGraphicsContext currentContext].imageInterpolation = NSImageInterpolationHigh;
    [[NSBezierPath bezierPathWithRoundedRect:b xRadius:10.0 yRadius:10.0] addClip];

    NSGradient* bg = [[NSGradient alloc]
        initWithStartingColor:ndColor(0x0B / 255.0, 0x0F / 255.0, 0x17 / 255.0)
                  endingColor:ndColor(0x16 / 255.0, 0x1E / 255.0, 0x2E / 255.0)];
    [bg drawInRect:b angle:90.0];

    NSImage* activeImg = (_thumbnailImage && _thumbnailImage.size.width > 0 && _thumbnailImage.size.height > 0)
        ? _thumbnailImage
        : ((_fallbackPreviewImage && _fallbackPreviewImage.size.width > 0 && _fallbackPreviewImage.size.height > 0)
           ? _fallbackPreviewImage
           : nil);

    if (activeImg) {
        NSSize imgSz = activeImg.size;
        CGFloat sx = b.size.width / imgSz.width;
        CGFloat sy = b.size.height / imgSz.height;
        CGFloat scale = std::max(sx, sy);
        CGFloat dw = imgSz.width * scale;
        CGFloat dh = imgSz.height * scale;
        NSRect dst = NSMakeRect((b.size.width - dw) * 0.5, (b.size.height - dh) * 0.5, dw, dh);
        CGFloat alpha = (activeImg == _thumbnailImage && !_online) ? 0.42 : 0.98;
        [activeImg drawInRect:dst
                     fromRect:NSZeroRect
                    operation:NSCompositingOperationSourceOver
                     fraction:alpha
               respectFlipped:YES
                        hints:nil];

        NSGradient* topFade = [[NSGradient alloc]
            initWithStartingColor:ndColor(0.03, 0.05, 0.08, 0.0)
                      endingColor:ndColor(0.03, 0.05, 0.08, 0.56)];
        [topFade drawInRect:NSMakeRect(0, b.size.height - 42, b.size.width, 42) angle:90.0];
    } else if (_online) {
        // Minimal abstract desktop wireframe placeholder if asset unavailable
        NSRect win = NSMakeRect(b.size.width * 0.16, b.size.height * 0.18, b.size.width * 0.68, b.size.height * 0.58);
        NSBezierPath* wp = [NSBezierPath bezierPathWithRoundedRect:win xRadius:6 yRadius:6];
        [ndColor(0x18 / 255.0, 0x22 / 255.0, 0x34 / 255.0, 0.85) setFill];
        [wp fill];
        [kBorderHair(0.10) setStroke];
        [wp setLineWidth:1.0];
        [wp stroke];
    } else {
        // Clean crescent fallback if asset unavailable (no opaque smudge artifact)
        NSRect card = NSMakeRect(b.size.width * 0.24, b.size.height * 0.16, b.size.width * 0.52, b.size.height * 0.60);
        NSBezierPath* cp = [NSBezierPath bezierPathWithRoundedRect:card xRadius:8 yRadius:8];
        [ndColor(0x1E / 255.0, 0x25 / 255.0, 0x33 / 255.0, 0.65) setFill];
        [cp fill];
        CGContextRef ctx = [NSGraphicsContext currentContext].CGContext;
        if (ctx) {
            CGFloat cx = NSMidX(card);
            CGFloat cy = NSMidY(card);
            CGContextBeginTransparencyLayer(ctx, nullptr);
            NSBezierPath* outer = [NSBezierPath bezierPathWithOvalInRect:NSMakeRect(cx - 12, cy - 12, 24, 24)];
            [ndColor(0x94 / 255.0, 0xA3 / 255.0, 0xB8 / 255.0, 0.55) setFill];
            [outer fill];
            CGContextSetBlendMode(ctx, kCGBlendModeClear);
            NSBezierPath* cut = [NSBezierPath bezierPathWithOvalInRect:NSMakeRect(cx - 4, cy - 9, 20, 20)];
            [cut fill];
            CGContextEndTransparencyLayer(ctx);
        }
    }

    // Top-left OS pill (with crisp 15pt OS icon)
    NSString* osTxt = (_osName.length > 0) ? _osName : @"Desktop";
    [self drawPillString:osTxt
                    icon:_osIconImage
                    atPt:NSMakePoint(8.0, b.size.height - 31.0)
                      bg:ndColor(0x0B / 255.0, 0x0F / 255.0, 0x17 / 255.0, 0.88)
                     bdr:kBorderHair(0.16)
               textColor:kTextPrimary()];

    // Top-right route pill (exact mockup & Linux #24B874 / #28C2EB high-contrast pills + globe icon)
    NSString* routeTxt = (_customRouteBadge.length > 0)
        ? _customRouteBadge
        : (!_online ? @"Offline" : (_isRemoteRoute ? @"Remote P2P" : @"LAN · Direct"));
    NSColor* rBg = !_online ? ndColor(0x1E / 255.0, 0x26 / 255.0, 0x34 / 255.0, 0.90)
                            : (_isRemoteRoute ? ndColor(0x28 / 255.0, 0xC2 / 255.0, 0xEB / 255.0, 0.96)
                                              : ndColor(0x24 / 255.0, 0xB8 / 255.0, 0x74 / 255.0, 0.96));
    NSColor* rBdr = !_online ? kBorderHair(0.14)
                             : (_isRemoteRoute ? ndColor(0xA5 / 255.0, 0xF3 / 255.0, 0xFC / 255.0, 0.45)
                                               : ndColor(0x6E / 255.0, 0xE7 / 255.0, 0xB7 / 255.0, 0.45));
    NSColor* rFg = !_online ? ndColor(0xCB / 255.0, 0xD5 / 255.0, 0xE1 / 255.0)
                            : (_isRemoteRoute ? ndColor(0x05 / 255.0, 0x1E / 255.0, 0x2A / 255.0)
                                              : ndColor(0x05 / 255.0, 0x1F / 255.0, 0x13 / 255.0));
    NSImage* routeIcon = nil;
    if (_online && _isRemoteRoute) {
        if (@available(macOS 12.0, *)) {
            NSImage* sym = [NSImage imageWithSystemSymbolName:@"globe" accessibilityDescription:@"Remote P2P"];
            if (sym) {
                NSImageSymbolConfiguration* cfg = [[NSImageSymbolConfiguration
                    configurationWithPointSize:11.5 weight:NSFontWeightSemibold]
                    configurationByApplyingConfiguration:
                        [NSImageSymbolConfiguration configurationWithPaletteColors:@[rFg]]];
                routeIcon = [sym imageWithSymbolConfiguration:cfg];
            }
        }
    }
    CGFloat rw = [self pillWidthForString:routeTxt icon:routeIcon];
    [self drawPillString:routeTxt
                    icon:routeIcon
                    atPt:NSMakePoint(b.size.width - rw - 8.0, b.size.height - 31.0)
                      bg:rBg
                     bdr:rBdr
               textColor:rFg];

    [NSGraphicsContext restoreGraphicsState];
}

@end

// ============================================================================
// Main Application Delegate
// ============================================================================

struct NDDisplayDevice {
    std::string host_id;
    std::string remote_id;
    std::string hostname;
    std::string os_name;
    std::string ip;
    std::string mac_address;
    std::string encoder;
    std::string route_mode;
    std::string token;
    uint16_t port = 47989;
    uint32_t width = 0;
    uint32_t height = 0;
    bool online = false;
    bool paired = false;
    double rtt_ms = 0.0;
    std::vector<double> rtt_history;
};

@interface NDAppDelegate : NSObject <NSApplicationDelegate, NSTextFieldDelegate>
@end

@implementation NDAppDelegate {
    NSWindow* _mainWindow;
    NSView* _pageDevices;
    NSView* _pageHost;
    NSView* _pageRelay;
    NSView* _pageSettings;

    NDNavButton* _navDevices;
    NDNavButton* _navHost;
    NDNavButton* _navRelay;
    NDNavButton* _navTransfers;
    NDNavButton* _navSettings;
    NDPillButton* _sidebarQuitBtn;

    // Bottom Telemetry Bar & Split Hub Left/Right Telemetry
    NSView* _localNodeDot;
    NSTextField* _localNodeTitle;
    NSTextField* _localNodeSub;
    NSView* _bottomBarDot;
    NSTextField* _bottomBarLabel;
    NSTextField* _bottomBarRightLabel;
    NSTimer* _uiTickTimer;
    std::string _localHostId;
    std::string _remoteIdStr;
    uint16_t _activeHostPort;

    // Dual-Mode Split Hub Left Pane (Host Controls & Profiles)
    NDToggleSwitch* _hubHostSwitch;
    NSBox* _hubHostPill;
    NSTextField* _hubHostPillLabel;
    NSMutableArray<NSTextField*>* _hubPinKeycaps;
    NDMiniSparklineView* _hubSparkView;
    NSMutableArray<NSNumber*>* _hubEncHistory;
    NSTextField* _hubTelemetryLabel;
    NSMutableArray<NSBox*>* _hubPresetBtns;
    NSBox* _hubPeersPill;
    NSTextField* _hubPeersPillLabel;

    // Right Drawer (File Transfers)
    NSView* _fileDrawer;
    NSLayoutConstraint* _drawerWidthConstraint;
    BOOL _drawerVisible;
    NSStackView* _transfersStack;
    NSTextField* _drawerHintLabel;
    NDDropZoneView* _dropZone;
    NSTextField* _drawerRemoteIdLabel;
    NDPillButton* _drawerCopyIdBtn;
    std::mutex _transfersMu;
    std::vector<NDTransferRecord> _transfers;

    // Devices / Split Hub page (v2.0 Dual-Mode Split Hub)
    NSInteger _deviceFilter;
    NSMutableArray<NDPillButton*>* _filterBtns;
    NSTextField* _searchField;
    BOOL _quickConnectVisible;
    NSBox* _quickConnectBox;
    NSTextField* _ipField;
    NSTextField* _portField;
    NSTextField* _pinField;
    NDPillButton* _connectBtn;
    NDPillButton* _filesBtn;
    NSProgressIndicator* _spinner;
    NSTextField* _statusLabel;
    NSStackView* _deviceCardsStack;
    std::vector<NDDisplayDevice> _displayDevices;
    NSString* _lastCardsSig;
    NSMutableDictionary<NSString*, NDMiniSparklineView*>* _sparkMap;
    NSMutableDictionary<NSString*, NSTextField*>* _rttMap;

    // Remote Relay page (Phase 2 preview)
    NSTextField* _relayServerField;
    NSTextField* _relayStatusLabel;

    // Host page
    NSBox* _hostStatusPill;
    NSTextField* _hostStatusPillLabel;
    NSTextField* _hostSubLabel;
    NSMutableArray<NSTextField*>* _pinKeycaps;
    NSString* _currentHostPin;
    NSTextField* _hostPairedLabel;
    NSTextField* _hostStatusLabel;
    NDPillButton* _hostToggleBtn;
    NDPillButton* _hostNewPinBtn;
    NDPillButton* _hostRevokeBtn;
    NDPillButton* _hostDisconnectBtn;
    NSTextField* _hostMetricRes;
    NSTextField* _hostMetricFps;
    NSTextField* _hostMetricEnc;
    NSTextField* _hostMetricBw;
    NSTextField* _permScreenLabel;
    NDPillButton* _permScreenBtn;
    NSTextField* _permAxLabel;
    NSTimer* _hostStatusTimer;

    // Settings page
    NSPopUpButton* _presetPopup;
    NSPopUpButton* _codecPopup;
    NSPopUpButton* _fpsPopup;
    NSPopUpButton* _fecPopup;
    NSSlider* _bitrateSlider;
    NSTextField* _bitrateLabel;
    NDToggleSwitch* _audioCheck;
    NDToggleSwitch* _muteHostCheck;
    NDToggleSwitch* _chroma444Check;
    NDToggleSwitch* _hdr10Check;
    NDToggleSwitch* _cmdCtrlCheck;
    NDToggleSwitch* _matchResCheck;
    NSPopUpButton* _resScalePopup;
    NSView* _customResRow;
    NSTextField* _customWField;
    NSTextField* _customHField;
    NSPopUpButton* _vdispModePopup;

    novadesk::DiscoveryScanner _scanner;
    std::mutex _discMu;
    std::vector<novadesk::DiscoveredHost> _hosts;
    std::vector<novadesk::SavedDevice> _savedDevices;
    std::unique_ptr<novadesk::HostEngine> _hostEngine;
    NDStreamWindowController* _activeStream;
    NDFileManagerWindowController* _standaloneFM;
}

- (void)applicationDidFinishLaunching:(NSNotification*)notification {
    (void)notification;
    [NSApp setActivationPolicy:NSApplicationActivationPolicyRegular];
    [NSApp setAppearance:[NSAppearance appearanceNamed:NSAppearanceNameDarkAqua]];

    _drawerVisible = NO;
    _deviceFilter = 0;
    _quickConnectVisible = YES;
    _localHostId = novadesk::load_or_create_host_id();
    _remoteIdStr = novadesk::format_remote_id(_localHostId);
    _activeHostPort = novadesk::kControlPort;
    _pinKeycaps = [NSMutableArray arrayWithCapacity:6];
    _hubPinKeycaps = [NSMutableArray arrayWithCapacity:6];
    _hubPresetBtns = [NSMutableArray arrayWithCapacity:4];
    _hubEncHistory = [NSMutableArray arrayWithArray:@[@0.2, @0.22, @0.21, @0.23, @0.2, @0.21, @0.22, @0.2]];
    _filterBtns = [NSMutableArray arrayWithCapacity:4];
    _sparkMap = [NSMutableDictionary dictionary];
    _rttMap = [NSMutableDictionary dictionary];

    [self setupMenus];
    [self buildMainWindow];
    [self loadSavedPrefs];
    [self seedRecentDownloads];
    [self refreshHostPermissionsUI];
    [self refreshTelemetryStrip];

    // Optional --tab CLI flag (devices | host | relay | settings)
    NSArray<NSString*>* args = NSProcessInfo.processInfo.arguments;
    for (NSUInteger i = 0; i + 1 < args.count; ++i) {
        if ([args[i] isEqualToString:@"--tab"]) {
            NSString* val = args[i + 1].lowercaseString;
            if ([val isEqualToString:@"host"]) [self selectPage:1];
            else if ([val isEqualToString:@"relay"]) [self selectPage:2];
            else if ([val isEqualToString:@"settings"]) [self selectPage:3];
            else if ([val isEqualToString:@"devices"] || [val isEqualToString:@"hub"]) [self selectPage:0];
            break;
        }
    }

    __weak NDAppDelegate* weakSelf = self;
    _scanner.start([weakSelf](const std::vector<novadesk::DiscoveredHost>& list) {
        __strong NDAppDelegate* s = weakSelf;
        if (!s) return;
        {
            std::lock_guard<std::mutex> lk(s->_discMu);
            s->_hosts = list;
        }
        dispatch_async(dispatch_get_main_queue(), ^{
            [s rebuildDeviceCardsForce:NO];
            [s refreshTelemetryStrip];
        });
    });

    _uiTickTimer = [NSTimer scheduledTimerWithTimeInterval:1.0
                                                    target:self
                                                  selector:@selector(refreshTelemetryStrip)
                                                  userInfo:nil
                                                   repeats:YES];

    if (@available(macOS 14.0, *)) {
        [NSApp activate];
    } else {
        [NSApp activateIgnoringOtherApps:YES];
    }
}

- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication*)sender {
    (void)sender;
    return YES;
}

- (void)applicationWillTerminate:(NSNotification*)notification {
    (void)notification;
    [_uiTickTimer invalidate];
    _uiTickTimer = nil;
    [_hostStatusTimer invalidate];
    _hostStatusTimer = nil;
    if (_activeStream) {
        [_activeStream.window close];
        _activeStream = nil;
    }
    if (_standaloneFM) {
        [_standaloneFM.window close];
        _standaloneFM = nil;
    }
    _scanner.stop();
    if (_hostEngine) {
        _hostEngine->stop();
        _hostEngine.reset();
    }
}

- (void)setupMenus {
    NSMenu* menubar = [[NSMenu alloc] init];

    NSMenuItem* appItem = [[NSMenuItem alloc] init];
    [menubar addItem:appItem];
    NSMenu* appMenu = [[NSMenu alloc] init];
    [appMenu addItemWithTitle:@"Quit RaguDesk" action:@selector(terminate:) keyEquivalent:@"q"];
    [appItem setSubmenu:appMenu];

    NSMenuItem* editItem = [[NSMenuItem alloc] init];
    [menubar addItem:editItem];
    NSMenu* editMenu = [[NSMenu alloc] initWithTitle:@"Edit"];
    [editMenu addItemWithTitle:@"Undo" action:@selector(undo:) keyEquivalent:@"z"];
    NSMenuItem* redoItem = [editMenu addItemWithTitle:@"Redo" action:@selector(redo:) keyEquivalent:@"z"];
    redoItem.keyEquivalentModifierMask = NSEventModifierFlagCommand | NSEventModifierFlagShift;
    [editMenu addItem:[NSMenuItem separatorItem]];
    [editMenu addItemWithTitle:@"Cut" action:@selector(cut:) keyEquivalent:@"x"];
    [editMenu addItemWithTitle:@"Copy" action:@selector(copy:) keyEquivalent:@"c"];
    [editMenu addItemWithTitle:@"Paste" action:@selector(paste:) keyEquivalent:@"v"];
    [editMenu addItemWithTitle:@"Select All" action:@selector(selectAll:) keyEquivalent:@"a"];
    [editItem setSubmenu:editMenu];

    NSMenuItem* winItem = [[NSMenuItem alloc] init];
    [menubar addItem:winItem];
    NSMenu* winMenu = [[NSMenu alloc] initWithTitle:@"Window"];
    [winMenu addItemWithTitle:@"Minimize" action:@selector(performMiniaturize:) keyEquivalent:@"m"];
    [winMenu addItemWithTitle:@"Zoom" action:@selector(performZoom:) keyEquivalent:@""];
    [winMenu addItem:[NSMenuItem separatorItem]];
    [winMenu addItemWithTitle:@"Close Window" action:@selector(performClose:) keyEquivalent:@"w"];
    [winItem setSubmenu:winMenu];

    [NSApp setMainMenu:menubar];
    [NSApp setWindowsMenu:winMenu];
}

// ============================================================================
// UI Helpers
// ============================================================================
- (NSBox*)makeCardBoxWithBg:(NSColor*)bg radius:(CGFloat)radius borderColor:(NSColor*)bdr {
    NSBox* box = [[NSBox alloc] init];
    box.titlePosition = NSNoTitle;
    box.boxType = NSBoxCustom;
    box.cornerRadius = radius;
    box.fillColor = bg;
    box.borderColor = bdr;
    box.borderWidth = 1.0;
    box.contentViewMargins = NSZeroSize;
    box.translatesAutoresizingMaskIntoConstraints = NO;
    return box;
}

- (NSBox*)makeCardBox {
    return [self makeCardBoxWithBg:kBgSurface() radius:13.0 borderColor:kBorderHair(0.08)];
}

- (NSTextField*)makeDarkTextFieldWithPlaceholder:(NSString*)placeholder font:(NSFont*)font {
    NSTextField* tf = [[NSTextField alloc] init];
    NDPaddedTextFieldCell* cell = [[NDPaddedTextFieldCell alloc] initTextCell:@""];
    cell.scrollable = YES;
    cell.usesSingleLineMode = YES;
    tf.cell = cell;
    tf.editable = YES;
    tf.selectable = YES;
    tf.usesSingleLineMode = YES;
    tf.bordered = NO;
    tf.drawsBackground = NO;
    tf.focusRingType = NSFocusRingTypeNone;
    tf.font = font;
    tf.textColor = kTextBody();
    if (placeholder.length > 0) {
        tf.placeholderAttributedString = [[NSAttributedString alloc]
            initWithString:placeholder
                attributes:@{
                    NSFontAttributeName: font,
                    NSForegroundColorAttributeName: kTextFooter()
                }];
    }
    tf.wantsLayer = YES;
    tf.layer.backgroundColor = kBgInput().CGColor;
    tf.layer.cornerRadius = 8.0;
    tf.layer.borderWidth = 1.0;
    tf.layer.borderColor = kBorderHair(0.10).CGColor;
    tf.translatesAutoresizingMaskIntoConstraints = NO;
    return tf;
}

- (NSTextField*)makeSectionKicker:(NSString*)text {
    NSMutableParagraphStyle* ps = [[NSMutableParagraphStyle alloc] init];
    ps.alignment = NSTextAlignmentLeft;
    NSAttributedString* attr = [[NSAttributedString alloc]
        initWithString:text
            attributes:@{
                NSFontAttributeName: [NSFont systemFontOfSize:10 weight:NSFontWeightBold],
                NSForegroundColorAttributeName: kTextMuted(),
                NSKernAttributeName: @0.9,
                NSParagraphStyleAttributeName: ps
            }];
    NSTextField* lbl = [NSTextField labelWithAttributedString:attr];
    lbl.alignment = NSTextAlignmentLeft;
    lbl.translatesAutoresizingMaskIntoConstraints = NO;
    return lbl;
}

- (NSView*)makeHairline {
    NSView* sep = [[NSView alloc] init];
    sep.wantsLayer = YES;
    sep.layer.backgroundColor = kBorderHair(0.08).CGColor;
    sep.translatesAutoresizingMaskIntoConstraints = NO;
    [sep.heightAnchor constraintEqualToConstant:1].active = YES;
    return sep;
}

// ============================================================================
// Main Split-Hub Window (Top Utility Bar + Center Workspace + Toggleable Drawer)
// ============================================================================
- (void)buildMainWindow {
    NSRect frame = NSMakeRect(100, 100, 1320, 780);
    _mainWindow = [[NSWindow alloc]
        initWithContentRect:frame
                  styleMask:(NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                             NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable |
                             NSWindowStyleMaskFullSizeContentView)
                    backing:NSBackingStoreBuffered
                      defer:NO];
    _mainWindow.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
    _mainWindow.titlebarAppearsTransparent = YES;
    _mainWindow.titleVisibility = NSWindowTitleHidden;
    _mainWindow.backgroundColor = kBgTop();
    _mainWindow.minSize = NSMakeSize(1160, 680);

    NSView* root = _mainWindow.contentView;

    // 1. Top Utility Bar (54pt, #10151F + 1px bottom hairline; x>=82 clears traffic lights)
    NSView* topBar = [[NSView alloc] init];
    topBar.wantsLayer = YES;
    topBar.layer.backgroundColor = ndColor(0x10 / 255.0, 0x15 / 255.0, 0x1F / 255.0).CGColor;
    topBar.translatesAutoresizingMaskIntoConstraints = NO;
    [root addSubview:topBar];

    NSView* topBorder = [self makeHairline];
    [topBar addSubview:topBorder];

    NSView* brandArea = [[NSView alloc] init];
    brandArea.translatesAutoresizingMaskIntoConstraints = NO;
    NSClickGestureRecognizer* brandClick = [[NSClickGestureRecognizer alloc] initWithTarget:self action:@selector(brandClicked:)];
    [brandArea addGestureRecognizer:brandClick];
    [topBar addSubview:brandArea];

    NSView* badgeGlow = [[NSView alloc] init];
    badgeGlow.wantsLayer = YES;
    badgeGlow.layer.shadowColor = kCoralStart().CGColor;
    badgeGlow.layer.shadowOpacity = 0.45f;
    badgeGlow.layer.shadowRadius = 10.0;
    badgeGlow.layer.shadowOffset = CGSizeZero;
    badgeGlow.translatesAutoresizingMaskIntoConstraints = NO;
    [brandArea addSubview:badgeGlow];

    NSView* badgeContainer = [[NSView alloc] init];
    badgeContainer.wantsLayer = YES;
    badgeContainer.layer.cornerRadius = 9.0;
    badgeContainer.layer.masksToBounds = YES;
    badgeContainer.layer.borderWidth = 1.0;
    badgeContainer.layer.borderColor = ndColor(1.0, 1.0, 1.0, 0.22).CGColor;
    badgeContainer.translatesAutoresizingMaskIntoConstraints = NO;
    [badgeGlow addSubview:badgeContainer];

    NDGradientView* badge = [[NDGradientView alloc] initWithTopColor:kCoralStart()
                                                         bottomColor:kCoralEnd()
                                                          startPoint:CGPointMake(0.0, 1.0)
                                                            endPoint:CGPointMake(1.0, 0.0)];
    badge.translatesAutoresizingMaskIntoConstraints = NO;
    [badgeContainer addSubview:badge];

    NSTextField* badgeLbl = [NSTextField labelWithString:@"RD"];
    badgeLbl.font = [NSFont monospacedSystemFontOfSize:13 weight:NSFontWeightHeavy];
    badgeLbl.textColor = [NSColor whiteColor];
    badgeLbl.alignment = NSTextAlignmentCenter;
    badgeLbl.translatesAutoresizingMaskIntoConstraints = NO;
    [badge addSubview:badgeLbl];
    [NSLayoutConstraint activateConstraints:@[
        [badge.topAnchor constraintEqualToAnchor:badgeContainer.topAnchor],
        [badge.bottomAnchor constraintEqualToAnchor:badgeContainer.bottomAnchor],
        [badge.leadingAnchor constraintEqualToAnchor:badgeContainer.leadingAnchor],
        [badge.trailingAnchor constraintEqualToAnchor:badgeContainer.trailingAnchor],
        [badgeLbl.centerXAnchor constraintEqualToAnchor:badge.centerXAnchor],
        [badgeLbl.centerYAnchor constraintEqualToAnchor:badge.centerYAnchor]
    ]];

    NSTextField* brand = [NSTextField labelWithString:@"RaguDesk"];
    brand.font = [NSFont systemFontOfSize:15 weight:NSFontWeightBold];
    brand.textColor = kTextPrimary();
    brand.translatesAutoresizingMaskIntoConstraints = NO;
    [brandArea addSubview:brand];

    NSBox* verPill = [self makeCardBoxWithBg:kBgPillVer() radius:5.5 borderColor:kCoralGlowBdr()];
    [brandArea addSubview:verPill];

    NSTextField* verPillTxt = [NSTextField labelWithString:@"2.0"];
    verPillTxt.font = [NSFont monospacedSystemFontOfSize:10 weight:NSFontWeightBold];
    verPillTxt.textColor = kCoralEnd();
    verPillTxt.translatesAutoresizingMaskIntoConstraints = NO;
    [verPill.contentView addSubview:verPillTxt];

    NSTextField* tag = [NSTextField labelWithString:@"ScreenCaptureKit · Zero-Copy Engine"];
    tag.font = [NSFont systemFontOfSize:10 weight:NSFontWeightMedium];
    tag.textColor = kTextMuted();
    tag.lineBreakMode = NSLineBreakByTruncatingTail;
    tag.translatesAutoresizingMaskIntoConstraints = NO;
    [brandArea addSubview:tag];

    _navDevices = [NDNavButton topNavWithTitle:@"Split Hub" symbol:@"rectangle.split.2x1" tag:0 target:self action:@selector(navClicked:)];
    _navHost = [NDNavButton topNavWithTitle:@"Host Studio" symbol:@"terminal" tag:1 target:self action:@selector(navClicked:)];
    _navRelay = [NDNavButton topNavWithTitle:@"WAN Relay" symbol:@"arrow.up.right" tag:2 target:self action:@selector(navClicked:)];
    _navTransfers = [NDNavButton topNavWithTitle:@"Transfers" symbol:@"folder" tag:99 target:self action:@selector(toggleDrawerClicked:)];
    _navTransfers.drawerOpen = _drawerVisible;
    _navSettings = [NDNavButton topNavWithTitle:@"Settings" symbol:@"gearshape" tag:3 target:self action:@selector(navClicked:)];

    _sidebarQuitBtn = [NDPillButton buttonWithTitle:@""
                                             symbol:@"power"
                                              style:NDButtonStyleDangerSubtle
                                             target:self
                                             action:@selector(sidebarQuitClicked:)];
    _sidebarQuitBtn.toolTip = @"Quit RaguDesk";
    _sidebarQuitBtn.translatesAutoresizingMaskIntoConstraints = NO;
    [_sidebarQuitBtn.widthAnchor constraintEqualToConstant:32].active = YES;
    [_sidebarQuitBtn.heightAnchor constraintEqualToConstant:30].active = YES;

    NSStackView* navStack = [NSStackView stackViewWithViews:@[
        _navDevices, _navHost, _navRelay, _navTransfers, _navSettings, _sidebarQuitBtn
    ]];
    navStack.orientation = NSUserInterfaceLayoutOrientationHorizontal;
    navStack.alignment = NSLayoutAttributeCenterY;
    navStack.spacing = 6;
    navStack.translatesAutoresizingMaskIntoConstraints = NO;
    [topBar addSubview:navStack];

    // 2. Center Workspace (#0E131D -> #0A0E15)
    NDGradientView* center = [[NDGradientView alloc] initWithTopColor:kBgTop()
                                                          bottomColor:kBgBottom()
                                                           startPoint:CGPointMake(0.5, 1.0)
                                                             endPoint:CGPointMake(0.5, 0.0)];
    center.translatesAutoresizingMaskIntoConstraints = NO;
    [root addSubview:center];

    _pageDevices = [self buildDevicesPage];
    _pageHost = [self buildHostPage];
    _pageRelay = [self buildRemoteRelayPage];
    _pageSettings = [self buildSettingsPage];
    for (NSView* p in @[_pageDevices, _pageHost, _pageRelay, _pageSettings]) {
        p.translatesAutoresizingMaskIntoConstraints = NO;
        [center addSubview:p];
        [NSLayoutConstraint activateConstraints:@[
            [p.topAnchor constraintEqualToAnchor:center.topAnchor],
            [p.bottomAnchor constraintEqualToAnchor:center.bottomAnchor],
            [p.leadingAnchor constraintEqualToAnchor:center.leadingAnchor],
            [p.trailingAnchor constraintEqualToAnchor:center.trailingAnchor]
        ]];
    }

    // 3. Right File Transfers Drawer (292pt, hidden by default — toggle via Top Bar Transfers)
    _fileDrawer = [self buildFileTransfersDrawer];
    _fileDrawer.hidden = YES;
    [root addSubview:_fileDrawer];
    _drawerWidthConstraint = [_fileDrawer.widthAnchor constraintEqualToConstant:0.0];

    // 4. Bottom 3-Zone Telemetry Strip (28pt)
    NSView* bottomBar = [[NSView alloc] init];
    bottomBar.wantsLayer = YES;
    bottomBar.layer.backgroundColor = ndColor(0x0B / 255.0, 0x0F / 255.0, 0x17 / 255.0).CGColor;
    bottomBar.translatesAutoresizingMaskIntoConstraints = NO;
    [root addSubview:bottomBar];

    NSView* bottomLine = [self makeHairline];
    [bottomBar addSubview:bottomLine];

    _bottomBarDot = [[NSView alloc] init];
    _bottomBarDot.wantsLayer = YES;
    _bottomBarDot.layer.backgroundColor = kTextMuted().CGColor;
    _bottomBarDot.layer.cornerRadius = 3.5;
    _bottomBarDot.translatesAutoresizingMaskIntoConstraints = NO;
    [bottomBar addSubview:_bottomBarDot];

    _bottomBarLabel = [NSTextField labelWithString:@"VideoToolbox · Host Standby · Port 47989"];
    _bottomBarLabel.font = [NSFont monospacedSystemFontOfSize:10.5 weight:NSFontWeightRegular];
    _bottomBarLabel.textColor = kTextSec();
    _bottomBarLabel.alignment = NSTextAlignmentLeft;
    _bottomBarLabel.lineBreakMode = NSLineBreakByTruncatingTail;
    _bottomBarLabel.translatesAutoresizingMaskIntoConstraints = NO;
    [_bottomBarLabel setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow
                                              forOrientation:NSLayoutConstraintOrientationHorizontal];
    [bottomBar addSubview:_bottomBarLabel];

    NSTextField* bottomMid = [NSTextField labelWithString:@"X25519 + ChaCha20 · Opus · RS-FEC"];
    bottomMid.font = [NSFont monospacedSystemFontOfSize:10.5 weight:NSFontWeightRegular];
    bottomMid.textColor = kTextMuted();
    bottomMid.alignment = NSTextAlignmentCenter;
    bottomMid.translatesAutoresizingMaskIntoConstraints = NO;
    [bottomBar addSubview:bottomMid];

    _bottomBarRightLabel = [NSTextField labelWithString:@"0 online · v2.0"];
    _bottomBarRightLabel.font = [NSFont monospacedSystemFontOfSize:10.5 weight:NSFontWeightRegular];
    _bottomBarRightLabel.textColor = kTextMuted();
    _bottomBarRightLabel.alignment = NSTextAlignmentRight;
    _bottomBarRightLabel.translatesAutoresizingMaskIntoConstraints = NO;
    [bottomBar addSubview:_bottomBarRightLabel];

    [NSLayoutConstraint activateConstraints:@[
        [topBar.topAnchor constraintEqualToAnchor:root.topAnchor],
        [topBar.leadingAnchor constraintEqualToAnchor:root.leadingAnchor],
        [topBar.trailingAnchor constraintEqualToAnchor:root.trailingAnchor],
        [topBar.heightAnchor constraintEqualToConstant:54],

        [topBorder.bottomAnchor constraintEqualToAnchor:topBar.bottomAnchor],
        [topBorder.leadingAnchor constraintEqualToAnchor:topBar.leadingAnchor],
        [topBorder.trailingAnchor constraintEqualToAnchor:topBar.trailingAnchor],

        [brandArea.leadingAnchor constraintEqualToAnchor:topBar.leadingAnchor constant:82],
        [brandArea.centerYAnchor constraintEqualToAnchor:topBar.centerYAnchor],
        [brandArea.heightAnchor constraintEqualToConstant:36],

        [badgeGlow.leadingAnchor constraintEqualToAnchor:brandArea.leadingAnchor],
        [badgeGlow.centerYAnchor constraintEqualToAnchor:brandArea.centerYAnchor],
        [badgeGlow.widthAnchor constraintEqualToConstant:32],
        [badgeGlow.heightAnchor constraintEqualToConstant:32],

        [badgeContainer.topAnchor constraintEqualToAnchor:badgeGlow.topAnchor],
        [badgeContainer.bottomAnchor constraintEqualToAnchor:badgeGlow.bottomAnchor],
        [badgeContainer.leadingAnchor constraintEqualToAnchor:badgeGlow.leadingAnchor],
        [badgeContainer.trailingAnchor constraintEqualToAnchor:badgeGlow.trailingAnchor],

        [brand.topAnchor constraintEqualToAnchor:badgeGlow.topAnchor constant:-1],
        [brand.leadingAnchor constraintEqualToAnchor:badgeGlow.trailingAnchor constant:9],

        [verPill.centerYAnchor constraintEqualToAnchor:brand.centerYAnchor],
        [verPill.leadingAnchor constraintEqualToAnchor:brand.trailingAnchor constant:6],
        [verPill.widthAnchor constraintEqualToConstant:28],
        [verPill.heightAnchor constraintEqualToConstant:17],
        [verPillTxt.centerXAnchor constraintEqualToAnchor:verPill.contentView.centerXAnchor],
        [verPillTxt.centerYAnchor constraintEqualToAnchor:verPill.contentView.centerYAnchor],

        [tag.topAnchor constraintEqualToAnchor:brand.bottomAnchor constant:1],
        [tag.leadingAnchor constraintEqualToAnchor:brand.leadingAnchor],
        [tag.trailingAnchor constraintEqualToAnchor:brandArea.trailingAnchor],

        [navStack.centerYAnchor constraintEqualToAnchor:topBar.centerYAnchor],
        [navStack.trailingAnchor constraintEqualToAnchor:topBar.trailingAnchor constant:-14],
        [navStack.leadingAnchor constraintGreaterThanOrEqualToAnchor:brandArea.trailingAnchor constant:12],

        [bottomBar.leadingAnchor constraintEqualToAnchor:root.leadingAnchor],
        [bottomBar.trailingAnchor constraintEqualToAnchor:root.trailingAnchor],
        [bottomBar.bottomAnchor constraintEqualToAnchor:root.bottomAnchor],
        [bottomBar.heightAnchor constraintEqualToConstant:28],

        [bottomLine.topAnchor constraintEqualToAnchor:bottomBar.topAnchor],
        [bottomLine.leadingAnchor constraintEqualToAnchor:bottomBar.leadingAnchor],
        [bottomLine.trailingAnchor constraintEqualToAnchor:bottomBar.trailingAnchor],

        [_bottomBarDot.leadingAnchor constraintEqualToAnchor:bottomBar.leadingAnchor constant:14],
        [_bottomBarDot.centerYAnchor constraintEqualToAnchor:bottomBar.centerYAnchor],
        [_bottomBarDot.widthAnchor constraintEqualToConstant:7],
        [_bottomBarDot.heightAnchor constraintEqualToConstant:7],

        [_bottomBarLabel.leadingAnchor constraintEqualToAnchor:_bottomBarDot.trailingAnchor constant:8],
        [_bottomBarLabel.centerYAnchor constraintEqualToAnchor:bottomBar.centerYAnchor],
        [_bottomBarLabel.trailingAnchor constraintLessThanOrEqualToAnchor:bottomMid.leadingAnchor constant:-12],

        [bottomMid.centerXAnchor constraintEqualToAnchor:bottomBar.centerXAnchor],
        [bottomMid.centerYAnchor constraintEqualToAnchor:bottomBar.centerYAnchor],

        [_bottomBarRightLabel.trailingAnchor constraintEqualToAnchor:bottomBar.trailingAnchor constant:-14],
        [_bottomBarRightLabel.centerYAnchor constraintEqualToAnchor:bottomBar.centerYAnchor],

        [center.topAnchor constraintEqualToAnchor:topBar.bottomAnchor],
        [center.bottomAnchor constraintEqualToAnchor:bottomBar.topAnchor],
        [center.leadingAnchor constraintEqualToAnchor:root.leadingAnchor],
        [center.trailingAnchor constraintEqualToAnchor:_fileDrawer.leadingAnchor],

        [_fileDrawer.topAnchor constraintEqualToAnchor:topBar.bottomAnchor],
        [_fileDrawer.bottomAnchor constraintEqualToAnchor:bottomBar.topAnchor],
        [_fileDrawer.trailingAnchor constraintEqualToAnchor:root.trailingAnchor],
        _drawerWidthConstraint
    ]];

    [self selectPage:0];
    [_mainWindow center];
    [_mainWindow makeKeyAndOrderFront:nil];
}

// ============================================================================
// Page 0: Devices (RaguDesk 2.0 Two-Column Card Grid + Filters + Quick Connect)
// ============================================================================
- (std::vector<novadesk::DiscoveredHost>)deduplicatedLiveHosts {
    std::vector<novadesk::DiscoveredHost> raw;
    {
        std::lock_guard<std::mutex> lk(_discMu);
        raw = _hosts;
    }
    auto isLoopback = [](const std::string& ip) {
        return ip == "127.0.0.1" || ip.rfind("127.", 0) == 0 || ip == "::1" || ip == "localhost";
    };
    std::vector<novadesk::DiscoveredHost> out;
    out.reserve(raw.size());
    for (const auto& h : raw) {
        bool merged = false;
        for (auto& ex : out) {
            bool sameId = (!h.host_id.empty() && h.host_id == ex.host_id);
            bool sameEp = (h.host_id.empty() && ex.host_id.empty() &&
                           h.hostname == ex.hostname && h.tcp_port == ex.tcp_port);
            if (sameId || sameEp) {
                merged = true;
                bool curLo = isLoopback(ex.ip);
                bool newLo = isLoopback(h.ip);
                bool preferNew = (curLo && !newLo) ||
                    (curLo == newLo && h.rtt_ms > 0.0 && (ex.rtt_ms <= 0.0 || h.rtt_ms < ex.rtt_ms));
                if (preferNew) {
                    novadesk::DiscoveredHost m = h;
                    if (m.hostname.empty()) m.hostname = ex.hostname;
                    if (m.os_name.empty()) m.os_name = ex.os_name;
                    if (m.encoder.empty()) m.encoder = ex.encoder;
                    if (m.mac_address.empty()) m.mac_address = ex.mac_address;
                    if (m.width == 0 && ex.width > 0) { m.width = ex.width; m.height = ex.height; }
                    if (m.rtt_history.size() < ex.rtt_history.size()) m.rtt_history = ex.rtt_history;
                    ex = std::move(m);
                } else {
                    if (ex.hostname.empty()) ex.hostname = h.hostname;
                    if (ex.os_name.empty()) ex.os_name = h.os_name;
                    if (ex.encoder.empty()) ex.encoder = h.encoder;
                    if (ex.mac_address.empty()) ex.mac_address = h.mac_address;
                    if (ex.width == 0 && h.width > 0) { ex.width = h.width; ex.height = h.height; }
                    if (ex.rtt_history.size() < h.rtt_history.size()) ex.rtt_history = h.rtt_history;
                }
                break;
            }
        }
        if (!merged) out.push_back(h);
    }
    return out;
}

- (BOOL)isSelfHost:(const novadesk::DiscoveredHost&)h localIps:(const std::vector<std::string>&)localIps {
    if (!_localHostId.empty() && h.host_id == _localHostId) return YES;
    if (h.ip == "127.0.0.1" || h.ip == "::1") return YES;
    return (std::find(localIps.begin(), localIps.end(), h.ip) != localIps.end()) ? YES : NO;
}

- (void)brandClicked:(id)sender {
    (void)sender;
    [_mainWindow makeFirstResponder:nil];
    [self selectPage:0];
}

- (void)openHostStudioClicked:(id)sender {
    (void)sender;
    [_mainWindow makeFirstResponder:nil];
    [self selectPage:1];
}

- (void)hubHostSwitchChanged:(id)sender {
    (void)sender;
    [self toggleHostClicked:sender];
}

- (void)syncHubPresetTiles {
    if (!_presetPopup || !_hubPresetBtns) return;
    NSInteger activeTag = _presetPopup.indexOfSelectedItem;
    for (NSBox* tile in _hubPresetBtns) {
        BOOL active = (tile.identifier != nil && tile.identifier.integerValue == activeTag);
        tile.fillColor = active
            ? ndColor(0xE9 / 255.0, 0x53 / 255.0, 0x4F / 255.0, 0.14)
            : kBgSurface();
        tile.borderColor = active ? kCoralGlowBdr() : kBorderHair(0.09);
    }
}

- (void)hubPresetTileClicked:(NSButton*)sender {
    if (!_presetPopup) return;
    NSInteger idx = sender.tag;
    if (idx >= 0 && idx < _presetPopup.numberOfItems) {
        [_presetPopup selectItemAtIndex:idx];
        [self presetChanged:nil];
    }
}

- (void)setQuickConnectVisible:(BOOL)visible {
    (void)visible;
    _quickConnectVisible = YES;
    if (_quickConnectBox) _quickConnectBox.hidden = NO;
}

- (void)toggleQuickConnectClicked:(id)sender {
    (void)sender;
    if (_ipField && _ipField.stringValue.length > 0 && _pinField) {
        [_mainWindow makeFirstResponder:_pinField];
    } else if (_ipField) {
        [_mainWindow makeFirstResponder:_ipField];
    }
}

- (void)filterPillClicked:(NSButton*)sender {
    _deviceFilter = sender.tag;
    for (NSUInteger i = 0; i < _filterBtns.count; ++i) {
        NDPillButton* b = _filterBtns[i];
        b.pillStyle = (b.tag == _deviceFilter) ? NDButtonStyleFilterActive : NDButtonStyleFilterIdle;
    }
    [self rebuildDeviceCardsForce:YES];
}

- (void)controlTextDidChange:(NSNotification*)obj {
    if (obj.object == _searchField) {
        [self rebuildDeviceCardsForce:NO];
    } else if (obj.object == _relayServerField) {
        [[NSUserDefaults standardUserDefaults] setObject:_relayServerField.stringValue
                                                  forKey:@"pref_relay_endpoint"];
    }
}

- (void)copyRemoteIdClicked:(id)sender {
    NSPasteboard* pb = [NSPasteboard generalPasteboard];
    [pb clearContents];
    [pb setString:safeNSString(_remoteIdStr) forType:NSPasteboardTypeString];
    if ([sender isKindOfClass:[NDPillButton class]]) {
        NDPillButton* btn = (NDPillButton*)sender;
        if (![btn.title isEqualToString:@"Copied"]) {
            NSString* orig = [btn.title copy];
            [btn setTitle:@"Copied"];
            __weak NDPillButton* weakBtn = btn;
            dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(1.4 * NSEC_PER_SEC)),
                           dispatch_get_main_queue(), ^{
                               NDPillButton* b = weakBtn;
                               if (b) [b setTitle:(orig.length > 0 ? orig : @"Copy")];
                           });
        }
    }
}

- (void)refreshTelemetryStrip {
    auto live = [self deduplicatedLiveHosts];
    auto localIps = novadesk::get_local_lan_ips();
    size_t lanOnline = 0;
    for (const auto& h : live) {
        if (![self isSelfHost:h localIps:localIps]) ++lanOnline;
    }
    BOOL hosting = (_hostEngine && _hostEngine->is_running());
    uint16_t port = _activeHostPort ? _activeHostPort : novadesk::kControlPort;
    if (_bottomBarLabel) {
        _bottomBarLabel.stringValue = [NSString stringWithFormat:
            @"VideoToolbox · %@ (Port %u)",
            hosting ? @"Host Live · E2EE Ready" : @"Host Standby", port];
    }
    if (_bottomBarDot) {
        _bottomBarDot.layer.backgroundColor = ((hosting || lanOnline > 0) ? kEmerald() : kTextMuted()).CGColor;
    }
    if (_bottomBarRightLabel) {
        _bottomBarRightLabel.stringValue = [NSString stringWithFormat:@"%zu online · v2.0", lanOnline];
    }
    if (_hubPeersPill && _hubPeersPillLabel) {
        _hubPeersPill.fillColor = lanOnline > 0 ? kEmeraldBg() : kBgPillVer();
        _hubPeersPill.borderColor = lanOnline > 0 ? kEmeraldBdr() : kBorderHair(0.10);
        _hubPeersPillLabel.textColor = lanOnline > 0 ? kEmerald() : kTextSec();
        _hubPeersPillLabel.stringValue = [NSString stringWithFormat:@"● %zu online", lanOnline];
    }
    if (_localNodeTitle) {
        _localNodeTitle.stringValue = hosting ? @"This Mac · Hosting" : @"This Mac · Ready";
    }
    if (_localNodeDot) {
        BOOL active = (hosting || lanOnline > 0);
        _localNodeDot.layer.backgroundColor = (active ? kEmerald() : kTextMuted()).CGColor;
        _localNodeDot.layer.shadowOpacity = active ? 0.65f : 0.0f;
    }
}

- (NSView*)buildDevicesPage {
    NSView* page = [[NSView alloc] init];

    // ---------- LEFT SPLIT PANE (432pt): THIS PC · HOST ----------
    NSView* hostPane = [[NSView alloc] init];
    hostPane.wantsLayer = YES;
    hostPane.layer.backgroundColor = ndColor(0x10 / 255.0, 0x15 / 255.0, 0x1F / 255.0).CGColor;
    hostPane.translatesAutoresizingMaskIntoConstraints = NO;
    [page addSubview:hostPane];

    NSView* splitBorder = [[NSView alloc] init];
    splitBorder.wantsLayer = YES;
    splitBorder.layer.backgroundColor = kBorderHair(0.08).CGColor;
    splitBorder.translatesAutoresizingMaskIntoConstraints = NO;
    [hostPane addSubview:splitBorder];

    NSTextField* hlTitle = [NSTextField labelWithString:@"THIS PC · HOST"];
    hlTitle.font = [NSFont systemFontOfSize:12.5 weight:NSFontWeightHeavy];
    hlTitle.textColor = kTextPrimary();
    hlTitle.translatesAutoresizingMaskIntoConstraints = NO;
    [hostPane addSubview:hlTitle];

    _hubHostSwitch = [NDToggleSwitch switchWithOn:NO emerald:YES target:self action:@selector(hubHostSwitchChanged:)];
    [hostPane addSubview:_hubHostSwitch];

    _hubHostPill = [self makeCardBoxWithBg:kBgPillVer() radius:11.0 borderColor:kBorderHair(0.10)];
    [hostPane addSubview:_hubHostPill];
    _hubHostPillLabel = [NSTextField labelWithString:@"● Offline"];
    _hubHostPillLabel.font = [NSFont systemFontOfSize:10.5 weight:NSFontWeightSemibold];
    _hubHostPillLabel.textColor = kTextSec();
    _hubHostPillLabel.translatesAutoresizingMaskIntoConstraints = NO;
    [_hubHostPill.contentView addSubview:_hubHostPillLabel];

    // Self Preview Card
    NDDevicePreviewView* hlPreview = [[NDDevicePreviewView alloc] initWithFrame:NSZeroRect];
    hlPreview.osName = @"macOS · Metal";
    hlPreview.osIconImage = [self loadDeviceAsset:@"os-macos"];
    hlPreview.fallbackPreviewImage = [self loadDeviceAsset:@"preview-macos"];
    hlPreview.online = YES;
    hlPreview.customRouteBadge = @"VideoToolbox HW";
    hlPreview.translatesAutoresizingMaskIntoConstraints = NO;
    [hostPane addSubview:hlPreview];

    // Remote ID + LAN IP Card
    auto ips = novadesk::get_local_lan_ips();
    NSString* localIp = ips.empty() ? @"127.0.0.1" : safeNSString(ips[0]);
    NSBox* hlRidCard = [self makeCardBoxWithBg:ndColor(0x13 / 255.0, 0x1A / 255.0, 0x26 / 255.0)
                                        radius:10.0
                                   borderColor:kBorderHair(0.09)];
    [hostPane addSubview:hlRidCard];
    NSView* rcv = hlRidCard.contentView;

    NSTextField* hlRidK = [self makeSectionKicker:[NSString stringWithFormat:@"REMOTE ID · %@", localIp]];
    NSTextField* hlRidV = [NSTextField labelWithString:safeNSString(_remoteIdStr)];
    hlRidV.font = [NSFont monospacedSystemFontOfSize:14.5 weight:NSFontWeightHeavy];
    hlRidV.textColor = kTextPrimary();
    hlRidV.translatesAutoresizingMaskIntoConstraints = NO;

    NDPillButton* hlRidCopy = [NDPillButton buttonWithTitle:@"Copy"
                                                     symbol:nil
                                                      style:NDButtonStyleSecondaryDark
                                                     target:self
                                                     action:@selector(copyRemoteIdClicked:)];
    hlRidCopy.translatesAutoresizingMaskIntoConstraints = NO;
    [rcv addSubview:hlRidK];
    [rcv addSubview:hlRidV];
    [rcv addSubview:hlRidCopy];

    // Coral ACCESS PIN Hero Card
    NSBox* hlPinCard = [self makeCardBoxWithBg:kBgPinHero() radius:12.0 borderColor:kCoralGlowBdr()];
    [hostPane addSubview:hlPinCard];
    NSView* hpv = hlPinCard.contentView;

    NSTextField* hlPinK = [self makeSectionKicker:@"ACCESS PIN"];
    NDPillButton* hlPinCopy = [NDPillButton buttonWithTitle:@"Copy"
                                                     symbol:nil
                                                      style:NDButtonStyleSecondaryDark
                                                     target:self
                                                     action:@selector(copyHostPin:)];
    hlPinCopy.translatesAutoresizingMaskIntoConstraints = NO;
    NDPillButton* hlPinNew = [NDPillButton buttonWithTitle:@"New PIN"
                                                    symbol:nil
                                                     style:NDButtonStyleSecondaryDark
                                                    target:self
                                                    action:@selector(regenerateHostPin:)];
    hlPinNew.translatesAutoresizingMaskIntoConstraints = NO;
    [hpv addSubview:hlPinK];
    [hpv addSubview:hlPinCopy];
    [hpv addSubview:hlPinNew];

    NSString* initPin = safeNSString(novadesk::load_or_create_host_pin());
    [_hubPinKeycaps removeAllObjects];
    NSMutableArray<NSView*>* hubCapBoxes = [NSMutableArray arrayWithCapacity:6];
    for (NSUInteger i = 0; i < 6; ++i) {
        NSBox* kc = [self makeCardBoxWithBg:kBgSecondary() radius:8.0 borderColor:kBorderHair(0.11)];
        [kc.widthAnchor constraintEqualToConstant:40].active = YES;
        [kc.heightAnchor constraintEqualToConstant:38].active = YES;
        NSString* ch = (i < initPin.length) ? [initPin substringWithRange:NSMakeRange(i, 1)] : @"0";
        NSTextField* d = [NSTextField labelWithString:ch];
        d.font = [NSFont monospacedDigitSystemFontOfSize:19 weight:NSFontWeightHeavy];
        d.textColor = [NSColor whiteColor];
        d.alignment = NSTextAlignmentCenter;
        d.translatesAutoresizingMaskIntoConstraints = NO;
        [kc.contentView addSubview:d];
        [NSLayoutConstraint activateConstraints:@[
            [d.centerXAnchor constraintEqualToAnchor:kc.contentView.centerXAnchor],
            [d.centerYAnchor constraintEqualToAnchor:kc.contentView.centerYAnchor]
        ]];
        [_hubPinKeycaps addObject:d];
        [hubCapBoxes addObject:kc];
    }
    NSStackView* hlKeycapStack = [NSStackView stackViewWithViews:hubCapBoxes];
    hlKeycapStack.spacing = 6;
    hlKeycapStack.translatesAutoresizingMaskIntoConstraints = NO;
    [hpv addSubview:hlKeycapStack];

    // Live Pipeline & Telemetry Sparkline Card
    NSBox* hlWaveCard = [self makeCardBoxWithBg:ndColor(0x13 / 255.0, 0x1A / 255.0, 0x26 / 255.0)
                                         radius:10.0
                                    borderColor:kBorderHair(0.09)];
    [hostPane addSubview:hlWaveCard];
    NSView* wcv = hlWaveCard.contentView;

    NSBox* pipePill = [self makeCardBoxWithBg:ndColor(0x0D / 255.0, 0x11 / 255.0, 0x1A / 255.0)
                                       radius:7.0
                                  borderColor:kBorderHair(0.08)];
    [wcv addSubview:pipePill];
    NSTextField* pipePillLbl = [NSTextField labelWithString:@"ScreenCaptureKit -> VideoToolbox -> Opus 48k"];
    pipePillLbl.font = [NSFont monospacedSystemFontOfSize:10.5 weight:NSFontWeightRegular];
    pipePillLbl.textColor = ndColor(0xCB / 255.0, 0xD5 / 255.0, 0xE1 / 255.0);
    pipePillLbl.lineBreakMode = NSLineBreakByTruncatingTail;
    pipePillLbl.translatesAutoresizingMaskIntoConstraints = NO;
    [pipePill.contentView addSubview:pipePillLbl];

    _hubSparkView = [[NDMiniSparklineView alloc] initWithFrame:NSZeroRect];
    _hubSparkView.strokeColor = kEmerald();
    _hubSparkView.samples = _hubEncHistory;
    _hubSparkView.translatesAutoresizingMaskIntoConstraints = NO;
    [wcv addSubview:_hubSparkView];

    _hubTelemetryLabel = [NSTextField labelWithString:@"Standby · VideoToolbox Ready"];
    _hubTelemetryLabel.font = [NSFont monospacedSystemFontOfSize:10.5 weight:NSFontWeightRegular];
    _hubTelemetryLabel.textColor = kTextMono();
    _hubTelemetryLabel.translatesAutoresizingMaskIntoConstraints = NO;
    [wcv addSubview:_hubTelemetryLabel];

    NDPillButton* hlStudioBtn = [NDPillButton buttonWithTitle:@"Studio ->"
                                                       symbol:nil
                                                        style:NDButtonStyleSecondaryDark
                                                       target:self
                                                       action:@selector(openHostStudioClicked:)];
    hlStudioBtn.font = [NSFont systemFontOfSize:10.5 weight:NSFontWeightSemibold];
    hlStudioBtn.translatesAutoresizingMaskIntoConstraints = NO;
    [wcv addSubview:hlStudioBtn];

    // 2x2 Quick Profile Tiles
    [_hubPresetBtns removeAllObjects];
    auto makePresetTile = ^NSBox*(NSString* title, NSString* sub, NSInteger tag) {
        NSBox* tile = [self makeCardBoxWithBg:kBgSurface() radius:9.0 borderColor:kBorderHair(0.09)];
        tile.identifier = [NSString stringWithFormat:@"%ld", (long)tag];
        NSView* tv = tile.contentView;
        NSTextField* tt = [NSTextField labelWithString:title];
        tt.font = [NSFont systemFontOfSize:12 weight:NSFontWeightBold];
        tt.textColor = kTextPrimary();
        tt.translatesAutoresizingMaskIntoConstraints = NO;
        NSTextField* ts = [NSTextField labelWithString:sub];
        ts.font = [NSFont systemFontOfSize:10.5 weight:NSFontWeightRegular];
        ts.textColor = kTextSec();
        ts.translatesAutoresizingMaskIntoConstraints = NO;
        NSButton* hit = [[NSButton alloc] initWithFrame:NSZeroRect];
        hit.bordered = NO;
        hit.title = @"";
        hit.transparent = YES;
        hit.tag = tag;
        hit.target = self;
        hit.action = @selector(hubPresetTileClicked:);
        hit.translatesAutoresizingMaskIntoConstraints = NO;
        [tv addSubview:tt];
        [tv addSubview:ts];
        [tv addSubview:hit];
        [NSLayoutConstraint activateConstraints:@[
            [tile.heightAnchor constraintEqualToConstant:44],
            [tt.topAnchor constraintEqualToAnchor:tv.topAnchor constant:7],
            [tt.leadingAnchor constraintEqualToAnchor:tv.leadingAnchor constant:10],
            [tt.trailingAnchor constraintLessThanOrEqualToAnchor:tv.trailingAnchor constant:-8],
            [ts.topAnchor constraintEqualToAnchor:tt.bottomAnchor constant:1],
            [ts.leadingAnchor constraintEqualToAnchor:tv.leadingAnchor constant:10],
            [ts.trailingAnchor constraintLessThanOrEqualToAnchor:tv.trailingAnchor constant:-8],
            [hit.topAnchor constraintEqualToAnchor:tv.topAnchor],
            [hit.bottomAnchor constraintEqualToAnchor:tv.bottomAnchor],
            [hit.leadingAnchor constraintEqualToAnchor:tv.leadingAnchor],
            [hit.trailingAnchor constraintEqualToAnchor:tv.trailingAnchor]
        ]];
        return tile;
    };

    NSBox* t0 = makePresetTile(@"Gaming 120",    @"120 FPS · 50 Mbps", 2);
    NSBox* t1 = makePresetTile(@"Desktop 4:4:4", @"Crisp Text · 25M",  1);
    NSBox* t2 = makePresetTile(@"4K HDR",        @"10-bit P010 · 60M", 3);
    NSBox* t3 = makePresetTile(@"WAN Saver",     @"HEVC · 10 Mbps",    4);
    [_hubPresetBtns addObjectsFromArray:@[t0, t1, t2, t3]];

    NSStackView* pRow1 = [NSStackView stackViewWithViews:@[t0, t1]];
    pRow1.orientation = NSUserInterfaceLayoutOrientationHorizontal;
    pRow1.distribution = NSStackViewDistributionFillEqually;
    pRow1.spacing = 8;
    pRow1.translatesAutoresizingMaskIntoConstraints = NO;

    NSStackView* pRow2 = [NSStackView stackViewWithViews:@[t2, t3]];
    pRow2.orientation = NSUserInterfaceLayoutOrientationHorizontal;
    pRow2.distribution = NSStackViewDistributionFillEqually;
    pRow2.spacing = 8;
    pRow2.translatesAutoresizingMaskIntoConstraints = NO;

    [hostPane addSubview:pRow1];
    [hostPane addSubview:pRow2];

    // ---------- RIGHT SPLIT PANE (62%): REMOTE MACHINES ----------
    NSView* remotePane = [[NSView alloc] init];
    remotePane.translatesAutoresizingMaskIntoConstraints = NO;
    [page addSubview:remotePane];

    NSTextField* hdr = [NSTextField labelWithString:@"REMOTE MACHINES"];
    hdr.font = [NSFont systemFontOfSize:12.5 weight:NSFontWeightHeavy];
    hdr.textColor = kTextPrimary();
    hdr.translatesAutoresizingMaskIntoConstraints = NO;
    [remotePane addSubview:hdr];

    _hubPeersPill = [self makeCardBoxWithBg:kBgPillVer() radius:11.0 borderColor:kBorderHair(0.10)];
    [remotePane addSubview:_hubPeersPill];
    _hubPeersPillLabel = [NSTextField labelWithString:@"● 0 online"];
    _hubPeersPillLabel.font = [NSFont systemFontOfSize:10.5 weight:NSFontWeightSemibold];
    _hubPeersPillLabel.textColor = kTextSec();
    _hubPeersPillLabel.translatesAutoresizingMaskIntoConstraints = NO;
    [_hubPeersPill.contentView addSubview:_hubPeersPillLabel];

    NSBox* filterTrack = [self makeCardBoxWithBg:ndColor(0x13 / 255.0, 0x1A / 255.0, 0x26 / 255.0)
                                          radius:8.5
                                     borderColor:kBorderHair(0.10)];
    [remotePane addSubview:filterTrack];
    NSView* ftv = filterTrack.contentView;

    [_filterBtns removeAllObjects];
    NSArray<NSString*>* filterTitles = @[@"All", @"Online", @"LAN", @"Remote"];
    NSMutableArray<NSView*>* fViews = [NSMutableArray arrayWithCapacity:4];
    for (NSUInteger i = 0; i < filterTitles.count; ++i) {
        NDPillButton* fb = [NDPillButton buttonWithTitle:filterTitles[i]
                                                  symbol:nil
                                                   style:(i == 0 ? NDButtonStyleFilterActive : NDButtonStyleFilterIdle)
                                                  target:self
                                                  action:@selector(filterPillClicked:)];
        fb.tag = static_cast<NSInteger>(i);
        fb.font = [NSFont systemFontOfSize:11.5 weight:NSFontWeightSemibold];
        fb.translatesAutoresizingMaskIntoConstraints = NO;
        [fb.heightAnchor constraintEqualToConstant:24].active = YES;
        [fb.widthAnchor constraintGreaterThanOrEqualToConstant:36].active = YES;
        [_filterBtns addObject:fb];
        [fViews addObject:fb];
    }
    NSStackView* filterStack = [NSStackView stackViewWithViews:fViews];
    filterStack.orientation = NSUserInterfaceLayoutOrientationHorizontal;
    filterStack.spacing = 2;
    filterStack.translatesAutoresizingMaskIntoConstraints = NO;
    [ftv addSubview:filterStack];

    _searchField = [self makeDarkTextFieldWithPlaceholder:@"Search"
                                                     font:[NSFont systemFontOfSize:12 weight:NSFontWeightMedium]];
    if ([_searchField.cell isKindOfClass:[NDPaddedTextFieldCell class]]) {
        ((NDPaddedTextFieldCell*)_searchField.cell).leftPad = 28.0;
    }
    _searchField.delegate = self;
    [remotePane addSubview:_searchField];

    NSImageView* searchIcon = [[NSImageView alloc] init];
    if (@available(macOS 11.0, *)) {
        searchIcon.image = [NSImage imageWithSystemSymbolName:@"magnifyingglass" accessibilityDescription:@"Search"];
        searchIcon.symbolConfiguration = [NSImageSymbolConfiguration configurationWithPointSize:11.5 weight:NSFontWeightMedium];
    }
    if (@available(macOS 10.14, *)) {
        searchIcon.contentTintColor = kTextMuted();
    }
    searchIcon.translatesAutoresizingMaskIntoConstraints = NO;
    [_searchField addSubview:searchIcon];

    NDPillButton* topScanBtn = [NDPillButton buttonWithTitle:@"Scan"
                                                      symbol:@"arrow.clockwise"
                                                       style:NDButtonStyleSecondaryDark
                                                      target:self
                                                      action:@selector(scanClicked:)];
    topScanBtn.translatesAutoresizingMaskIntoConstraints = NO;
    [remotePane addSubview:topScanBtn];

    // Always-visible 1-Line Instant Quick Connect Bar
    _quickConnectBox = [self makeCardBoxWithBg:ndColor(0x13 / 255.0, 0x1A / 255.0, 0x26 / 255.0)
                                        radius:10.5
                                   borderColor:kBorderHair(0.09)];
    [remotePane addSubview:_quickConnectBox];
    NSView* qcv = _quickConnectBox.contentView;

    NSFont* mono12 = [NSFont monospacedSystemFontOfSize:12 weight:NSFontWeightMedium];
    _ipField = [self makeDarkTextFieldWithPlaceholder:@"Host IP or RD-XXXX-XXXX" font:mono12];
    _portField = [self makeDarkTextFieldWithPlaceholder:@"47989" font:mono12];
    _portField.stringValue = @"47989";
    _pinField = [self makeDarkTextFieldWithPlaceholder:@"PIN"
                                                  font:[NSFont monospacedSystemFontOfSize:12 weight:NSFontWeightBold]];

    _connectBtn = [NDPillButton buttonWithTitle:@"Connect"
                                         symbol:nil
                                          style:NDButtonStylePrimaryCoral
                                         target:self
                                         action:@selector(connectClicked:)];
    _connectBtn.keyEquivalent = @"\r";
    _connectBtn.translatesAutoresizingMaskIntoConstraints = NO;

    _filesBtn = [NDPillButton buttonWithTitle:@"Files"
                                       symbol:@"folder"
                                        style:NDButtonStyleSecondaryDark
                                       target:self
                                       action:@selector(openStandaloneFiles:)];
    _filesBtn.translatesAutoresizingMaskIntoConstraints = NO;

    [qcv addSubview:_ipField];
    [qcv addSubview:_portField];
    [qcv addSubview:_pinField];
    [qcv addSubview:_connectBtn];
    [qcv addSubview:_filesBtn];

    _spinner = [[NSProgressIndicator alloc] init];
    _spinner.style = NSProgressIndicatorStyleSpinning;
    _spinner.controlSize = NSControlSizeSmall;
    _spinner.displayedWhenStopped = NO;
    _spinner.translatesAutoresizingMaskIntoConstraints = NO;
    [remotePane addSubview:_spinner];

    _statusLabel = [NSTextField labelWithString:@"Enter IP or Remote ID + 6-digit PIN once to pair, or click any card below."];
    _statusLabel.font = [NSFont systemFontOfSize:11];
    _statusLabel.textColor = kTextMuted();
    _statusLabel.lineBreakMode = NSLineBreakByTruncatingTail;
    _statusLabel.translatesAutoresizingMaskIntoConstraints = NO;
    [_statusLabel setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow
                                           forOrientation:NSLayoutConstraintOrientationHorizontal];
    [remotePane addSubview:_statusLabel];

    NSScrollView* scroll = [[NSScrollView alloc] init];
    scroll.hasVerticalScroller = YES;
    scroll.autohidesScrollers = YES;
    scroll.drawsBackground = NO;
    scroll.translatesAutoresizingMaskIntoConstraints = NO;
    [remotePane addSubview:scroll];

    _deviceCardsStack = [[NSStackView alloc] init];
    _deviceCardsStack.orientation = NSUserInterfaceLayoutOrientationVertical;
    _deviceCardsStack.alignment = NSLayoutAttributeWidth;
    _deviceCardsStack.spacing = 12;
    _deviceCardsStack.translatesAutoresizingMaskIntoConstraints = NO;

    NDFlippedView* docView = [[NDFlippedView alloc] init];
    docView.translatesAutoresizingMaskIntoConstraints = NO;
    [docView addSubview:_deviceCardsStack];
    scroll.documentView = docView;

    [NSLayoutConstraint activateConstraints:@[
        // Split Panes
        [hostPane.topAnchor constraintEqualToAnchor:page.topAnchor],
        [hostPane.bottomAnchor constraintEqualToAnchor:page.bottomAnchor],
        [hostPane.leadingAnchor constraintEqualToAnchor:page.leadingAnchor],
        [hostPane.widthAnchor constraintEqualToConstant:430],

        [splitBorder.topAnchor constraintEqualToAnchor:hostPane.topAnchor],
        [splitBorder.bottomAnchor constraintEqualToAnchor:hostPane.bottomAnchor],
        [splitBorder.trailingAnchor constraintEqualToAnchor:hostPane.trailingAnchor],
        [splitBorder.widthAnchor constraintEqualToConstant:1],

        [remotePane.topAnchor constraintEqualToAnchor:page.topAnchor],
        [remotePane.bottomAnchor constraintEqualToAnchor:page.bottomAnchor],
        [remotePane.leadingAnchor constraintEqualToAnchor:hostPane.trailingAnchor],
        [remotePane.trailingAnchor constraintEqualToAnchor:page.trailingAnchor],

        // Left Pane Contents
        [hlTitle.topAnchor constraintEqualToAnchor:hostPane.topAnchor constant:13],
        [hlTitle.leadingAnchor constraintEqualToAnchor:hostPane.leadingAnchor constant:16],

        [_hubHostPill.centerYAnchor constraintEqualToAnchor:hlTitle.centerYAnchor],
        [_hubHostPill.trailingAnchor constraintEqualToAnchor:hostPane.trailingAnchor constant:-16],
        [_hubHostPill.heightAnchor constraintEqualToConstant:22],
        [_hubHostPillLabel.leadingAnchor constraintEqualToAnchor:_hubHostPill.contentView.leadingAnchor constant:10],
        [_hubHostPillLabel.trailingAnchor constraintEqualToAnchor:_hubHostPill.contentView.trailingAnchor constant:-10],
        [_hubHostPillLabel.centerYAnchor constraintEqualToAnchor:_hubHostPill.contentView.centerYAnchor],

        [_hubHostSwitch.centerYAnchor constraintEqualToAnchor:hlTitle.centerYAnchor],
        [_hubHostSwitch.trailingAnchor constraintEqualToAnchor:_hubHostPill.leadingAnchor constant:-8],

        [hlPreview.topAnchor constraintEqualToAnchor:hlTitle.bottomAnchor constant:10],
        [hlPreview.leadingAnchor constraintEqualToAnchor:hostPane.leadingAnchor constant:16],
        [hlPreview.trailingAnchor constraintEqualToAnchor:hostPane.trailingAnchor constant:-16],
        [hlPreview.heightAnchor constraintEqualToConstant:92],

        [hlRidCard.topAnchor constraintEqualToAnchor:hlPreview.bottomAnchor constant:9],
        [hlRidCard.leadingAnchor constraintEqualToAnchor:hostPane.leadingAnchor constant:16],
        [hlRidCard.trailingAnchor constraintEqualToAnchor:hostPane.trailingAnchor constant:-16],

        [hlRidK.topAnchor constraintEqualToAnchor:rcv.topAnchor constant:8],
        [hlRidK.leadingAnchor constraintEqualToAnchor:rcv.leadingAnchor constant:12],
        [hlRidV.topAnchor constraintEqualToAnchor:hlRidK.bottomAnchor constant:2],
        [hlRidV.leadingAnchor constraintEqualToAnchor:rcv.leadingAnchor constant:12],
        [hlRidV.bottomAnchor constraintEqualToAnchor:rcv.bottomAnchor constant:-8],
        [hlRidCopy.centerYAnchor constraintEqualToAnchor:rcv.centerYAnchor],
        [hlRidCopy.trailingAnchor constraintEqualToAnchor:rcv.trailingAnchor constant:-10],
        [hlRidCopy.widthAnchor constraintEqualToConstant:58],
        [hlRidCopy.heightAnchor constraintEqualToConstant:26],

        [hlPinCard.topAnchor constraintEqualToAnchor:hlRidCard.bottomAnchor constant:9],
        [hlPinCard.leadingAnchor constraintEqualToAnchor:hostPane.leadingAnchor constant:16],
        [hlPinCard.trailingAnchor constraintEqualToAnchor:hostPane.trailingAnchor constant:-16],

        [hlPinK.topAnchor constraintEqualToAnchor:hpv.topAnchor constant:10],
        [hlPinK.leadingAnchor constraintEqualToAnchor:hpv.leadingAnchor constant:12],
        [hlPinNew.centerYAnchor constraintEqualToAnchor:hlPinK.centerYAnchor],
        [hlPinNew.trailingAnchor constraintEqualToAnchor:hpv.trailingAnchor constant:-12],
        [hlPinNew.widthAnchor constraintEqualToConstant:72],
        [hlPinNew.heightAnchor constraintEqualToConstant:24],
        [hlPinCopy.centerYAnchor constraintEqualToAnchor:hlPinK.centerYAnchor],
        [hlPinCopy.trailingAnchor constraintEqualToAnchor:hlPinNew.leadingAnchor constant:-6],
        [hlPinCopy.widthAnchor constraintEqualToConstant:56],
        [hlPinCopy.heightAnchor constraintEqualToConstant:24],

        [hlKeycapStack.topAnchor constraintEqualToAnchor:hlPinK.bottomAnchor constant:10],
        [hlKeycapStack.centerXAnchor constraintEqualToAnchor:hpv.centerXAnchor],
        [hlKeycapStack.bottomAnchor constraintEqualToAnchor:hpv.bottomAnchor constant:-11],

        [hlWaveCard.topAnchor constraintEqualToAnchor:hlPinCard.bottomAnchor constant:9],
        [hlWaveCard.leadingAnchor constraintEqualToAnchor:hostPane.leadingAnchor constant:16],
        [hlWaveCard.trailingAnchor constraintEqualToAnchor:hostPane.trailingAnchor constant:-16],

        [pipePill.topAnchor constraintEqualToAnchor:wcv.topAnchor constant:9],
        [pipePill.leadingAnchor constraintEqualToAnchor:wcv.leadingAnchor constant:10],
        [pipePill.trailingAnchor constraintEqualToAnchor:wcv.trailingAnchor constant:-10],
        [pipePill.heightAnchor constraintEqualToConstant:26],
        [pipePillLbl.leadingAnchor constraintEqualToAnchor:pipePill.contentView.leadingAnchor constant:10],
        [pipePillLbl.trailingAnchor constraintEqualToAnchor:pipePill.contentView.trailingAnchor constant:-10],
        [pipePillLbl.centerYAnchor constraintEqualToAnchor:pipePill.contentView.centerYAnchor],

        [_hubSparkView.topAnchor constraintEqualToAnchor:pipePill.bottomAnchor constant:6],
        [_hubSparkView.leadingAnchor constraintEqualToAnchor:wcv.leadingAnchor constant:10],
        [_hubSparkView.trailingAnchor constraintEqualToAnchor:wcv.trailingAnchor constant:-10],
        [_hubSparkView.heightAnchor constraintEqualToConstant:24],

        [_hubTelemetryLabel.topAnchor constraintEqualToAnchor:_hubSparkView.bottomAnchor constant:6],
        [_hubTelemetryLabel.leadingAnchor constraintEqualToAnchor:wcv.leadingAnchor constant:10],
        [_hubTelemetryLabel.trailingAnchor constraintLessThanOrEqualToAnchor:hlStudioBtn.leadingAnchor constant:-8],
        [_hubTelemetryLabel.bottomAnchor constraintEqualToAnchor:wcv.bottomAnchor constant:-9],

        [hlStudioBtn.centerYAnchor constraintEqualToAnchor:_hubTelemetryLabel.centerYAnchor],
        [hlStudioBtn.trailingAnchor constraintEqualToAnchor:wcv.trailingAnchor constant:-10],
        [hlStudioBtn.widthAnchor constraintEqualToConstant:72],
        [hlStudioBtn.heightAnchor constraintEqualToConstant:22],

        [pRow1.topAnchor constraintEqualToAnchor:hlWaveCard.bottomAnchor constant:9],
        [pRow1.leadingAnchor constraintEqualToAnchor:hostPane.leadingAnchor constant:16],
        [pRow1.trailingAnchor constraintEqualToAnchor:hostPane.trailingAnchor constant:-16],

        [pRow2.topAnchor constraintEqualToAnchor:pRow1.bottomAnchor constant:7],
        [pRow2.leadingAnchor constraintEqualToAnchor:hostPane.leadingAnchor constant:16],
        [pRow2.trailingAnchor constraintEqualToAnchor:hostPane.trailingAnchor constant:-16],

        // Right Pane Contents
        [hdr.topAnchor constraintEqualToAnchor:remotePane.topAnchor constant:15],
        [hdr.leadingAnchor constraintEqualToAnchor:remotePane.leadingAnchor constant:20],

        [_hubPeersPill.centerYAnchor constraintEqualToAnchor:hdr.centerYAnchor],
        [_hubPeersPill.leadingAnchor constraintEqualToAnchor:hdr.trailingAnchor constant:10],
        [_hubPeersPill.heightAnchor constraintEqualToConstant:22],
        [_hubPeersPillLabel.leadingAnchor constraintEqualToAnchor:_hubPeersPill.contentView.leadingAnchor constant:10],
        [_hubPeersPillLabel.trailingAnchor constraintEqualToAnchor:_hubPeersPill.contentView.trailingAnchor constant:-10],
        [_hubPeersPillLabel.centerYAnchor constraintEqualToAnchor:_hubPeersPill.contentView.centerYAnchor],

        [topScanBtn.centerYAnchor constraintEqualToAnchor:hdr.centerYAnchor],
        [topScanBtn.trailingAnchor constraintEqualToAnchor:remotePane.trailingAnchor constant:-20],
        [topScanBtn.widthAnchor constraintEqualToConstant:68],
        [topScanBtn.heightAnchor constraintEqualToConstant:28],

        [_searchField.centerYAnchor constraintEqualToAnchor:hdr.centerYAnchor],
        [_searchField.trailingAnchor constraintEqualToAnchor:topScanBtn.leadingAnchor constant:-8],
        [_searchField.widthAnchor constraintEqualToConstant:145],
        [_searchField.heightAnchor constraintEqualToConstant:28],

        [searchIcon.leadingAnchor constraintEqualToAnchor:_searchField.leadingAnchor constant:9],
        [searchIcon.centerYAnchor constraintEqualToAnchor:_searchField.centerYAnchor],
        [searchIcon.widthAnchor constraintEqualToConstant:13],
        [searchIcon.heightAnchor constraintEqualToConstant:13],

        [filterTrack.centerYAnchor constraintEqualToAnchor:hdr.centerYAnchor],
        [filterTrack.trailingAnchor constraintEqualToAnchor:_searchField.leadingAnchor constant:-8],
        [filterTrack.leadingAnchor constraintGreaterThanOrEqualToAnchor:_hubPeersPill.trailingAnchor constant:10],
        [filterTrack.heightAnchor constraintEqualToConstant:30],
        [filterStack.topAnchor constraintEqualToAnchor:ftv.topAnchor constant:3],
        [filterStack.bottomAnchor constraintEqualToAnchor:ftv.bottomAnchor constant:-3],
        [filterStack.leadingAnchor constraintEqualToAnchor:ftv.leadingAnchor constant:3],
        [filterStack.trailingAnchor constraintEqualToAnchor:ftv.trailingAnchor constant:-3],

        [_quickConnectBox.topAnchor constraintEqualToAnchor:hdr.bottomAnchor constant:12],
        [_quickConnectBox.leadingAnchor constraintEqualToAnchor:remotePane.leadingAnchor constant:20],
        [_quickConnectBox.trailingAnchor constraintEqualToAnchor:remotePane.trailingAnchor constant:-20],

        [_ipField.topAnchor constraintEqualToAnchor:qcv.topAnchor constant:9],
        [_ipField.bottomAnchor constraintEqualToAnchor:qcv.bottomAnchor constant:-9],
        [_ipField.leadingAnchor constraintEqualToAnchor:qcv.leadingAnchor constant:10],
        [_ipField.heightAnchor constraintEqualToConstant:30],

        [_portField.centerYAnchor constraintEqualToAnchor:_ipField.centerYAnchor],
        [_portField.leadingAnchor constraintEqualToAnchor:_ipField.trailingAnchor constant:7],
        [_portField.widthAnchor constraintEqualToConstant:62],
        [_portField.heightAnchor constraintEqualToConstant:30],

        [_pinField.centerYAnchor constraintEqualToAnchor:_ipField.centerYAnchor],
        [_pinField.leadingAnchor constraintEqualToAnchor:_portField.trailingAnchor constant:7],
        [_pinField.widthAnchor constraintEqualToConstant:88],
        [_pinField.heightAnchor constraintEqualToConstant:30],

        [_connectBtn.centerYAnchor constraintEqualToAnchor:_ipField.centerYAnchor],
        [_connectBtn.leadingAnchor constraintEqualToAnchor:_pinField.trailingAnchor constant:7],
        [_connectBtn.widthAnchor constraintEqualToConstant:84],
        [_connectBtn.heightAnchor constraintEqualToConstant:30],

        [_filesBtn.centerYAnchor constraintEqualToAnchor:_ipField.centerYAnchor],
        [_filesBtn.leadingAnchor constraintEqualToAnchor:_connectBtn.trailingAnchor constant:6],
        [_filesBtn.trailingAnchor constraintEqualToAnchor:qcv.trailingAnchor constant:-10],
        [_filesBtn.widthAnchor constraintEqualToConstant:68],
        [_filesBtn.heightAnchor constraintEqualToConstant:30],

        [_spinner.topAnchor constraintEqualToAnchor:_quickConnectBox.bottomAnchor constant:8],
        [_spinner.leadingAnchor constraintEqualToAnchor:remotePane.leadingAnchor constant:20],
        [_statusLabel.centerYAnchor constraintEqualToAnchor:_spinner.centerYAnchor],
        [_statusLabel.leadingAnchor constraintEqualToAnchor:_spinner.trailingAnchor constant:6],
        [_statusLabel.trailingAnchor constraintEqualToAnchor:remotePane.trailingAnchor constant:-20],

        [scroll.topAnchor constraintEqualToAnchor:_statusLabel.bottomAnchor constant:10],
        [scroll.leadingAnchor constraintEqualToAnchor:remotePane.leadingAnchor constant:20],
        [scroll.trailingAnchor constraintEqualToAnchor:remotePane.trailingAnchor constant:-20],
        [scroll.bottomAnchor constraintEqualToAnchor:remotePane.bottomAnchor constant:-14],

        [docView.topAnchor constraintEqualToAnchor:scroll.contentView.topAnchor],
        [docView.leadingAnchor constraintEqualToAnchor:scroll.contentView.leadingAnchor],
        [docView.widthAnchor constraintEqualToAnchor:scroll.contentView.widthAnchor],
        [_deviceCardsStack.topAnchor constraintEqualToAnchor:docView.topAnchor],
        [_deviceCardsStack.leadingAnchor constraintEqualToAnchor:docView.leadingAnchor],
        [_deviceCardsStack.trailingAnchor constraintEqualToAnchor:docView.trailingAnchor],
        [_deviceCardsStack.bottomAnchor constraintEqualToAnchor:docView.bottomAnchor]
    ]];

    [self rebuildDeviceCardsForce:YES];
    return page;
}

- (NSString*)osAssetKeyForOS:(const std::string&)rawOS {
    NSString* lo = safeNSString(rawOS).lowercaseString;
    if ([lo containsString:@"win"]) return @"windows";
    if ([lo containsString:@"mac"] || [lo containsString:@"darwin"]) return @"macos";
    if ([lo containsString:@"linux"]) return @"linux";
    return @"generic";
}

- (NSString*)formatOSDisplayName:(const std::string&)rawOS {
    NSString* lo = safeNSString(rawOS).lowercaseString;
    if ([lo containsString:@"win"]) return @"Windows";
    if ([lo containsString:@"mac"] || [lo containsString:@"darwin"]) return @"macOS";
    if ([lo containsString:@"linux"]) return @"Linux";
    return rawOS.empty() ? @"Desktop" : safeNSString(rawOS);
}

- (NSImage*)loadDeviceAsset:(NSString*)name {
    NSString* p = [[NSBundle mainBundle] pathForResource:name ofType:@"png" inDirectory:@"devices"];
    if (!p) p = [[NSBundle mainBundle] pathForResource:name ofType:@"png"];
    if (!p) {
        NSString* cand = [NSString stringWithFormat:@"assets/devices/%@.png", name];
        if ([[NSFileManager defaultManager] fileExistsAtPath:cand]) p = cand;
    }
    return p ? [[NSImage alloc] initWithContentsOfFile:p] : nil;
}

- (NSString*)deviceKeyForDisplay:(const NDDisplayDevice&)d {
    return safeNSString(d.host_id.empty() ? d.ip : d.host_id);
}

- (void)rebuildDeviceCards {
    [self rebuildDeviceCardsForce:YES];
}

- (void)rebuildDeviceCardsForce:(BOOL)force {
    std::vector<novadesk::DiscoveredHost> live = [self deduplicatedLiveHosts];
    _savedDevices = novadesk::list_saved_devices();

    std::vector<NDDisplayDevice> merged;
    std::vector<bool> liveMatched(live.size(), false);

    // 1. Merge SavedDevices first + attach live state (preserving explicit "remote" route_mode)
    for (size_t i = 0; i < _savedDevices.size(); ++i) {
        auto d = _savedDevices[i];
        NDDisplayDevice item;
        item.host_id = d.host_id;
        item.remote_id = novadesk::format_remote_id(d.host_id.empty() ? d.ip : d.host_id);
        item.hostname = d.hostname;
        item.os_name = d.os_name;
        item.ip = d.ip;
        item.mac_address = d.mac_address;
        item.encoder = d.encoder;
        item.route_mode = d.route_mode.empty() ? "lan" : d.route_mode;
        item.token = d.token;
        item.port = d.port ? d.port : 47989;
        item.width = d.width;
        item.height = d.height;
        item.paired = true;
        item.online = false;

        for (size_t j = 0; j < live.size(); ++j) {
            const auto& h = live[j];
            if ((!h.host_id.empty() && h.host_id == d.host_id) || h.ip == d.ip) {
                liveMatched[j] = true;
                item.online = true;
                item.ip = h.ip;
                item.port = h.tcp_port;
                item.hostname = h.hostname.empty() ? item.hostname : h.hostname;
                item.os_name = h.os_name.empty() ? item.os_name : h.os_name;
                item.encoder = h.encoder.empty() ? item.encoder : h.encoder;
                if (!h.mac_address.empty()) item.mac_address = h.mac_address;
                item.width = h.width ? h.width : item.width;
                item.height = h.height ? h.height : item.height;
                item.rtt_ms = h.rtt_ms;
                item.rtt_history = h.rtt_history;
                if (h.ip != d.ip || h.tcp_port != d.port ||
                    (!h.mac_address.empty() && h.mac_address != d.mac_address) ||
                    (!h.encoder.empty() && h.encoder != d.encoder)) {
                    d.ip = item.ip;
                    d.port = item.port;
                    d.mac_address = item.mac_address;
                    d.encoder = item.encoder;
                    d.width = item.width;
                    d.height = item.height;
                    novadesk::upsert_saved_device(d);
                    _savedDevices[i] = d;
                }
                break;
            }
        }
        merged.push_back(std::move(item));
    }

    // 2. Append remaining discovered LAN hosts not yet paired (skipping unmatched self-beacons)
    auto localIps = novadesk::get_local_lan_ips();
    for (size_t j = 0; j < live.size(); ++j) {
        if (liveMatched[j]) continue;
        const auto& h = live[j];
        if ([self isSelfHost:h localIps:localIps]) continue;
        NDDisplayDevice item;
        item.host_id = h.host_id.empty() ? h.ip : h.host_id;
        item.remote_id = novadesk::format_remote_id(item.host_id);
        item.hostname = h.hostname;
        item.os_name = h.os_name;
        item.ip = h.ip;
        item.mac_address = h.mac_address;
        item.encoder = h.encoder;
        item.route_mode = "lan";
        item.port = h.tcp_port;
        item.width = h.width;
        item.height = h.height;
        item.online = true;
        item.paired = false;
        item.rtt_ms = h.rtt_ms;
        item.rtt_history = h.rtt_history;
        merged.push_back(std::move(item));
    }

    // 3. Apply Filter + Search
    std::string q = (_searchField && _searchField.stringValue.length > 0)
        ? _searchField.stringValue.lowercaseString.UTF8String
        : "";
    std::vector<NDDisplayDevice> filtered;
    for (const auto& it : merged) {
        if (_deviceFilter == 1 && !it.online) continue;
        if (_deviceFilter == 2 && (!it.online || it.route_mode == "remote")) continue;
        if (_deviceFilter == 3 && it.route_mode != "remote") continue;
        if (!q.empty()) {
            NSString* hay = [[NSString stringWithFormat:@"%@ %@ %@ %@ %@",
                              safeNSString(it.hostname), safeNSString(it.remote_id),
                              safeNSString(it.ip), safeNSString(it.os_name),
                              safeNSString(it.encoder)] lowercaseString];
            if ([hay rangeOfString:safeNSString(q)].location == NSNotFound) continue;
        }
        filtered.push_back(it);
    }
    _displayDevices = filtered;

    // 4. Compute structural signature to update RTT + sparklines in place without flicker
    NSMutableString* sig = [NSMutableString stringWithFormat:@"%ld|%s|", (long)_deviceFilter, q.c_str()];
    for (const auto& it : _displayDevices) {
        std::string tp = novadesk::has_device_thumbnail(it.host_id)
            ? novadesk::device_thumbnail_path(it.host_id)
            : ((!it.ip.empty() && novadesk::has_device_thumbnail(it.ip))
               ? novadesk::device_thumbnail_path(it.ip)
               : std::string{});
        long long tm = 0;
        if (!tp.empty()) {
            std::error_code ec;
            auto ft = std::filesystem::last_write_time(tp, ec);
            if (!ec) tm = static_cast<long long>(ft.time_since_epoch().count());
        }
        [sig appendFormat:@"%@;%@;%@;%@;%@;%u;%u;%@;%d;%d;%lld|",
            safeNSString(it.host_id), safeNSString(it.hostname), safeNSString(it.ip),
            safeNSString(it.route_mode), safeNSString(it.encoder), it.width, it.height,
            safeNSString(it.mac_address), it.online ? 1 : 0, it.paired ? 1 : 0, tm];
    }

    if (!force && _lastCardsSig && [sig isEqualToString:_lastCardsSig]) {
        for (const auto& it : _displayDevices) {
            NSString* key = [self deviceKeyForDisplay:it];
            NDMiniSparklineView* sp = _sparkMap[key];
            if (sp) {
                NSMutableArray<NSNumber*>* arr = [NSMutableArray arrayWithCapacity:it.rtt_history.size()];
                for (double v : it.rtt_history) [arr addObject:@(v)];
                sp.samples = arr;
            }
            NSTextField* rl = _rttMap[key];
            if (rl && it.online) {
                rl.stringValue = (it.rtt_ms > 0.05)
                    ? [NSString stringWithFormat:(it.rtt_ms < 10.0 ? @"%.1f ms" : @"%.0f ms"), it.rtt_ms]
                    : @"LAN";
            }
        }
        return;
    }
    _lastCardsSig = [sig copy];

    [_sparkMap removeAllObjects];
    [_rttMap removeAllObjects];
    for (NSView* v in [_deviceCardsStack.arrangedSubviews copy]) {
        [_deviceCardsStack removeArrangedSubview:v];
        [v removeFromSuperview];
    }

    if (_displayDevices.empty()) {
        NSBox* emptyCard = [self makeCardBox];
        NSView* ev = emptyCard.contentView;
        NSTextField* empty = [NSTextField labelWithString:
            merged.empty()
                ? @"Scanning LAN for RaguDesk hosts (UDP 47988)... Click '+ Quick Connect' or start Host on another computer."
                : @"No devices match the current filter or search."];
        empty.textColor = kTextMuted();
        empty.font = [NSFont systemFontOfSize:12.5];
        empty.lineBreakMode = NSLineBreakByWordWrapping;
        empty.maximumNumberOfLines = 2;
        empty.translatesAutoresizingMaskIntoConstraints = NO;
        [ev addSubview:empty];
        [NSLayoutConstraint activateConstraints:@[
            [empty.topAnchor constraintEqualToAnchor:ev.topAnchor constant:24],
            [empty.leadingAnchor constraintEqualToAnchor:ev.leadingAnchor constant:20],
            [empty.trailingAnchor constraintEqualToAnchor:ev.trailingAnchor constant:-20],
            [empty.bottomAnchor constraintEqualToAnchor:ev.bottomAnchor constant:-24]
        ]];
        [_deviceCardsStack addArrangedSubview:emptyCard];
        return;
    }

    for (size_t i = 0; i < _displayDevices.size(); i += 2) {
        NSStackView* row = [[NSStackView alloc] init];
        row.orientation = NSUserInterfaceLayoutOrientationHorizontal;
        row.distribution = NSStackViewDistributionFillEqually;
        row.alignment = NSLayoutAttributeTop;
        row.spacing = 14;
        row.translatesAutoresizingMaskIntoConstraints = NO;

        for (size_t col = 0; col < 2; ++col) {
            size_t idx = i + col;
            if (idx >= _displayDevices.size()) {
                NSView* spacer = [[NSView alloc] init];
                spacer.translatesAutoresizingMaskIntoConstraints = NO;
                [spacer.heightAnchor constraintEqualToConstant:1].active = YES;
                [row addArrangedSubview:spacer];
                continue;
            }
            const auto& d = _displayDevices[idx];
            NSString* key = [self deviceKeyForDisplay:d];
            BOOL isRemote = (d.route_mode == "remote");

            NSBox* card = [self makeCardBoxWithBg:kBgSurface()
                                           radius:13.0
                                      borderColor:(d.online && d.paired
                                                   ? [kCoralGlowBdr() colorWithAlphaComponent:0.32]
                                                   : kBorderHair(0.08))];
            if (!d.ip.empty()) {
                card.toolTip = [NSString stringWithFormat:@"%@ · %@:%u",
                                safeNSString(d.remote_id), safeNSString(d.ip), d.port];
            }
            NSView* cv = card.contentView;

            // 1. Thumbnail Preview Banner + Neo-Tactile Fallback & OS Badge Icon
            NSString* osKey = [self osAssetKeyForOS:d.os_name];
            NDDevicePreviewView* preview = [[NDDevicePreviewView alloc] initWithFrame:NSZeroRect];
            preview.osName = [self formatOSDisplayName:d.os_name];
            preview.osIconImage = [self loadDeviceAsset:[NSString stringWithFormat:@"os-%@", osKey]];
            preview.online = d.online;
            preview.isRemoteRoute = isRemote;
            if (novadesk::has_device_thumbnail(d.host_id)) {
                preview.thumbnailImage = [[NSImage alloc] initWithContentsOfFile:
                    safeNSString(novadesk::device_thumbnail_path(d.host_id))];
            } else if (!d.ip.empty() && novadesk::has_device_thumbnail(d.ip)) {
                preview.thumbnailImage = [[NSImage alloc] initWithContentsOfFile:
                    safeNSString(novadesk::device_thumbnail_path(d.ip))];
            } else {
                NSString* artName = d.online
                    ? [NSString stringWithFormat:@"preview-%@", ([osKey isEqualToString:@"generic"] ? @"linux" : osKey)]
                    : @"preview-offline";
                preview.fallbackPreviewImage = [self loadDeviceAsset:artName];
            }
            preview.translatesAutoresizingMaskIntoConstraints = NO;

            // 2. Hostname + Live Sparkline + RTT
            NSTextField* name = [NSTextField labelWithString:safeNSString(d.hostname.empty() ? d.ip : d.hostname)];
            name.font = [NSFont systemFontOfSize:14.5 weight:NSFontWeightBold];
            name.textColor = d.online ? kTextPrimary() : kTextSec();
            name.lineBreakMode = NSLineBreakByTruncatingTail;
            name.translatesAutoresizingMaskIntoConstraints = NO;
            [name setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow
                                           forOrientation:NSLayoutConstraintOrientationHorizontal];

            NDMiniSparklineView* spark = nil;
            NSTextField* rttLbl = nil;
            if (d.online) {
                spark = [[NDMiniSparklineView alloc] initWithFrame:NSZeroRect];
                spark.strokeColor = isRemote ? kCyan() : kEmerald();
                NSMutableArray<NSNumber*>* arr = [NSMutableArray arrayWithCapacity:d.rtt_history.size()];
                for (double v : d.rtt_history) [arr addObject:@(v)];
                spark.samples = arr;
                spark.translatesAutoresizingMaskIntoConstraints = NO;
                _sparkMap[key] = spark;

                NSString* rTxt = (d.rtt_ms > 0.05)
                    ? [NSString stringWithFormat:(d.rtt_ms < 10.0 ? @"%.1f ms" : @"%.0f ms"), d.rtt_ms]
                    : @"LAN";
                rttLbl = [NSTextField labelWithString:rTxt];
                rttLbl.font = [NSFont monospacedDigitSystemFontOfSize:11.5 weight:NSFontWeightSemibold];
                rttLbl.textColor = isRemote ? kCyanText() : kEmerald();
                rttLbl.translatesAutoresizingMaskIntoConstraints = NO;
                [rttLbl setContentCompressionResistancePriority:NSLayoutPriorityRequired
                                                 forOrientation:NSLayoutConstraintOrientationHorizontal];
                _rttMap[key] = rttLbl;
            }

            // 3. Concise Capabilities Subtitle (IP shown in card tooltip so metadata never clips mid-octet)
            NSString* caps = d.online
                ? [NSString stringWithFormat:@"%@%@%@",
                    d.encoder.empty() ? @"Hardware" : safeNSString(d.encoder),
                    (d.width > 0 && d.height > 0) ? [NSString stringWithFormat:@" · %ux%u", d.width, d.height] : @"",
                    d.paired ? @"" : @" · Unpaired"]
                : (!d.mac_address.empty() ? @"Offline · Wake-on-LAN Ready" : @"Offline · Last seen via LAN");
            NSTextField* sub = [NSTextField labelWithString:caps];
            sub.font = [NSFont systemFontOfSize:11.5 weight:NSFontWeightRegular];
            sub.textColor = kTextSec();
            sub.lineBreakMode = NSLineBreakByTruncatingTail;
            sub.translatesAutoresizingMaskIntoConstraints = NO;
            [sub setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow
                                          forOrientation:NSLayoutConstraintOrientationHorizontal];

            // 4. Footer: Remote ID + Actions
            NSTextField* idLbl = [NSTextField labelWithString:safeNSString(d.remote_id)];
            idLbl.font = [NSFont monospacedSystemFontOfSize:11 weight:NSFontWeightRegular];
            idLbl.textColor = kTextMuted();
            idLbl.lineBreakMode = NSLineBreakByTruncatingTail;
            idLbl.translatesAutoresizingMaskIntoConstraints = NO;
            [idLbl setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow
                                            forOrientation:NSLayoutConstraintOrientationHorizontal];

            [cv addSubview:preview];
            [cv addSubview:name];
            if (spark) [cv addSubview:spark];
            if (rttLbl) [cv addSubview:rttLbl];
            [cv addSubview:sub];
            [cv addSubview:idLbl];

            NSMutableArray<NSLayoutConstraint*>* cons = [NSMutableArray arrayWithArray:@[
                [preview.topAnchor constraintEqualToAnchor:cv.topAnchor constant:10],
                [preview.leadingAnchor constraintEqualToAnchor:cv.leadingAnchor constant:10],
                [preview.trailingAnchor constraintEqualToAnchor:cv.trailingAnchor constant:-10],
                [preview.heightAnchor constraintEqualToConstant:114],

                [name.topAnchor constraintEqualToAnchor:preview.bottomAnchor constant:10],
                [name.leadingAnchor constraintEqualToAnchor:cv.leadingAnchor constant:12],

                [sub.topAnchor constraintEqualToAnchor:name.bottomAnchor constant:3],
                [sub.leadingAnchor constraintEqualToAnchor:cv.leadingAnchor constant:12],
                [sub.trailingAnchor constraintLessThanOrEqualToAnchor:cv.trailingAnchor constant:-12]
            ]];

            if (spark && rttLbl) {
                [cons addObjectsFromArray:@[
                    [rttLbl.centerYAnchor constraintEqualToAnchor:name.centerYAnchor],
                    [rttLbl.trailingAnchor constraintEqualToAnchor:cv.trailingAnchor constant:-12],
                    [spark.centerYAnchor constraintEqualToAnchor:name.centerYAnchor],
                    [spark.trailingAnchor constraintEqualToAnchor:rttLbl.leadingAnchor constant:-6],
                    [spark.widthAnchor constraintEqualToConstant:44],
                    [spark.heightAnchor constraintEqualToConstant:15],
                    [name.trailingAnchor constraintLessThanOrEqualToAnchor:spark.leadingAnchor constant:-8]
                ]];
            } else {
                [cons addObject:[name.trailingAnchor constraintLessThanOrEqualToAnchor:cv.trailingAnchor constant:-12]];
            }

            if (d.online) {
                NDPillButton* connBtn = [NDPillButton buttonWithTitle:(d.paired ? @"Connect" : @"Pair")
                                                               symbol:nil
                                                                style:NDButtonStylePrimaryCoral
                                                               target:self
                                                               action:@selector(gridConnectClicked:)];
                connBtn.tag = static_cast<NSInteger>(idx);
                connBtn.font = [NSFont systemFontOfSize:11.5 weight:NSFontWeightSemibold];
                connBtn.translatesAutoresizingMaskIntoConstraints = NO;

                NDPillButton* filesBtn = [NDPillButton buttonWithTitle:@"Files"
                                                                symbol:nil
                                                                 style:NDButtonStyleWarmSubtle
                                                                target:self
                                                                action:@selector(gridFilesClicked:)];
                filesBtn.tag = static_cast<NSInteger>(idx);
                filesBtn.font = [NSFont systemFontOfSize:11.5 weight:NSFontWeightSemibold];
                filesBtn.translatesAutoresizingMaskIntoConstraints = NO;

                [cv addSubview:connBtn];
                [cv addSubview:filesBtn];

                [cons addObjectsFromArray:@[
                    [filesBtn.topAnchor constraintEqualToAnchor:sub.bottomAnchor constant:10],
                    [filesBtn.trailingAnchor constraintEqualToAnchor:cv.trailingAnchor constant:-12],
                    [filesBtn.widthAnchor constraintEqualToConstant:58],
                    [filesBtn.heightAnchor constraintEqualToConstant:26],
                    [filesBtn.bottomAnchor constraintEqualToAnchor:cv.bottomAnchor constant:-11],

                    [connBtn.centerYAnchor constraintEqualToAnchor:filesBtn.centerYAnchor],
                    [connBtn.trailingAnchor constraintEqualToAnchor:filesBtn.leadingAnchor constant:-6],
                    [connBtn.widthAnchor constraintEqualToConstant:78],
                    [connBtn.heightAnchor constraintEqualToConstant:26],

                    [idLbl.centerYAnchor constraintEqualToAnchor:filesBtn.centerYAnchor],
                    [idLbl.leadingAnchor constraintEqualToAnchor:cv.leadingAnchor constant:12],
                    [idLbl.trailingAnchor constraintLessThanOrEqualToAnchor:connBtn.leadingAnchor constant:-6]
                ]];
            } else {
                NDPillButton* wakeBtn = [NDPillButton buttonWithTitle:@"Wake PC"
                                                               symbol:nil
                                                                style:NDButtonStyleSecondaryDark
                                                               target:self
                                                               action:@selector(gridWakeClicked:)];
                wakeBtn.tag = static_cast<NSInteger>(idx);
                wakeBtn.font = [NSFont systemFontOfSize:11.5 weight:NSFontWeightSemibold];
                wakeBtn.enabled = !d.mac_address.empty();
                wakeBtn.toolTip = d.mac_address.empty()
                    ? @"MAC address unavailable yet — connect once while online"
                    : [NSString stringWithFormat:@"Send Wake-on-LAN magic packet to %@", safeNSString(d.mac_address)];
                wakeBtn.translatesAutoresizingMaskIntoConstraints = NO;

                NDPillButton* rmBtn = [NDPillButton buttonWithTitle:@"×"
                                                             symbol:nil
                                                              style:NDButtonStyleSecondaryDark
                                                             target:self
                                                             action:@selector(gridUnpairClicked:)];
                rmBtn.tag = static_cast<NSInteger>(idx);
                rmBtn.toolTip = @"Remove saved device";
                rmBtn.translatesAutoresizingMaskIntoConstraints = NO;

                [cv addSubview:wakeBtn];
                [cv addSubview:rmBtn];

                [cons addObjectsFromArray:@[
                    [rmBtn.topAnchor constraintEqualToAnchor:sub.bottomAnchor constant:10],
                    [rmBtn.trailingAnchor constraintEqualToAnchor:cv.trailingAnchor constant:-12],
                    [rmBtn.widthAnchor constraintEqualToConstant:26],
                    [rmBtn.heightAnchor constraintEqualToConstant:26],
                    [rmBtn.bottomAnchor constraintEqualToAnchor:cv.bottomAnchor constant:-11],

                    [wakeBtn.centerYAnchor constraintEqualToAnchor:rmBtn.centerYAnchor],
                    [wakeBtn.trailingAnchor constraintEqualToAnchor:rmBtn.leadingAnchor constant:-6],
                    [wakeBtn.widthAnchor constraintEqualToConstant:80],
                    [wakeBtn.heightAnchor constraintEqualToConstant:26],

                    [idLbl.centerYAnchor constraintEqualToAnchor:rmBtn.centerYAnchor],
                    [idLbl.leadingAnchor constraintEqualToAnchor:cv.leadingAnchor constant:12],
                    [idLbl.trailingAnchor constraintLessThanOrEqualToAnchor:wakeBtn.leadingAnchor constant:-6]
                ]];
            }

            [NSLayoutConstraint activateConstraints:cons];
            [row addArrangedSubview:card];
        }

        [_deviceCardsStack addArrangedSubview:row];
    }
}

// ============================================================================
// Page 2: Remote Relay (Phase 2 P2P / TURN Preview)
// ============================================================================
- (NSView*)buildRemoteRelayPage {
    NSView* page = [[NSView alloc] init];

    NSTextField* hdr = [NSTextField labelWithString:@"Remote Relay"];
    hdr.font = [NSFont systemFontOfSize:22 weight:NSFontWeightBold];
    hdr.textColor = kTextPrimary();
    hdr.translatesAutoresizingMaskIntoConstraints = NO;
    [page addSubview:hdr];

    NSBox* pill = [self makeCardBoxWithBg:kCyanBg() radius:12.0 borderColor:kCyanBdr()];
    [page addSubview:pill];
    NSTextField* pillLbl = [NSTextField labelWithString:@"Phase 2 Preview"];
    pillLbl.font = [NSFont systemFontOfSize:11 weight:NSFontWeightSemibold];
    pillLbl.textColor = kCyanText();
    pillLbl.translatesAutoresizingMaskIntoConstraints = NO;
    [pill.contentView addSubview:pillLbl];

    NSTextField* sub = [NSTextField labelWithString:@"P2P UDP hole punching & end-to-end encrypted relay (Direct LAN UDP active now)"];
    sub.font = [NSFont systemFontOfSize:11.5];
    sub.textColor = kTextMuted();
    sub.lineBreakMode = NSLineBreakByTruncatingTail;
    sub.translatesAutoresizingMaskIntoConstraints = NO;
    [sub setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow
                                  forOrientation:NSLayoutConstraintOrientationHorizontal];
    [page addSubview:sub];

    // Card 1: Your Remote Identity
    NSBox* idBox = [self makeCardBox];
    [page addSubview:idBox];
    NSView* icv = idBox.contentView;

    NSTextField* idKicker = [self makeSectionKicker:@"YOUR REMOTE ID"];
    NSTextField* idVal = [NSTextField labelWithString:safeNSString(_remoteIdStr)];
    idVal.font = [NSFont monospacedSystemFontOfSize:20 weight:NSFontWeightHeavy];
    idVal.textColor = kTextPrimary();
    idVal.lineBreakMode = NSLineBreakByTruncatingTail;
    idVal.translatesAutoresizingMaskIntoConstraints = NO;
    [idVal setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow
                                    forOrientation:NSLayoutConstraintOrientationHorizontal];

    std::string macStr = novadesk::get_local_primary_mac();
    NSTextField* idDesc = [NSTextField labelWithString:[NSString stringWithFormat:
        @"X25519 Fingerprint · Wake-on-LAN MAC: %@ · Direct UDP Port 47989",
        macStr.empty() ? @"Unavailable" : safeNSString(macStr)]];
    idDesc.font = [NSFont monospacedSystemFontOfSize:11 weight:NSFontWeightRegular];
    idDesc.textColor = kTextMono();
    idDesc.lineBreakMode = NSLineBreakByTruncatingTail;
    idDesc.translatesAutoresizingMaskIntoConstraints = NO;
    [idDesc setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow
                                     forOrientation:NSLayoutConstraintOrientationHorizontal];

    NDPillButton* copyBtn = [NDPillButton buttonWithTitle:@"Copy ID"
                                                   symbol:@"doc.on.doc"
                                                    style:NDButtonStyleSecondaryDark
                                                   target:self
                                                   action:@selector(copyRemoteIdClicked:)];
    copyBtn.translatesAutoresizingMaskIntoConstraints = NO;

    [icv addSubview:idKicker];
    [icv addSubview:idVal];
    [icv addSubview:idDesc];
    [icv addSubview:copyBtn];

    // Card 2: Relay Coordinator Endpoint
    NSBox* relayBox = [self makeCardBox];
    [page addSubview:relayBox];
    NSView* rcv = relayBox.contentView;

    NSTextField* rKicker = [self makeSectionKicker:@"SIGNALING & RELAY COORDINATOR"];
    _relayServerField = [self makeDarkTextFieldWithPlaceholder:@"relay.ragudesk.net:47998 (or self-hosted IP:port)"
                                                          font:[NSFont monospacedSystemFontOfSize:12 weight:NSFontWeightMedium]];
    NSString* savedEndpoint = [[NSUserDefaults standardUserDefaults] stringForKey:@"pref_relay_endpoint"];
    if (savedEndpoint.length > 0) _relayServerField.stringValue = savedEndpoint;
    _relayServerField.delegate = self;

    _relayStatusLabel = [NSTextField labelWithString:
        @"LAN Discovery, Direct UDP & STUN WAN P2P / Zero-Knowledge Relay are active."];
    _relayStatusLabel.font = [NSFont systemFontOfSize:11.5];
    _relayStatusLabel.textColor = kTextSec();
    _relayStatusLabel.lineBreakMode = NSLineBreakByWordWrapping;
    _relayStatusLabel.maximumNumberOfLines = 2;
    _relayStatusLabel.translatesAutoresizingMaskIntoConstraints = NO;

    [rcv addSubview:rKicker];
    [rcv addSubview:_relayServerField];
    [rcv addSubview:_relayStatusLabel];

    [NSLayoutConstraint activateConstraints:@[
        [hdr.topAnchor constraintEqualToAnchor:page.topAnchor constant:24],
        [hdr.leadingAnchor constraintEqualToAnchor:page.leadingAnchor constant:24],

        [pill.centerYAnchor constraintEqualToAnchor:hdr.centerYAnchor],
        [pill.leadingAnchor constraintEqualToAnchor:hdr.trailingAnchor constant:12],
        [pill.heightAnchor constraintEqualToConstant:24],
        [pillLbl.topAnchor constraintEqualToAnchor:pill.contentView.topAnchor constant:4],
        [pillLbl.bottomAnchor constraintEqualToAnchor:pill.contentView.bottomAnchor constant:-4],
        [pillLbl.leadingAnchor constraintEqualToAnchor:pill.contentView.leadingAnchor constant:10],
        [pillLbl.trailingAnchor constraintEqualToAnchor:pill.contentView.trailingAnchor constant:-10],

        [sub.topAnchor constraintEqualToAnchor:hdr.bottomAnchor constant:4],
        [sub.leadingAnchor constraintEqualToAnchor:page.leadingAnchor constant:24],
        [sub.trailingAnchor constraintLessThanOrEqualToAnchor:page.trailingAnchor constant:-24],

        [idBox.topAnchor constraintEqualToAnchor:sub.bottomAnchor constant:18],
        [idBox.leadingAnchor constraintEqualToAnchor:page.leadingAnchor constant:24],
        [idBox.trailingAnchor constraintEqualToAnchor:page.trailingAnchor constant:-24],

        [idKicker.topAnchor constraintEqualToAnchor:icv.topAnchor constant:16],
        [idKicker.leadingAnchor constraintEqualToAnchor:icv.leadingAnchor constant:18],

        [idVal.topAnchor constraintEqualToAnchor:idKicker.bottomAnchor constant:8],
        [idVal.leadingAnchor constraintEqualToAnchor:icv.leadingAnchor constant:18],
        [idVal.trailingAnchor constraintLessThanOrEqualToAnchor:copyBtn.leadingAnchor constant:-12],

        [copyBtn.centerYAnchor constraintEqualToAnchor:idVal.centerYAnchor],
        [copyBtn.trailingAnchor constraintEqualToAnchor:icv.trailingAnchor constant:-18],
        [copyBtn.widthAnchor constraintEqualToConstant:96],
        [copyBtn.heightAnchor constraintEqualToConstant:30],

        [idDesc.topAnchor constraintEqualToAnchor:idVal.bottomAnchor constant:8],
        [idDesc.leadingAnchor constraintEqualToAnchor:icv.leadingAnchor constant:18],
        [idDesc.trailingAnchor constraintLessThanOrEqualToAnchor:icv.trailingAnchor constant:-18],
        [idDesc.bottomAnchor constraintEqualToAnchor:icv.bottomAnchor constant:-16],

        [relayBox.topAnchor constraintEqualToAnchor:idBox.bottomAnchor constant:14],
        [relayBox.leadingAnchor constraintEqualToAnchor:page.leadingAnchor constant:24],
        [relayBox.trailingAnchor constraintEqualToAnchor:page.trailingAnchor constant:-24],

        [rKicker.topAnchor constraintEqualToAnchor:rcv.topAnchor constant:16],
        [rKicker.leadingAnchor constraintEqualToAnchor:rcv.leadingAnchor constant:18],

        [_relayServerField.topAnchor constraintEqualToAnchor:rKicker.bottomAnchor constant:10],
        [_relayServerField.leadingAnchor constraintEqualToAnchor:rcv.leadingAnchor constant:18],
        [_relayServerField.trailingAnchor constraintEqualToAnchor:rcv.trailingAnchor constant:-18],
        [_relayServerField.heightAnchor constraintEqualToConstant:32],

        [_relayStatusLabel.topAnchor constraintEqualToAnchor:_relayServerField.bottomAnchor constant:10],
        [_relayStatusLabel.leadingAnchor constraintEqualToAnchor:rcv.leadingAnchor constant:18],
        [_relayStatusLabel.trailingAnchor constraintEqualToAnchor:rcv.trailingAnchor constant:-18],
        [_relayStatusLabel.bottomAnchor constraintEqualToAnchor:rcv.bottomAnchor constant:-16]
    ]];

    return page;
}

// ============================================================================
// Page 1: Share This Mac (Host — matches Linux Host Hero Card + Keycaps)
// ============================================================================
- (NSView*)buildHostPage {
    NSView* page = [[NSView alloc] init];

    NSTextField* hdr = [NSTextField labelWithString:@"Mac Host"];
    hdr.font = [NSFont systemFontOfSize:22 weight:NSFontWeightBold];
    hdr.textColor = kTextPrimary();
    hdr.translatesAutoresizingMaskIntoConstraints = NO;
    [page addSubview:hdr];

    _hostStatusPill = [self makeCardBoxWithBg:kBgPillVer() radius:12.0 borderColor:kBorderHair(0.10)];
    [page addSubview:_hostStatusPill];
    _hostStatusPillLabel = [NSTextField labelWithString:@"● Offline"];
    _hostStatusPillLabel.font = [NSFont systemFontOfSize:11 weight:NSFontWeightSemibold];
    _hostStatusPillLabel.textColor = kTextSec();
    _hostStatusPillLabel.translatesAutoresizingMaskIntoConstraints = NO;
    [_hostStatusPill.contentView addSubview:_hostStatusPillLabel];

    auto ips = novadesk::get_local_lan_ips();
    NSString* lanIp = ips.empty() ? @"127.0.0.1" : safeNSString(ips[0]);
    NSString* subStr = [NSString stringWithFormat:@"%@  ·  %@",
                        safeNSString(_remoteIdStr), lanIp];

    _hostSubLabel = [NSTextField labelWithString:subStr];
    _hostSubLabel.font = [NSFont monospacedSystemFontOfSize:11 weight:NSFontWeightRegular];
    _hostSubLabel.textColor = kTextMono();
    _hostSubLabel.lineBreakMode = NSLineBreakByTruncatingTail;
    _hostSubLabel.translatesAutoresizingMaskIntoConstraints = NO;
    [_hostSubLabel setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow
                                            forOrientation:NSLayoutConstraintOrientationHorizontal];
    [page addSubview:_hostSubLabel];

    _hostToggleBtn = [NDPillButton buttonWithTitle:@"Start Mac Host"
                                            symbol:@"play.fill"
                                             style:NDButtonStylePrimaryCoral
                                            target:self
                                            action:@selector(toggleHostClicked:)];
    _hostToggleBtn.translatesAutoresizingMaskIntoConstraints = NO;
    [page addSubview:_hostToggleBtn];

    // 0. 4-Stage Visual Pipeline Flow Card
    auto makePipeStage = ^NSBox*(NSString* kTxt, NSString* vTxt, NSColor* bg, NSColor* bdr, NSColor* vCol) {
        NSBox* stg = [self makeCardBoxWithBg:bg radius:10.0 borderColor:bdr];
        NSView* sv = stg.contentView;
        NSTextField* kl = [self makeSectionKicker:kTxt];
        NSTextField* vl = [NSTextField labelWithString:vTxt];
        vl.font = [NSFont monospacedSystemFontOfSize:11.5 weight:NSFontWeightSemibold];
        vl.textColor = vCol;
        vl.lineBreakMode = NSLineBreakByTruncatingTail;
        vl.translatesAutoresizingMaskIntoConstraints = NO;
        [sv addSubview:kl];
        [sv addSubview:vl];
        [NSLayoutConstraint activateConstraints:@[
            [kl.topAnchor constraintEqualToAnchor:sv.topAnchor constant:8],
            [kl.leadingAnchor constraintEqualToAnchor:sv.leadingAnchor constant:11],
            [kl.trailingAnchor constraintLessThanOrEqualToAnchor:sv.trailingAnchor constant:-10],
            [vl.topAnchor constraintEqualToAnchor:kl.bottomAnchor constant:3],
            [vl.leadingAnchor constraintEqualToAnchor:sv.leadingAnchor constant:11],
            [vl.trailingAnchor constraintLessThanOrEqualToAnchor:sv.trailingAnchor constant:-10],
            [vl.bottomAnchor constraintEqualToAnchor:sv.bottomAnchor constant:-8]
        ]];
        return stg;
    };
    auto makePipeArrow = ^NSTextField*() {
        NSTextField* a = [NSTextField labelWithString:@"->"];
        a.font = [NSFont monospacedSystemFontOfSize:12 weight:NSFontWeightBold];
        a.textColor = kCyanText();
        a.translatesAutoresizingMaskIntoConstraints = NO;
        [a setContentHuggingPriority:NSLayoutPriorityRequired forOrientation:NSLayoutConstraintOrientationHorizontal];
        return a;
    };
    NSBox* pipeCard = [self makeCardBox];
    [page addSubview:pipeCard];
    NSStackView* pipeStack = [NSStackView stackViewWithViews:@[
        makePipeStage(@"CAPTURE", @"ScreenCaptureKit", kBgSecondary(), kBorderHair(0.10), kTextBody()),
        makePipeArrow(),
        makePipeStage(@"MEMORY PATH", @"IOSurface Zero-Copy", kBgSecondary(), kBorderHair(0.10), kTextBody()),
        makePipeArrow(),
        makePipeStage(@"GPU ENCODER", @"VideoToolbox HW", ndColor(0xF2/255.0, 0x66/255.0, 0x52/255.0, 0.10), kCoralGlowBdr(), kTextPrimary()),
        makePipeArrow(),
        makePipeStage(@"TRANSPORT", @"Opus 48k · RS-FEC", kEmeraldBg(), kEmeraldBdr(), kEmerald())
    ]];
    pipeStack.orientation = NSUserInterfaceLayoutOrientationHorizontal;
    pipeStack.alignment = NSLayoutAttributeCenterY;
    pipeStack.distribution = NSStackViewDistributionFill;
    pipeStack.spacing = 8;
    pipeStack.translatesAutoresizingMaskIntoConstraints = NO;
    [pipeCard.contentView addSubview:pipeStack];

    // 1. Glowing ACCESS PIN Hero Card with 6 Individual Keycaps
    NSBox* pinHero = [self makeCardBoxWithBg:kBgPinHero() radius:14.0 borderColor:kCoralGlowBdr()];
    pinHero.wantsLayer = YES;
    pinHero.layer.shadowColor = kCoralStart().CGColor;
    pinHero.layer.shadowOpacity = 0.16f;
    pinHero.layer.shadowRadius = 14.0;
    pinHero.layer.shadowOffset = CGSizeZero;
    [page addSubview:pinHero];
    NSView* phv = pinHero.contentView;

    NSTextField* pinKicker = [self makeSectionKicker:@"ACCESS PIN"];
    [phv addSubview:pinKicker];

    NSString* initPin = safeNSString(novadesk::load_or_create_host_pin());
    _currentHostPin = initPin;

    NSMutableArray<NSView*>* keycapBoxes = [NSMutableArray arrayWithCapacity:6];
    for (NSUInteger i = 0; i < 6; ++i) {
        NSBox* kc = [self makeCardBoxWithBg:kBgSecondary() radius:8.0 borderColor:kBorderHair(0.10)];
        [kc.widthAnchor constraintEqualToConstant:38].active = YES;
        [kc.heightAnchor constraintEqualToConstant:44].active = YES;

        NSString* ch = (i < initPin.length) ? [initPin substringWithRange:NSMakeRange(i, 1)] : @"0";
        NSTextField* d = [NSTextField labelWithString:ch];
        d.font = [NSFont monospacedDigitSystemFontOfSize:21 weight:NSFontWeightHeavy];
        d.textColor = [NSColor whiteColor];
        d.alignment = NSTextAlignmentCenter;
        d.translatesAutoresizingMaskIntoConstraints = NO;
        [kc.contentView addSubview:d];
        [NSLayoutConstraint activateConstraints:@[
            [d.centerXAnchor constraintEqualToAnchor:kc.contentView.centerXAnchor],
            [d.centerYAnchor constraintEqualToAnchor:kc.contentView.centerYAnchor]
        ]];
        [_pinKeycaps addObject:d];
        [keycapBoxes addObject:kc];
    }

    NSStackView* keycapStack = [NSStackView stackViewWithViews:keycapBoxes];
    keycapStack.spacing = 7;
    keycapStack.translatesAutoresizingMaskIntoConstraints = NO;
    [phv addSubview:keycapStack];

    NDPillButton* copyPinBtn = [NDPillButton buttonWithTitle:@"Copy"
                                                      symbol:nil
                                                       style:NDButtonStyleSecondaryDark
                                                      target:self
                                                      action:@selector(copyHostPin:)];
    copyPinBtn.translatesAutoresizingMaskIntoConstraints = NO;
    [phv addSubview:copyPinBtn];

    _hostNewPinBtn = [NDPillButton buttonWithTitle:@"New PIN"
                                            symbol:nil
                                             style:NDButtonStyleSecondaryDark
                                            target:self
                                            action:@selector(regenerateHostPin:)];
    _hostNewPinBtn.translatesAutoresizingMaskIntoConstraints = NO;
    [phv addSubview:_hostNewPinBtn];

    NSView* pinSep = [self makeHairline];
    [phv addSubview:pinSep];

    NSTextField* pinFootIp = [NSTextField labelWithString:@"One-time pairing PIN  ·  ~/Downloads/RaguDesk"];
    pinFootIp.font = [NSFont monospacedSystemFontOfSize:11 weight:NSFontWeightRegular];
    pinFootIp.textColor = kTextMono();
    pinFootIp.lineBreakMode = NSLineBreakByTruncatingTail;
    pinFootIp.translatesAutoresizingMaskIntoConstraints = NO;
    [pinFootIp setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow
                                        forOrientation:NSLayoutConstraintOrientationHorizontal];
    [phv addSubview:pinFootIp];

    auto pairedCnt = novadesk::list_trusted_clients().size();
    _hostPairedLabel = [NSTextField labelWithString:[NSString stringWithFormat:@"%zu %s",
                                                     pairedCnt, pairedCnt == 1 ? "paired device" : "paired devices"]];
    _hostPairedLabel.font = [NSFont systemFontOfSize:11.5];
    _hostPairedLabel.textColor = kTextMuted();
    _hostPairedLabel.translatesAutoresizingMaskIntoConstraints = NO;
    [_hostPairedLabel setContentCompressionResistancePriority:NSLayoutPriorityRequired
                                               forOrientation:NSLayoutConstraintOrientationHorizontal];
    [phv addSubview:_hostPairedLabel];

    _hostRevokeBtn = [NDPillButton buttonWithTitle:@"Revoke"
                                            symbol:nil
                                             style:NDButtonStyleSecondaryDark
                                            target:self
                                            action:@selector(revokeHostPaired:)];
    _hostRevokeBtn.translatesAutoresizingMaskIntoConstraints = NO;
    [phv addSubview:_hostRevokeBtn];

    // 2. Connected Client + 4-Metric Telemetry Card
    NSBox* clientCard = [self makeCardBox];
    [page addSubview:clientCard];
    NSView* ccv = clientCard.contentView;

    NSTextField* ccTitle = [NSTextField labelWithString:@"Connected Client"];
    ccTitle.font = [NSFont systemFontOfSize:14 weight:NSFontWeightBold];
    ccTitle.textColor = kTextBody();
    ccTitle.translatesAutoresizingMaskIntoConstraints = NO;
    [ccv addSubview:ccTitle];

    _hostStatusLabel = [NSTextField labelWithString:@"Host Offline. Start Mac Host to allow remote desktop & file access."];
    _hostStatusLabel.font = [NSFont monospacedSystemFontOfSize:11 weight:NSFontWeightRegular];
    _hostStatusLabel.textColor = kTextMono();
    _hostStatusLabel.lineBreakMode = NSLineBreakByTruncatingTail;
    _hostStatusLabel.translatesAutoresizingMaskIntoConstraints = NO;
    [_hostStatusLabel setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow
                                               forOrientation:NSLayoutConstraintOrientationHorizontal];
    [ccv addSubview:_hostStatusLabel];

    _hostDisconnectBtn = [NDPillButton buttonWithTitle:@"Disconnect"
                                                symbol:nil
                                                 style:NDButtonStyleSecondaryDark
                                                target:self
                                                action:@selector(disconnectHostClientClicked:)];
    _hostDisconnectBtn.enabled = NO;
    _hostDisconnectBtn.translatesAutoresizingMaskIntoConstraints = NO;
    [ccv addSubview:_hostDisconnectBtn];

    NSView* ccSep = [self makeHairline];
    [ccv addSubview:ccSep];

    auto makeTelCol = ^NSView*(NSString* title, NSString* initVal, NSTextField* __strong* outVal) {
        NSView* col = [[NSView alloc] init];
        col.translatesAutoresizingMaskIntoConstraints = NO;
        NSTextField* k = [self makeSectionKicker:title];
        NSTextField* v = [NSTextField labelWithString:initVal];
        v.font = [NSFont monospacedDigitSystemFontOfSize:16 weight:NSFontWeightBold];
        v.textColor = kTextPrimary();
        v.lineBreakMode = NSLineBreakByTruncatingTail;
        v.translatesAutoresizingMaskIntoConstraints = NO;
        [col addSubview:k];
        [col addSubview:v];
        [NSLayoutConstraint activateConstraints:@[
            [k.topAnchor constraintEqualToAnchor:col.topAnchor],
            [k.leadingAnchor constraintEqualToAnchor:col.leadingAnchor],
            [k.trailingAnchor constraintLessThanOrEqualToAnchor:col.trailingAnchor],
            [v.topAnchor constraintEqualToAnchor:k.bottomAnchor constant:5],
            [v.leadingAnchor constraintEqualToAnchor:col.leadingAnchor],
            [v.trailingAnchor constraintLessThanOrEqualToAnchor:col.trailingAnchor],
            [v.bottomAnchor constraintEqualToAnchor:col.bottomAnchor]
        ]];
        if (outVal) *outVal = v;
        return col;
    };

    NSStackView* telRow = [NSStackView stackViewWithViews:@[
        makeTelCol(@"DISPLAY", @"Standby", &_hostMetricRes),
        makeTelCol(@"FRAME RATE", @"—", &_hostMetricFps),
        makeTelCol(@"ENCODE", @"—", &_hostMetricEnc),
        makeTelCol(@"BITRATE", @"—", &_hostMetricBw)
    ]];
    telRow.distribution = NSStackViewDistributionFillEqually;
    telRow.spacing = 12;
    telRow.translatesAutoresizingMaskIntoConstraints = NO;
    [ccv addSubview:telRow];

    // 3. macOS Permissions & Capture Engine Card
    NSBox* permCard = [self makeCardBox];
    [page addSubview:permCard];
    NSView* pcv = permCard.contentView;

    NSTextField* permKicker = [self makeSectionKicker:@"MACOS HOST ENGINE · SCREENCAPTUREKIT + VIDEOTOOLBOX"];
    permKicker.lineBreakMode = NSLineBreakByTruncatingTail;
    [permKicker setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow
                                         forOrientation:NSLayoutConstraintOrientationHorizontal];
    [pcv addSubview:permKicker];

    NSTextField* scrKey = [NSTextField labelWithString:@"Screen Recording"];
    scrKey.font = [NSFont systemFontOfSize:12 weight:NSFontWeightMedium];
    scrKey.textColor = kTextSec();
    scrKey.translatesAutoresizingMaskIntoConstraints = NO;
    [pcv addSubview:scrKey];

    _permScreenLabel = [NSTextField labelWithString:@"Checking..."];
    _permScreenLabel.font = [NSFont monospacedSystemFontOfSize:11.5 weight:NSFontWeightSemibold];
    _permScreenLabel.translatesAutoresizingMaskIntoConstraints = NO;

    _permScreenBtn = [NDPillButton buttonWithTitle:@"Grant"
                                            symbol:nil
                                             style:NDButtonStyleSecondaryDark
                                            target:self
                                            action:@selector(requestScreenPermClicked:)];
    _permScreenBtn.translatesAutoresizingMaskIntoConstraints = NO;
    [_permScreenBtn.widthAnchor constraintEqualToConstant:68].active = YES;
    [_permScreenBtn.heightAnchor constraintEqualToConstant:26].active = YES;

    NSStackView* scrRight = [NSStackView stackViewWithViews:@[_permScreenLabel, _permScreenBtn]];
    scrRight.orientation = NSUserInterfaceLayoutOrientationHorizontal;
    scrRight.alignment = NSLayoutAttributeCenterY;
    scrRight.spacing = 10;
    scrRight.translatesAutoresizingMaskIntoConstraints = NO;
    [pcv addSubview:scrRight];

    NSTextField* axKey = [NSTextField labelWithString:@"Accessibility (Remote Input)"];
    axKey.font = [NSFont systemFontOfSize:12 weight:NSFontWeightMedium];
    axKey.textColor = kTextSec();
    axKey.translatesAutoresizingMaskIntoConstraints = NO;
    [pcv addSubview:axKey];

    _permAxLabel = [NSTextField labelWithString:@"Checking..."];
    _permAxLabel.font = [NSFont monospacedSystemFontOfSize:11.5 weight:NSFontWeightSemibold];
    _permAxLabel.translatesAutoresizingMaskIntoConstraints = NO;
    [pcv addSubview:_permAxLabel];

    [NSLayoutConstraint activateConstraints:@[
        [hdr.topAnchor constraintEqualToAnchor:page.topAnchor constant:26],
        [hdr.leadingAnchor constraintEqualToAnchor:page.leadingAnchor constant:24],

        [_hostStatusPill.centerYAnchor constraintEqualToAnchor:hdr.centerYAnchor],
        [_hostStatusPill.leadingAnchor constraintEqualToAnchor:hdr.trailingAnchor constant:12],
        [_hostStatusPill.heightAnchor constraintEqualToConstant:24],
        [_hostStatusPillLabel.leadingAnchor constraintEqualToAnchor:_hostStatusPill.contentView.leadingAnchor constant:11],
        [_hostStatusPillLabel.trailingAnchor constraintEqualToAnchor:_hostStatusPill.contentView.trailingAnchor constant:-11],
        [_hostStatusPillLabel.centerYAnchor constraintEqualToAnchor:_hostStatusPill.contentView.centerYAnchor],

        [_hostSubLabel.topAnchor constraintEqualToAnchor:hdr.bottomAnchor constant:3],
        [_hostSubLabel.leadingAnchor constraintEqualToAnchor:page.leadingAnchor constant:24],
        [_hostSubLabel.trailingAnchor constraintLessThanOrEqualToAnchor:_hostToggleBtn.leadingAnchor constant:-12],

        [_hostToggleBtn.centerYAnchor constraintEqualToAnchor:hdr.centerYAnchor constant:6],
        [_hostToggleBtn.trailingAnchor constraintEqualToAnchor:page.trailingAnchor constant:-24],
        [_hostToggleBtn.widthAnchor constraintEqualToConstant:148],
        [_hostToggleBtn.heightAnchor constraintEqualToConstant:32],

        // Pipeline Flow Card
        [pipeCard.topAnchor constraintEqualToAnchor:_hostSubLabel.bottomAnchor constant:12],
        [pipeCard.leadingAnchor constraintEqualToAnchor:page.leadingAnchor constant:24],
        [pipeCard.trailingAnchor constraintEqualToAnchor:page.trailingAnchor constant:-24],
        [pipeStack.topAnchor constraintEqualToAnchor:pipeCard.contentView.topAnchor constant:10],
        [pipeStack.bottomAnchor constraintEqualToAnchor:pipeCard.contentView.bottomAnchor constant:-10],
        [pipeStack.leadingAnchor constraintEqualToAnchor:pipeCard.contentView.leadingAnchor constant:12],
        [pipeStack.trailingAnchor constraintEqualToAnchor:pipeCard.contentView.trailingAnchor constant:-12],

        // Pin Hero Card
        [pinHero.topAnchor constraintEqualToAnchor:pipeCard.bottomAnchor constant:12],
        [pinHero.leadingAnchor constraintEqualToAnchor:page.leadingAnchor constant:24],
        [pinHero.trailingAnchor constraintEqualToAnchor:page.trailingAnchor constant:-24],

        [pinKicker.topAnchor constraintEqualToAnchor:phv.topAnchor constant:14],
        [pinKicker.leadingAnchor constraintEqualToAnchor:phv.leadingAnchor constant:17],

        [keycapStack.topAnchor constraintEqualToAnchor:pinKicker.bottomAnchor constant:11],
        [keycapStack.leadingAnchor constraintEqualToAnchor:phv.leadingAnchor constant:17],

        [_hostNewPinBtn.centerYAnchor constraintEqualToAnchor:keycapStack.centerYAnchor],
        [_hostNewPinBtn.trailingAnchor constraintEqualToAnchor:phv.trailingAnchor constant:-17],
        [_hostNewPinBtn.widthAnchor constraintEqualToConstant:84],
        [_hostNewPinBtn.heightAnchor constraintEqualToConstant:32],

        [copyPinBtn.centerYAnchor constraintEqualToAnchor:keycapStack.centerYAnchor],
        [copyPinBtn.leadingAnchor constraintGreaterThanOrEqualToAnchor:keycapStack.trailingAnchor constant:12],
        [copyPinBtn.trailingAnchor constraintEqualToAnchor:_hostNewPinBtn.leadingAnchor constant:-8],
        [copyPinBtn.widthAnchor constraintEqualToConstant:68],
        [copyPinBtn.heightAnchor constraintEqualToConstant:32],

        [pinSep.topAnchor constraintEqualToAnchor:keycapStack.bottomAnchor constant:13],
        [pinSep.leadingAnchor constraintEqualToAnchor:phv.leadingAnchor constant:17],
        [pinSep.trailingAnchor constraintEqualToAnchor:phv.trailingAnchor constant:-17],

        [pinFootIp.topAnchor constraintEqualToAnchor:pinSep.bottomAnchor constant:11],
        [pinFootIp.leadingAnchor constraintEqualToAnchor:phv.leadingAnchor constant:17],
        [pinFootIp.trailingAnchor constraintLessThanOrEqualToAnchor:_hostPairedLabel.leadingAnchor constant:-12],
        [pinFootIp.bottomAnchor constraintEqualToAnchor:phv.bottomAnchor constant:-13],

        [_hostRevokeBtn.centerYAnchor constraintEqualToAnchor:pinFootIp.centerYAnchor],
        [_hostRevokeBtn.trailingAnchor constraintEqualToAnchor:phv.trailingAnchor constant:-17],
        [_hostRevokeBtn.widthAnchor constraintEqualToConstant:72],
        [_hostRevokeBtn.heightAnchor constraintEqualToConstant:28],

        [_hostPairedLabel.centerYAnchor constraintEqualToAnchor:pinFootIp.centerYAnchor],
        [_hostPairedLabel.trailingAnchor constraintEqualToAnchor:_hostRevokeBtn.leadingAnchor constant:-10],

        // Client Telemetry Card
        [clientCard.topAnchor constraintEqualToAnchor:pinHero.bottomAnchor constant:14],
        [clientCard.leadingAnchor constraintEqualToAnchor:page.leadingAnchor constant:24],
        [clientCard.trailingAnchor constraintEqualToAnchor:page.trailingAnchor constant:-24],

        [ccTitle.topAnchor constraintEqualToAnchor:ccv.topAnchor constant:14],
        [ccTitle.leadingAnchor constraintEqualToAnchor:ccv.leadingAnchor constant:16],

        [_hostStatusLabel.topAnchor constraintEqualToAnchor:ccTitle.bottomAnchor constant:3],
        [_hostStatusLabel.leadingAnchor constraintEqualToAnchor:ccv.leadingAnchor constant:16],
        [_hostStatusLabel.trailingAnchor constraintLessThanOrEqualToAnchor:_hostDisconnectBtn.leadingAnchor constant:-12],

        [_hostDisconnectBtn.centerYAnchor constraintEqualToAnchor:ccTitle.centerYAnchor constant:8],
        [_hostDisconnectBtn.trailingAnchor constraintEqualToAnchor:ccv.trailingAnchor constant:-16],
        [_hostDisconnectBtn.widthAnchor constraintEqualToConstant:94],
        [_hostDisconnectBtn.heightAnchor constraintEqualToConstant:28],

        [ccSep.topAnchor constraintEqualToAnchor:_hostStatusLabel.bottomAnchor constant:11],
        [ccSep.leadingAnchor constraintEqualToAnchor:ccv.leadingAnchor constant:16],
        [ccSep.trailingAnchor constraintEqualToAnchor:ccv.trailingAnchor constant:-16],

        [telRow.topAnchor constraintEqualToAnchor:ccSep.bottomAnchor constant:12],
        [telRow.leadingAnchor constraintEqualToAnchor:ccv.leadingAnchor constant:16],
        [telRow.trailingAnchor constraintEqualToAnchor:ccv.trailingAnchor constant:-16],
        [telRow.bottomAnchor constraintEqualToAnchor:ccv.bottomAnchor constant:-14],

        // Permissions Card
        [permCard.topAnchor constraintEqualToAnchor:clientCard.bottomAnchor constant:14],
        [permCard.leadingAnchor constraintEqualToAnchor:page.leadingAnchor constant:24],
        [permCard.trailingAnchor constraintEqualToAnchor:page.trailingAnchor constant:-24],

        [permKicker.topAnchor constraintEqualToAnchor:pcv.topAnchor constant:14],
        [permKicker.leadingAnchor constraintEqualToAnchor:pcv.leadingAnchor constant:16],
        [permKicker.trailingAnchor constraintLessThanOrEqualToAnchor:pcv.trailingAnchor constant:-16],

        [scrKey.topAnchor constraintEqualToAnchor:permKicker.bottomAnchor constant:11],
        [scrKey.leadingAnchor constraintEqualToAnchor:pcv.leadingAnchor constant:16],

        [scrRight.centerYAnchor constraintEqualToAnchor:scrKey.centerYAnchor],
        [scrRight.leadingAnchor constraintGreaterThanOrEqualToAnchor:scrKey.trailingAnchor constant:10],
        [scrRight.trailingAnchor constraintEqualToAnchor:pcv.trailingAnchor constant:-16],

        [axKey.topAnchor constraintEqualToAnchor:scrKey.bottomAnchor constant:10],
        [axKey.leadingAnchor constraintEqualToAnchor:pcv.leadingAnchor constant:16],
        [axKey.bottomAnchor constraintEqualToAnchor:pcv.bottomAnchor constant:-14],

        [_permAxLabel.centerYAnchor constraintEqualToAnchor:axKey.centerYAnchor],
        [_permAxLabel.leadingAnchor constraintGreaterThanOrEqualToAnchor:axKey.trailingAnchor constant:10],
        [_permAxLabel.trailingAnchor constraintEqualToAnchor:pcv.trailingAnchor constant:-16]
    ]];

    return page;
}

// ============================================================================
// Page 2: Settings (Preserves 100% of NSUserDefaults keys & Resolution presets)
// ============================================================================
- (NSView*)buildSettingsPage {
    NSView* page = [[NSView alloc] init];

    NSTextField* hdr = [NSTextField labelWithString:@"Stream Settings"];
    hdr.font = [NSFont systemFontOfSize:22 weight:NSFontWeightBold];
    hdr.textColor = kTextPrimary();
    hdr.translatesAutoresizingMaskIntoConstraints = NO;
    [page addSubview:hdr];

    NSTextField* sub = [NSTextField labelWithString:@"VideoToolbox hardware encoding, display matching & input"];
    sub.font = [NSFont systemFontOfSize:11.5];
    sub.textColor = kTextMuted();
    sub.lineBreakMode = NSLineBreakByTruncatingTail;
    sub.translatesAutoresizingMaskIntoConstraints = NO;
    [sub setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow
                                  forOrientation:NSLayoutConstraintOrientationHorizontal];
    [page addSubview:sub];

    NSScrollView* scroll = [[NSScrollView alloc] init];
    scroll.hasVerticalScroller = YES;
    scroll.autohidesScrollers = YES;
    scroll.drawsBackground = NO;
    scroll.translatesAutoresizingMaskIntoConstraints = NO;
    [page addSubview:scroll];

    NDFlippedView* doc = [[NDFlippedView alloc] init];
    doc.translatesAutoresizingMaskIntoConstraints = NO;
    scroll.documentView = doc;

    // Card 1: Video & Display
    NSBox* videoBox = [self makeCardBox];
    [doc addSubview:videoBox];
    NSView* vcv = videoBox.contentView;

    _presetPopup = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(0, 0, 240, 26) pullsDown:NO];
    [_presetPopup addItemsWithTitles:@[
        @"Custom",
        @"Desktop 4:4:4 (Crisp Text)",
        @"Gaming ULL (120 FPS)",
        @"Cinema 4K HDR",
        @"WAN Saver (Opus + FEC)"
    ]];
    _presetPopup.target = self;
    _presetPopup.action = @selector(presetChanged:);

    _codecPopup = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(0, 0, 240, 26) pullsDown:NO];
    [_codecPopup addItemsWithTitles:@[@"H.264 Hardware", @"HEVC (H.265) Hardware", @"AV1 (M3+ / Fallback)"]];
    _codecPopup.target = self;
    _codecPopup.action = @selector(streamPrefChanged:);

    _fpsPopup = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(0, 0, 240, 26) pullsDown:NO];
    [_fpsPopup addItemsWithTitles:@[@"30 FPS", @"60 FPS", @"75 FPS", @"120 FPS"]];
    [_fpsPopup selectItemAtIndex:1];
    _fpsPopup.target = self;
    _fpsPopup.action = @selector(streamPrefChanged:);

    _fecPopup = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(0, 0, 240, 26) pullsDown:NO];
    [_fecPopup addItemsWithTitles:@[@"Auto (Adaptive RS)", @"Off (Lowest Overhead)", @"Strong (WAN Protection)"]];
    _fecPopup.target = self;
    _fecPopup.action = @selector(streamPrefChanged:);

    _bitrateLabel = [NSTextField labelWithString:@"Default Bitrate: 15 Mbps"];
    _bitrateLabel.font = [NSFont systemFontOfSize:12 weight:NSFontWeightMedium];
    _bitrateLabel.textColor = kTextSec();
    _bitrateSlider = [NSSlider sliderWithValue:15 minValue:2 maxValue:150 target:self action:@selector(bitrateChanged:)];
    if (@available(macOS 10.12.2, *)) {
        _bitrateSlider.trackFillColor = kCoralStart();
    }

    _vdispModePopup = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(0, 0, 240, 26) pullsDown:NO];
    [_vdispModePopup addItemsWithTitles:@[
        @"Virtual Monitor (Solo — Recommended)",
        @"Virtual Monitor (Extend — Keep Physical)",
        @"Physical Monitor Only"
    ]];
    _vdispModePopup.target = self;
    _vdispModePopup.action = @selector(streamPrefChanged:);

    _resScalePopup = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(0, 0, 240, 26) pullsDown:NO];
    [_resScalePopup addItemsWithTitles:@[
        @"Match MacBook (Logical — Crisp UI)",
        @"Match MacBook (Retina 2x — Ultra Sharp)",
        @"1280 × 800 (16:10)",
        @"1440 × 900 (16:10)",
        @"1600 × 1000 (16:10)",
        @"1680 × 1050 (16:10)",
        @"1920 × 1080 (Full HD 16:9)",
        @"1920 × 1200 (WUXGA 16:10)",
        @"2048 × 1280 (16:10 HiDPI)",
        @"2560 × 1440 (QHD 16:9)",
        @"2560 × 1600 (WQXGA 16:10)",
        @"2880 × 1800 (Retina 16:10)",
        @"3440 × 1440 (Ultrawide 21:9)",
        @"3840 × 2160 (4K UHD 16:9)",
        @"Keep Host Native",
        @"Custom Resolution..."
    ]];
    _resScalePopup.target = self;
    _resScalePopup.action = @selector(streamPrefChanged:);

    NSFont* mono12 = [NSFont monospacedDigitSystemFontOfSize:12 weight:NSFontWeightSemibold];
    _customWField = [self makeDarkTextFieldWithPlaceholder:@"1920" font:mono12];
    _customWField.stringValue = @"1920";
    _customWField.target = self;
    _customWField.action = @selector(streamPrefChanged:);
    [_customWField.widthAnchor constraintEqualToConstant:74].active = YES;
    [_customWField.heightAnchor constraintEqualToConstant:26].active = YES;

    _customHField = [self makeDarkTextFieldWithPlaceholder:@"1200" font:mono12];
    _customHField.stringValue = @"1200";
    _customHField.target = self;
    _customHField.action = @selector(streamPrefChanged:);
    [_customHField.widthAnchor constraintEqualToConstant:74].active = YES;
    [_customHField.heightAnchor constraintEqualToConstant:26].active = YES;

    NSTextField* customLbl = [NSTextField labelWithString:@"Custom Size"];
    customLbl.font = [NSFont systemFontOfSize:12 weight:NSFontWeightMedium];
    customLbl.textColor = kTextSec();
    [customLbl.widthAnchor constraintEqualToConstant:152].active = YES;
    NSTextField* xLbl = [NSTextField labelWithString:@"×"];
    xLbl.textColor = kTextSec();
    NSTextField* hintLbl = [NSTextField labelWithString:@"(640–4096 × 480–2160)"];
    hintLbl.font = [NSFont systemFontOfSize:11];
    hintLbl.textColor = kTextMuted();
    hintLbl.lineBreakMode = NSLineBreakByTruncatingTail;
    [hintLbl setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow
                                      forOrientation:NSLayoutConstraintOrientationHorizontal];
    NSStackView* customRowStack = [NSStackView stackViewWithViews:@[customLbl, _customWField, xLbl, _customHField, hintLbl]];
    customRowStack.spacing = 8;
    _customResRow = customRowStack;
    _customResRow.hidden = YES;

    NSStackView* vStack = [[NSStackView alloc] init];
    vStack.orientation = NSUserInterfaceLayoutOrientationVertical;
    vStack.alignment = NSLayoutAttributeLeading;
    vStack.spacing = 12;
    vStack.translatesAutoresizingMaskIntoConstraints = NO;
    [vcv addSubview:vStack];

    [vStack addArrangedSubview:[self makeSectionKicker:@"VIDEO & DISPLAY"]];

    auto addPair = ^(NSStackView* parent, NSString* l, NSView* v) {
        NSTextField* tf = [NSTextField labelWithString:l];
        tf.font = [NSFont systemFontOfSize:12 weight:NSFontWeightMedium];
        tf.textColor = kTextSec();
        [tf.widthAnchor constraintEqualToConstant:152].active = YES;
        [v.widthAnchor constraintEqualToConstant:280].active = YES;
        NSStackView* r = [NSStackView stackViewWithViews:@[tf, v]];
        r.spacing = 12;
        [parent addArrangedSubview:r];
    };
    addPair(vStack, @"Stream Preset", _presetPopup);
    addPair(vStack, @"Video Codec", _codecPopup);
    addPair(vStack, @"Target Refresh Rate", _fpsPopup);
    addPair(vStack, @"Packet FEC", _fecPopup);

    [_bitrateSlider.widthAnchor constraintEqualToConstant:280].active = YES;
    [_bitrateLabel.widthAnchor constraintEqualToConstant:152].active = YES;
    NSStackView* brRow = [NSStackView stackViewWithViews:@[_bitrateLabel, _bitrateSlider]];
    brRow.spacing = 12;
    [vStack addArrangedSubview:brRow];

    addPair(vStack, @"Linux Virtual Display", _vdispModePopup);
    addPair(vStack, @"Resolution Mode", _resScalePopup);
    [vStack addArrangedSubview:_customResRow];

    // Card 2: Audio, Input & Files
    NSBox* audioBox = [self makeCardBox];
    [doc addSubview:audioBox];
    NSView* acv = audioBox.contentView;

    _matchResCheck = [NDToggleSwitch switchWithOn:YES emerald:NO target:self action:@selector(streamPrefChanged:)];
    _audioCheck = [NDToggleSwitch switchWithOn:YES emerald:YES target:self action:@selector(streamPrefChanged:)];
    _muteHostCheck = [NDToggleSwitch switchWithOn:NO emerald:NO target:self action:@selector(streamPrefChanged:)];
    _chroma444Check = [NDToggleSwitch switchWithOn:NO emerald:NO target:self action:@selector(streamPrefChanged:)];
    _hdr10Check = [NDToggleSwitch switchWithOn:NO emerald:NO target:self action:@selector(streamPrefChanged:)];
    _cmdCtrlCheck = [NDToggleSwitch switchWithOn:YES emerald:NO target:self action:@selector(streamPrefChanged:)];

    auto makeSwitchRow = ^NSView*(NSString* title, NDToggleSwitch* sw) {
        NSView* r = [[NSView alloc] init];
        r.translatesAutoresizingMaskIntoConstraints = NO;
        NSTextField* lbl = [NSTextField labelWithString:title];
        lbl.font = [NSFont systemFontOfSize:12 weight:NSFontWeightMedium];
        lbl.textColor = kTextBody();
        lbl.lineBreakMode = NSLineBreakByTruncatingTail;
        lbl.translatesAutoresizingMaskIntoConstraints = NO;
        [lbl setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow
                                      forOrientation:NSLayoutConstraintOrientationHorizontal];
        [r addSubview:lbl];
        [r addSubview:sw];
        [NSLayoutConstraint activateConstraints:@[
            [r.heightAnchor constraintEqualToConstant:24],
            [lbl.leadingAnchor constraintEqualToAnchor:r.leadingAnchor],
            [lbl.centerYAnchor constraintEqualToAnchor:r.centerYAnchor],
            [lbl.trailingAnchor constraintLessThanOrEqualToAnchor:sw.leadingAnchor constant:-12],
            [sw.trailingAnchor constraintEqualToAnchor:r.trailingAnchor],
            [sw.centerYAnchor constraintEqualToAnchor:r.centerYAnchor]
        ]];
        return r;
    };

    NSStackView* aStack = [[NSStackView alloc] init];
    aStack.orientation = NSUserInterfaceLayoutOrientationVertical;
    aStack.alignment = NSLayoutAttributeWidth;
    aStack.spacing = 11;
    aStack.translatesAutoresizingMaskIntoConstraints = NO;
    [acv addSubview:aStack];

    NSTextField* audioKicker = [self makeSectionKicker:@"AUDIO, INPUT & FILES"];
    [aStack addArrangedSubview:audioKicker];
    [audioKicker.leadingAnchor constraintEqualToAnchor:aStack.leadingAnchor].active = YES;
    [aStack addArrangedSubview:makeSwitchRow(@"Match Linux display resolution to MacBook on connect", _matchResCheck)];
    [aStack addArrangedSubview:makeSwitchRow(@"Stream System Audio (Opus 48 kHz Stereo)", _audioCheck)];
    [aStack addArrangedSubview:makeSwitchRow(@"Mute Remote Host Physical Speakers", _muteHostCheck)];
    [aStack addArrangedSubview:makeSwitchRow(@"YUV 4:4:4 Chroma (Sharp Text Mode)", _chroma444Check)];
    [aStack addArrangedSubview:makeSwitchRow(@"10-bit HDR (P010 -> Metal EDR)", _hdr10Check)];
    [aStack addArrangedSubview:makeSwitchRow(@"Map macOS Cmd → Linux Ctrl (Cmd+C/V/W)", _cmdCtrlCheck)];
    [aStack addArrangedSubview:[self makeHairline]];

    NSView* dirRow = [[NSView alloc] init];
    dirRow.translatesAutoresizingMaskIntoConstraints = NO;
    NSTextField* dirKey = [NSTextField labelWithString:@"Incoming Files Directory"];
    dirKey.font = [NSFont systemFontOfSize:12 weight:NSFontWeightMedium];
    dirKey.textColor = kTextSec();
    dirKey.translatesAutoresizingMaskIntoConstraints = NO;

    NSTextField* dirVal = [NSTextField labelWithString:@"~/Downloads/RaguDesk"];
    dirVal.font = [NSFont monospacedSystemFontOfSize:11 weight:NSFontWeightRegular];
    dirVal.textColor = kTextMono();
    dirVal.lineBreakMode = NSLineBreakByTruncatingMiddle;
    dirVal.translatesAutoresizingMaskIntoConstraints = NO;
    [dirVal setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow
                                     forOrientation:NSLayoutConstraintOrientationHorizontal];

    NDPillButton* openDlBtn = [NDPillButton buttonWithTitle:@"Open Folder"
                                                     symbol:@"folder"
                                                      style:NDButtonStyleSecondaryDark
                                                     target:self
                                                     action:@selector(openDownloadsFolderClicked:)];
    openDlBtn.translatesAutoresizingMaskIntoConstraints = NO;
    [dirRow addSubview:dirKey];
    [dirRow addSubview:dirVal];
    [dirRow addSubview:openDlBtn];
    [NSLayoutConstraint activateConstraints:@[
        [dirRow.heightAnchor constraintEqualToConstant:30],
        [dirKey.leadingAnchor constraintEqualToAnchor:dirRow.leadingAnchor],
        [dirKey.centerYAnchor constraintEqualToAnchor:dirRow.centerYAnchor],
        [openDlBtn.trailingAnchor constraintEqualToAnchor:dirRow.trailingAnchor],
        [openDlBtn.centerYAnchor constraintEqualToAnchor:dirRow.centerYAnchor],
        [openDlBtn.widthAnchor constraintEqualToConstant:122],
        [openDlBtn.heightAnchor constraintEqualToConstant:28],
        [dirVal.leadingAnchor constraintGreaterThanOrEqualToAnchor:dirKey.trailingAnchor constant:10],
        [dirVal.trailingAnchor constraintEqualToAnchor:openDlBtn.leadingAnchor constant:-10],
        [dirVal.centerYAnchor constraintEqualToAnchor:dirRow.centerYAnchor]
    ]];
    [aStack addArrangedSubview:dirRow];
    [aStack addArrangedSubview:[self makeHairline]];

    std::string localMac = novadesk::get_local_primary_mac();
    NSView* nodeRow = [[NSView alloc] init];
    nodeRow.translatesAutoresizingMaskIntoConstraints = NO;
    NSTextField* nodeKey = [NSTextField labelWithString:@"Local Node Identity"];
    nodeKey.font = [NSFont systemFontOfSize:12 weight:NSFontWeightMedium];
    nodeKey.textColor = kTextSec();
    nodeKey.translatesAutoresizingMaskIntoConstraints = NO;

    NSTextField* nodeVal = [NSTextField labelWithString:[NSString stringWithFormat:@"%@ · %@",
        safeNSString(_remoteIdStr), localMac.empty() ? @"MAC N/A" : safeNSString(localMac)]];
    nodeVal.font = [NSFont monospacedSystemFontOfSize:11 weight:NSFontWeightRegular];
    nodeVal.textColor = kTextMono();
    nodeVal.lineBreakMode = NSLineBreakByTruncatingTail;
    nodeVal.translatesAutoresizingMaskIntoConstraints = NO;
    [nodeVal setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow
                                      forOrientation:NSLayoutConstraintOrientationHorizontal];

    NDPillButton* nodeCopyBtn = [NDPillButton buttonWithTitle:@"Copy ID"
                                                       symbol:nil
                                                        style:NDButtonStyleSecondaryDark
                                                       target:self
                                                       action:@selector(copyRemoteIdClicked:)];
    nodeCopyBtn.translatesAutoresizingMaskIntoConstraints = NO;
    [nodeRow addSubview:nodeKey];
    [nodeRow addSubview:nodeVal];
    [nodeRow addSubview:nodeCopyBtn];
    [NSLayoutConstraint activateConstraints:@[
        [nodeRow.heightAnchor constraintEqualToConstant:30],
        [nodeKey.leadingAnchor constraintEqualToAnchor:nodeRow.leadingAnchor],
        [nodeKey.centerYAnchor constraintEqualToAnchor:nodeRow.centerYAnchor],
        [nodeCopyBtn.trailingAnchor constraintEqualToAnchor:nodeRow.trailingAnchor],
        [nodeCopyBtn.centerYAnchor constraintEqualToAnchor:nodeRow.centerYAnchor],
        [nodeCopyBtn.widthAnchor constraintEqualToConstant:84],
        [nodeCopyBtn.heightAnchor constraintEqualToConstant:28],
        [nodeVal.leadingAnchor constraintGreaterThanOrEqualToAnchor:nodeKey.trailingAnchor constant:10],
        [nodeVal.trailingAnchor constraintEqualToAnchor:nodeCopyBtn.leadingAnchor constant:-10],
        [nodeVal.centerYAnchor constraintEqualToAnchor:nodeRow.centerYAnchor]
    ]];
    [aStack addArrangedSubview:nodeRow];

    [NSLayoutConstraint activateConstraints:@[
        [hdr.topAnchor constraintEqualToAnchor:page.topAnchor constant:26],
        [hdr.leadingAnchor constraintEqualToAnchor:page.leadingAnchor constant:24],

        [sub.topAnchor constraintEqualToAnchor:hdr.bottomAnchor constant:3],
        [sub.leadingAnchor constraintEqualToAnchor:page.leadingAnchor constant:24],
        [sub.trailingAnchor constraintLessThanOrEqualToAnchor:page.trailingAnchor constant:-24],

        [scroll.topAnchor constraintEqualToAnchor:sub.bottomAnchor constant:14],
        [scroll.leadingAnchor constraintEqualToAnchor:page.leadingAnchor constant:24],
        [scroll.trailingAnchor constraintEqualToAnchor:page.trailingAnchor constant:-24],
        [scroll.bottomAnchor constraintEqualToAnchor:page.bottomAnchor constant:-16],

        [doc.topAnchor constraintEqualToAnchor:scroll.contentView.topAnchor],
        [doc.leadingAnchor constraintEqualToAnchor:scroll.contentView.leadingAnchor],
        [doc.widthAnchor constraintEqualToAnchor:scroll.contentView.widthAnchor],

        [videoBox.topAnchor constraintEqualToAnchor:doc.topAnchor],
        [videoBox.leadingAnchor constraintEqualToAnchor:doc.leadingAnchor],
        [videoBox.trailingAnchor constraintEqualToAnchor:doc.trailingAnchor],

        [vStack.topAnchor constraintEqualToAnchor:vcv.topAnchor constant:16],
        [vStack.leadingAnchor constraintEqualToAnchor:vcv.leadingAnchor constant:18],
        [vStack.trailingAnchor constraintEqualToAnchor:vcv.trailingAnchor constant:-18],
        [vStack.bottomAnchor constraintEqualToAnchor:vcv.bottomAnchor constant:-16],

        [audioBox.topAnchor constraintEqualToAnchor:videoBox.bottomAnchor constant:14],
        [audioBox.leadingAnchor constraintEqualToAnchor:doc.leadingAnchor],
        [audioBox.trailingAnchor constraintEqualToAnchor:doc.trailingAnchor],
        [audioBox.bottomAnchor constraintEqualToAnchor:doc.bottomAnchor constant:-4],

        [aStack.topAnchor constraintEqualToAnchor:acv.topAnchor constant:16],
        [aStack.leadingAnchor constraintEqualToAnchor:acv.leadingAnchor constant:18],
        [aStack.trailingAnchor constraintEqualToAnchor:acv.trailingAnchor constant:-18],
        [aStack.bottomAnchor constraintEqualToAnchor:acv.bottomAnchor constant:-16]
    ]];

    return page;
}

// ============================================================================
// Right Drawer: File Transfers (Collapsible 292pt panel matching Linux)
// ============================================================================
- (NSView*)buildFileTransfersDrawer {
    NSView* drawer = [[NSView alloc] init];
    drawer.wantsLayer = YES;
    drawer.layer.backgroundColor = kBgSidebar().CGColor;
    drawer.layer.masksToBounds = YES;
    drawer.translatesAutoresizingMaskIntoConstraints = NO;

    // Fixed-width inner container prevents AutoLayout conflicts when drawer collapses to 0pt
    NSView* inner = [[NSView alloc] init];
    inner.translatesAutoresizingMaskIntoConstraints = NO;
    [drawer addSubview:inner];

    NSView* leftBorder = [[NSView alloc] init];
    leftBorder.wantsLayer = YES;
    leftBorder.layer.backgroundColor = kBorderHair(0.08).CGColor;
    leftBorder.translatesAutoresizingMaskIntoConstraints = NO;
    [inner addSubview:leftBorder];

    NSImageView* hdrIcon = [[NSImageView alloc] init];
    if (@available(macOS 11.0, *)) {
        hdrIcon.image = [NSImage imageWithSystemSymbolName:@"doc.text" accessibilityDescription:@"File Transfers"];
        hdrIcon.symbolConfiguration = [NSImageSymbolConfiguration configurationWithPointSize:14 weight:NSFontWeightMedium];
    }
    if (@available(macOS 10.14, *)) {
        hdrIcon.contentTintColor = kTextSec();
    }
    hdrIcon.translatesAutoresizingMaskIntoConstraints = NO;
    [inner addSubview:hdrIcon];

    NSTextField* title = [NSTextField labelWithString:@"File Transfers"];
    title.font = [NSFont systemFontOfSize:15 weight:NSFontWeightBold];
    title.textColor = kTextPrimary();
    title.translatesAutoresizingMaskIntoConstraints = NO;
    [inner addSubview:title];

    NDIconButton* btnFolder = [NDIconButton iconButtonWithSymbol:@"folder"
                                                         tooltip:@"Open ~/Downloads/RaguDesk"
                                                          target:self
                                                          action:@selector(openDownloadsFolderClicked:)];
    NDIconButton* btnClose = [NDIconButton iconButtonWithSymbol:@"xmark"
                                                        tooltip:@"Hide File Transfers"
                                                         target:self
                                                         action:@selector(hideDrawerClicked:)];
    [inner addSubview:btnFolder];
    [inner addSubview:btnClose];

    NSScrollView* scroll = [[NSScrollView alloc] init];
    scroll.hasVerticalScroller = YES;
    scroll.autohidesScrollers = YES;
    scroll.drawsBackground = NO;
    scroll.translatesAutoresizingMaskIntoConstraints = NO;
    [inner addSubview:scroll];

    NDFlippedView* doc = [[NDFlippedView alloc] init];
    doc.translatesAutoresizingMaskIntoConstraints = NO;
    scroll.documentView = doc;

    _transfersStack = [[NSStackView alloc] init];
    _transfersStack.orientation = NSUserInterfaceLayoutOrientationVertical;
    _transfersStack.alignment = NSLayoutAttributeLeading;
    _transfersStack.spacing = 8;
    _transfersStack.translatesAutoresizingMaskIntoConstraints = NO;
    [doc addSubview:_transfersStack];

    _drawerHintLabel = [NSTextField labelWithString:@""];
    _drawerHintLabel.font = [NSFont systemFontOfSize:11];
    _drawerHintLabel.textColor = kTextMuted();
    _drawerHintLabel.lineBreakMode = NSLineBreakByTruncatingTail;
    _drawerHintLabel.hidden = YES;
    _drawerHintLabel.translatesAutoresizingMaskIntoConstraints = NO;

    __weak NDAppDelegate* weakSelf = self;
    _dropZone = [[NDDropZoneView alloc] initWithFrame:NSZeroRect];
    _dropZone.onClicked = ^{
        NDAppDelegate* s = weakSelf;
        if (s) [s chooseFilesToSendFromDrawer];
    };
    _dropZone.onFilesDropped = ^(NSArray<NSString*>* paths) {
        NDAppDelegate* s = weakSelf;
        if (!s) return;
        for (NSString* p in paths) {
            [s sendLocalPathFromDrawer:p];
        }
    };

    // Pinned bottom "Your Remote ID" quick-copy card
    NSBox* remoteIdBox = [self makeCardBoxWithBg:kBgSurface() radius:10.0 borderColor:kBorderHair(0.08)];
    NSView* rcv = remoteIdBox.contentView;

    NSTextField* ridHdr = [NSTextField labelWithString:@"Your Remote ID"];
    ridHdr.font = [NSFont systemFontOfSize:11 weight:NSFontWeightMedium];
    ridHdr.textColor = kTextMuted();
    ridHdr.lineBreakMode = NSLineBreakByTruncatingTail;
    ridHdr.translatesAutoresizingMaskIntoConstraints = NO;
    [ridHdr setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow
                                     forOrientation:NSLayoutConstraintOrientationHorizontal];

    _drawerRemoteIdLabel = [NSTextField labelWithString:safeNSString(_remoteIdStr)];
    _drawerRemoteIdLabel.font = [NSFont monospacedSystemFontOfSize:13 weight:NSFontWeightBold];
    _drawerRemoteIdLabel.textColor = kTextPrimary();
    _drawerRemoteIdLabel.lineBreakMode = NSLineBreakByTruncatingTail;
    _drawerRemoteIdLabel.translatesAutoresizingMaskIntoConstraints = NO;
    [_drawerRemoteIdLabel setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow
                                                   forOrientation:NSLayoutConstraintOrientationHorizontal];

    _drawerCopyIdBtn = [NDPillButton buttonWithTitle:@"Copy"
                                              symbol:nil
                                               style:NDButtonStyleSecondaryDark
                                              target:self
                                              action:@selector(copyRemoteIdClicked:)];
    _drawerCopyIdBtn.font = [NSFont systemFontOfSize:11 weight:NSFontWeightSemibold];
    _drawerCopyIdBtn.translatesAutoresizingMaskIntoConstraints = NO;

    [rcv addSubview:ridHdr];
    [rcv addSubview:_drawerRemoteIdLabel];
    [rcv addSubview:_drawerCopyIdBtn];

    NSStackView* bottomStack = [NSStackView stackViewWithViews:@[_drawerHintLabel, _dropZone, remoteIdBox]];
    bottomStack.orientation = NSUserInterfaceLayoutOrientationVertical;
    bottomStack.alignment = NSLayoutAttributeWidth;
    bottomStack.spacing = 10;
    bottomStack.translatesAutoresizingMaskIntoConstraints = NO;
    [inner addSubview:bottomStack];

    [NSLayoutConstraint activateConstraints:@[
        [inner.topAnchor constraintEqualToAnchor:drawer.topAnchor],
        [inner.bottomAnchor constraintEqualToAnchor:drawer.bottomAnchor],
        [inner.leadingAnchor constraintEqualToAnchor:drawer.leadingAnchor],
        [inner.widthAnchor constraintEqualToConstant:292],

        [leftBorder.topAnchor constraintEqualToAnchor:inner.topAnchor],
        [leftBorder.bottomAnchor constraintEqualToAnchor:inner.bottomAnchor],
        [leftBorder.leadingAnchor constraintEqualToAnchor:inner.leadingAnchor],
        [leftBorder.widthAnchor constraintEqualToConstant:1],

        [hdrIcon.leadingAnchor constraintEqualToAnchor:inner.leadingAnchor constant:16],
        [hdrIcon.centerYAnchor constraintEqualToAnchor:title.centerYAnchor],
        [hdrIcon.widthAnchor constraintEqualToConstant:16],
        [hdrIcon.heightAnchor constraintEqualToConstant:16],

        [title.topAnchor constraintEqualToAnchor:inner.topAnchor constant:24],
        [title.leadingAnchor constraintEqualToAnchor:hdrIcon.trailingAnchor constant:7],

        [btnClose.centerYAnchor constraintEqualToAnchor:title.centerYAnchor],
        [btnClose.trailingAnchor constraintEqualToAnchor:inner.trailingAnchor constant:-14],

        [btnFolder.centerYAnchor constraintEqualToAnchor:btnClose.centerYAnchor],
        [btnFolder.trailingAnchor constraintEqualToAnchor:btnClose.leadingAnchor constant:-4],

        [scroll.topAnchor constraintEqualToAnchor:title.bottomAnchor constant:14],
        [scroll.leadingAnchor constraintEqualToAnchor:inner.leadingAnchor constant:14],
        [scroll.trailingAnchor constraintEqualToAnchor:inner.trailingAnchor constant:-14],
        [scroll.bottomAnchor constraintEqualToAnchor:bottomStack.topAnchor constant:-10],

        [doc.topAnchor constraintEqualToAnchor:scroll.contentView.topAnchor],
        [doc.leadingAnchor constraintEqualToAnchor:scroll.contentView.leadingAnchor],
        [doc.widthAnchor constraintEqualToAnchor:scroll.contentView.widthAnchor],
        [_transfersStack.topAnchor constraintEqualToAnchor:doc.topAnchor],
        [_transfersStack.leadingAnchor constraintEqualToAnchor:doc.leadingAnchor],
        [_transfersStack.trailingAnchor constraintEqualToAnchor:doc.trailingAnchor],
        [_transfersStack.bottomAnchor constraintEqualToAnchor:doc.bottomAnchor],

        [bottomStack.leadingAnchor constraintEqualToAnchor:inner.leadingAnchor constant:14],
        [bottomStack.trailingAnchor constraintEqualToAnchor:inner.trailingAnchor constant:-14],
        [bottomStack.bottomAnchor constraintEqualToAnchor:inner.bottomAnchor constant:-14],

        [ridHdr.topAnchor constraintEqualToAnchor:rcv.topAnchor constant:9],
        [ridHdr.leadingAnchor constraintEqualToAnchor:rcv.leadingAnchor constant:12],
        [ridHdr.trailingAnchor constraintLessThanOrEqualToAnchor:_drawerCopyIdBtn.leadingAnchor constant:-8],

        [_drawerRemoteIdLabel.topAnchor constraintEqualToAnchor:ridHdr.bottomAnchor constant:2],
        [_drawerRemoteIdLabel.leadingAnchor constraintEqualToAnchor:rcv.leadingAnchor constant:12],
        [_drawerRemoteIdLabel.trailingAnchor constraintLessThanOrEqualToAnchor:_drawerCopyIdBtn.leadingAnchor constant:-8],
        [_drawerRemoteIdLabel.bottomAnchor constraintEqualToAnchor:rcv.bottomAnchor constant:-9],

        [_drawerCopyIdBtn.centerYAnchor constraintEqualToAnchor:rcv.centerYAnchor],
        [_drawerCopyIdBtn.trailingAnchor constraintEqualToAnchor:rcv.trailingAnchor constant:-10],
        [_drawerCopyIdBtn.widthAnchor constraintEqualToConstant:58],
        [_drawerCopyIdBtn.heightAnchor constraintEqualToConstant:26]
    ]];

    return drawer;
}

- (void)seedRecentDownloads {
    std::string dl = novadesk::default_downloads_dir();
    std::error_code ec;
    if (!std::filesystem::is_directory(dl, ec)) {
        [self rebuildTransfersList];
        return;
    }

    struct DiskItem {
        std::string name;
        std::string full;
        uint64_t size;
        std::filesystem::file_time_type mtime;
    };
    std::vector<DiskItem> items;
    for (const auto& entry : std::filesystem::directory_iterator(dl, ec)) {
        if (!entry.is_regular_file(ec)) continue;
        std::string nm = entry.path().filename().string();
        if (nm.empty() || nm[0] == '.') continue;
        uint64_t sz = entry.file_size(ec);
        auto mt = entry.last_write_time(ec);
        items.push_back(DiskItem{nm, entry.path().string(), sz, mt});
    }
    std::sort(items.begin(), items.end(), [](const DiskItem& a, const DiskItem& b) {
        return a.mtime > b.mtime;
    });

    {
        std::lock_guard<std::mutex> lk(_transfersMu);
        size_t limit = std::min<size_t>(items.size(), 3);
        for (size_t i = 0; i < limit; ++i) {
            NDTransferRecord tr;
            tr.transferId = static_cast<uint32_t>(i + 1);
            tr.filename = items[i].name;
            tr.fullPath = items[i].full;
            tr.incoming = true;
            tr.bytesDone = items[i].size;
            tr.totalBytes = items[i].size;
            tr.completed = true;
            _transfers.push_back(std::move(tr));
        }
    }
    [self rebuildTransfersList];
}

- (void)upsertTransferId:(uint32_t)tid
                filename:(NSString*)fname
                fullPath:(NSString*)fullPath
                incoming:(BOOL)incoming
               bytesDone:(uint64_t)done
              totalBytes:(uint64_t)total
               completed:(BOOL)completed
                  failed:(BOOL)failed {
    std::string fn = fname ? fname.UTF8String : "file";
    std::string fp = fullPath ? fullPath.UTF8String : "";
    auto now = std::chrono::steady_clock::now();
    {
        std::lock_guard<std::mutex> lk(_transfersMu);
        bool updated = false;
        for (auto& r : _transfers) {
            if (r.transferId == tid && r.incoming == (incoming != NO) && !r.completed && !r.failed) {
                if (!fn.empty()) r.filename = fn;
                if (!fp.empty()) r.fullPath = fp;
                r.bytesDone = done;
                if (total > 0) r.totalBytes = total;
                r.completed = (completed != NO);
                r.failed = (failed != NO);
                double dt = std::chrono::duration<double>(now - r.lastTs).count();
                if (dt >= 0.2 && done >= r.lastBytes) {
                    r.speedMBps = (static_cast<double>(done - r.lastBytes) / (1024.0 * 1024.0)) / dt;
                    r.lastTs = now;
                    r.lastBytes = done;
                }
                updated = true;
                break;
            }
        }
        if (!updated) {
            NDTransferRecord nr;
            nr.transferId = tid;
            nr.filename = fn.empty() ? "file" : fn;
            nr.fullPath = fp;
            nr.incoming = (incoming != NO);
            nr.bytesDone = done;
            nr.totalBytes = total;
            nr.completed = (completed != NO);
            nr.failed = (failed != NO);
            nr.lastTs = now;
            nr.lastBytes = done;
            _transfers.insert(_transfers.begin(), std::move(nr));
            if (_transfers.size() > 12) _transfers.resize(12);
        }
    }
    [self rebuildTransfersList];
}

- (void)rebuildTransfersList {
    for (NSView* v in [_transfersStack.arrangedSubviews copy]) {
        [_transfersStack removeArrangedSubview:v];
        [v removeFromSuperview];
    }

    std::vector<NDTransferRecord> copy;
    {
        std::lock_guard<std::mutex> lk(_transfersMu);
        copy = _transfers;
    }

    NSInteger activeCount = 0;
    for (const auto& t : copy) {
        if (!t.completed && !t.failed) activeCount++;
    }
    _navTransfers.badgeCount = (activeCount > 0) ? activeCount : static_cast<NSInteger>(std::min<size_t>(copy.size(), 99));

    if (copy.empty()) {
        NSTextField* empty = [NSTextField labelWithString:@"No recent transfers yet.\nReceived files appear here automatically."];
        empty.font = [NSFont systemFontOfSize:11.5];
        empty.textColor = kTextMuted();
        empty.alignment = NSTextAlignmentLeft;
        empty.lineBreakMode = NSLineBreakByWordWrapping;
        empty.maximumNumberOfLines = 3;
        empty.preferredMaxLayoutWidth = 256;
        [_transfersStack addArrangedSubview:empty];
        [empty.leadingAnchor constraintEqualToAnchor:_transfersStack.leadingAnchor].active = YES;
        return;
    }

    for (size_t i = 0; i < copy.size(); ++i) {
        const auto& t = copy[i];
        NSBox* card = [self makeCardBoxWithBg:kBgSurface() radius:10.0 borderColor:kBorderHair(0.08)];
        NSView* cv = card.contentView;

        NSTextField* arrow = [NSTextField labelWithString:(t.incoming ? @"↓" : @"↑")];
        arrow.font = [NSFont systemFontOfSize:12 weight:NSFontWeightBold];
        arrow.textColor = t.incoming ? kTextSec() : kEmerald();
        arrow.translatesAutoresizingMaskIntoConstraints = NO;
        [arrow setContentCompressionResistancePriority:NSLayoutPriorityRequired
                                        forOrientation:NSLayoutConstraintOrientationHorizontal];

        NSTextField* fname = [NSTextField labelWithString:safeNSString(t.filename)];
        fname.font = [NSFont systemFontOfSize:12 weight:NSFontWeightSemibold];
        fname.textColor = kTextBody();
        fname.lineBreakMode = NSLineBreakByTruncatingMiddle;
        fname.translatesAutoresizingMaskIntoConstraints = NO;
        [fname setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow
                                        forOrientation:NSLayoutConstraintOrientationHorizontal];

        NSString* speedStr = (!t.completed && !t.failed && t.speedMBps > 0.05)
            ? [NSString stringWithFormat:@"%.1f MB/s", t.speedMBps]
            : formatByteCount(t.totalBytes);
        NSTextField* speed = [NSTextField labelWithString:speedStr];
        speed.font = [NSFont monospacedDigitSystemFontOfSize:10.5 weight:NSFontWeightRegular];
        speed.textColor = kTextSec();
        speed.translatesAutoresizingMaskIntoConstraints = NO;
        [speed setContentCompressionResistancePriority:NSLayoutPriorityRequired
                                        forOrientation:NSLayoutConstraintOrientationHorizontal];

        double frac = t.completed ? 1.0 : ((t.totalBytes > 0) ? static_cast<double>(t.bytesDone) / static_cast<double>(t.totalBytes) : 0.0);
        frac = std::clamp(frac, 0.0, 1.0);
        NDProgressBarView* pb = [[NDProgressBarView alloc] initWithFrame:NSZeroRect];
        pb.fraction = frac;

        NSImageView* checkIcon = nil;
        NSTextField* status = nil;
        if (t.failed) {
            status = [NSTextField labelWithString:@"Transfer failed"];
            status.textColor = kFailRed();
            status.font = [NSFont systemFontOfSize:11 weight:NSFontWeightSemibold];
        } else if (t.completed) {
            checkIcon = [[NSImageView alloc] init];
            if (@available(macOS 11.0, *)) {
                checkIcon.image = [NSImage imageWithSystemSymbolName:@"checkmark.circle.fill"
                                            accessibilityDescription:@"Verified"];
                checkIcon.symbolConfiguration = [NSImageSymbolConfiguration configurationWithPointSize:12 weight:NSFontWeightMedium];
            }
            if (@available(macOS 10.14, *)) {
                checkIcon.contentTintColor = kEmerald();
            }
            checkIcon.translatesAutoresizingMaskIntoConstraints = NO;
            [cv addSubview:checkIcon];

            status = [NSTextField labelWithString:@"100% Verified"];
            status.textColor = kTextSec();
            status.font = [NSFont systemFontOfSize:11 weight:NSFontWeightMedium];
        } else {
            status = [NSTextField labelWithString:[NSString stringWithFormat:@"%.0f%% · SHA-256", frac * 100.0]];
            status.textColor = kTextMuted();
            status.font = [NSFont systemFontOfSize:11];
        }
        status.lineBreakMode = NSLineBreakByTruncatingTail;
        status.translatesAutoresizingMaskIntoConstraints = NO;
        [status setContentCompressionResistancePriority:NSLayoutPriorityDefaultLow
                                         forOrientation:NSLayoutConstraintOrientationHorizontal];

        [cv addSubview:arrow];
        [cv addSubview:fname];
        [cv addSubview:speed];
        [cv addSubview:pb];
        [cv addSubview:status];

        NDPillButton* openBtn = nil;
        if (t.completed) {
            openBtn = [NDPillButton buttonWithTitle:@"Open"
                                             symbol:nil
                                              style:NDButtonStyleSecondaryDark
                                             target:self
                                             action:@selector(openTransferFolderClicked:)];
            openBtn.tag = static_cast<NSInteger>(i);
            openBtn.font = [NSFont systemFontOfSize:10.5 weight:NSFontWeightSemibold];
            openBtn.toolTip = @"Reveal file in Finder";
            openBtn.translatesAutoresizingMaskIntoConstraints = NO;
            [cv addSubview:openBtn];
        }

        NSMutableArray<NSLayoutConstraint*>* tcons = [NSMutableArray arrayWithArray:@[
            [arrow.topAnchor constraintEqualToAnchor:cv.topAnchor constant:9],
            [arrow.leadingAnchor constraintEqualToAnchor:cv.leadingAnchor constant:10],

            [fname.centerYAnchor constraintEqualToAnchor:arrow.centerYAnchor],
            [fname.leadingAnchor constraintEqualToAnchor:arrow.trailingAnchor constant:6],
            [fname.trailingAnchor constraintLessThanOrEqualToAnchor:speed.leadingAnchor constant:-6],

            [speed.centerYAnchor constraintEqualToAnchor:arrow.centerYAnchor],
            [speed.trailingAnchor constraintEqualToAnchor:cv.trailingAnchor constant:-10],

            [pb.topAnchor constraintEqualToAnchor:arrow.bottomAnchor constant:7],
            [pb.leadingAnchor constraintEqualToAnchor:cv.leadingAnchor constant:10],
            [pb.trailingAnchor constraintEqualToAnchor:cv.trailingAnchor constant:-10],

            [status.topAnchor constraintEqualToAnchor:pb.bottomAnchor constant:7],
            [status.bottomAnchor constraintEqualToAnchor:cv.bottomAnchor constant:-9]
        ]];

        if (checkIcon) {
            [tcons addObjectsFromArray:@[
                [checkIcon.leadingAnchor constraintEqualToAnchor:cv.leadingAnchor constant:10],
                [checkIcon.centerYAnchor constraintEqualToAnchor:status.centerYAnchor],
                [checkIcon.widthAnchor constraintEqualToConstant:13],
                [checkIcon.heightAnchor constraintEqualToConstant:13],
                [status.leadingAnchor constraintEqualToAnchor:checkIcon.trailingAnchor constant:5]
            ]];
        } else {
            [tcons addObject:[status.leadingAnchor constraintEqualToAnchor:cv.leadingAnchor constant:10]];
        }

        if (openBtn) {
            [tcons addObjectsFromArray:@[
                [openBtn.centerYAnchor constraintEqualToAnchor:status.centerYAnchor],
                [openBtn.trailingAnchor constraintEqualToAnchor:cv.trailingAnchor constant:-10],
                [openBtn.widthAnchor constraintEqualToConstant:52],
                [openBtn.heightAnchor constraintEqualToConstant:22],
                [status.trailingAnchor constraintLessThanOrEqualToAnchor:openBtn.leadingAnchor constant:-6]
            ]];
        } else {
            [tcons addObject:[status.trailingAnchor constraintLessThanOrEqualToAnchor:cv.trailingAnchor constant:-10]];
        }
        [NSLayoutConstraint activateConstraints:tcons];

        [_transfersStack addArrangedSubview:card];
        [card.widthAnchor constraintEqualToAnchor:_transfersStack.widthAnchor].active = YES;
    }
}

// ============================================================================
// Navigation, Drawer & Actions
// ============================================================================
- (void)selectPage:(NSInteger)idx {
    _pageDevices.hidden = (idx != 0);
    _pageHost.hidden = (idx != 1);
    _pageRelay.hidden = (idx != 2);
    _pageSettings.hidden = (idx != 3);
    _navDevices.navActive = (idx == 0);
    _navHost.navActive = (idx == 1);
    _navRelay.navActive = (idx == 2);
    _navSettings.navActive = (idx == 3);
    if (idx == 1) [self refreshHostPermissionsUI];
}

- (void)navClicked:(NSButton*)sender {
    [_mainWindow makeFirstResponder:nil];
    [self selectPage:sender.tag];
}

- (void)toggleDrawerClicked:(id)sender {
    (void)sender;
    _drawerVisible = !_drawerVisible;
    _fileDrawer.hidden = !_drawerVisible;
    _drawerWidthConstraint.constant = _drawerVisible ? 292.0 : 0.0;
    _navTransfers.drawerOpen = _drawerVisible;
}

- (void)hideDrawerClicked:(id)sender {
    (void)sender;
    _drawerVisible = NO;
    _fileDrawer.hidden = YES;
    _drawerWidthConstraint.constant = 0.0;
    _navTransfers.drawerOpen = NO;
}

- (void)openDownloadsFolderClicked:(id)sender {
    (void)sender;
    NSString* dl = safeNSString(novadesk::default_downloads_dir());
    [[NSWorkspace sharedWorkspace] openURL:[NSURL fileURLWithPath:dl]];
}

- (void)openTransferFolderClicked:(NSButton*)sender {
    std::string target;
    {
        std::lock_guard<std::mutex> lk(_transfersMu);
        NSInteger idx = sender.tag;
        if (idx >= 0 && static_cast<size_t>(idx) < _transfers.size()) {
            target = _transfers[static_cast<size_t>(idx)].fullPath;
        }
    }
    if (target.empty()) target = novadesk::default_downloads_dir();
    std::error_code ec;
    if (std::filesystem::is_regular_file(target, ec)) {
        NSURL* fileUrl = [NSURL fileURLWithPath:safeNSString(target)];
        [[NSWorkspace sharedWorkspace] activateFileViewerSelectingURLs:@[fileUrl]];
    } else {
        std::string dir = std::filesystem::is_directory(target, ec) ? target : novadesk::default_downloads_dir();
        [[NSWorkspace sharedWorkspace] openURL:[NSURL fileURLWithPath:safeNSString(dir)]];
    }
}

- (void)chooseFilesToSendFromDrawer {
    NSOpenPanel* panel = [NSOpenPanel openPanel];
    panel.canChooseFiles = YES;
    panel.canChooseDirectories = NO;
    panel.allowsMultipleSelection = YES;
    panel.prompt = @"Send";
    [panel beginSheetModalForWindow:_mainWindow completionHandler:^(NSModalResponse resp) {
        if (resp == NSModalResponseOK) {
            for (NSURL* u in panel.URLs) {
                if (u.path.length > 0) [self sendLocalPathFromDrawer:u.path];
            }
        }
    }];
}

- (void)sendLocalPathFromDrawer:(NSString*)path {
    if (path.length == 0) return;
    _drawerHintLabel.hidden = NO;
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path.UTF8String, ec)) {
        _drawerHintLabel.stringValue = @"Select a regular file to send.";
        return;
    }
    if (_activeStream) {
        [_activeStream sendLocalFile:path];
        _drawerHintLabel.stringValue = @"Sending file to remote session...";
    } else if (_hostEngine && _hostEngine->is_running() && _hostEngine->stats().client_connected) {
        if (_hostEngine->send_file_to_client(path.UTF8String)) {
            _drawerHintLabel.stringValue = @"Sending file over E2EE channel...";
        } else {
            _drawerHintLabel.stringValue = @"Failed to send file to client.";
        }
    } else {
        _drawerHintLabel.stringValue = @"Connect or start a session first to send files.";
    }
}

- (void)sidebarQuitClicked:(id)sender {
    (void)sender;
    if (_hostEngine && _hostEngine->is_running()) {
        [_hostStatusTimer invalidate];
        _hostStatusTimer = nil;
        _hostEngine->stop();
        _hostEngine.reset();
    }
    [NSApp terminate:nil];
}

// ============================================================================
// Preferences Load / Save (100% compatible keys)
// ============================================================================
- (void)loadSavedPrefs {
    NSUserDefaults* ud = [NSUserDefaults standardUserDefaults];
    NSString* lastIp = [ud stringForKey:@"last_host_ip"];
    NSString* lastPort = [ud stringForKey:@"last_host_port"];
    if (lastIp.length > 0) _ipField.stringValue = lastIp;
    if (lastPort.length > 0) _portField.stringValue = lastPort;

    if ([ud objectForKey:@"pref_preset"]) {
        NSInteger p = [ud integerForKey:@"pref_preset"];
        if (p >= 0 && p < _presetPopup.numberOfItems) [_presetPopup selectItemAtIndex:p];
    }
    if ([ud objectForKey:@"pref_codec"]) {
        NSInteger c = [ud integerForKey:@"pref_codec"];
        if (c >= 0 && c < _codecPopup.numberOfItems) [_codecPopup selectItemAtIndex:c];
    }
    if ([ud objectForKey:@"pref_fps_idx"]) {
        NSInteger f = [ud integerForKey:@"pref_fps_idx"];
        if (f >= 0 && f < _fpsPopup.numberOfItems) [_fpsPopup selectItemAtIndex:f];
    }
    if ([ud objectForKey:@"pref_fec"]) {
        NSInteger f = [ud integerForKey:@"pref_fec"];
        if (f >= 0 && f < _fecPopup.numberOfItems) [_fecPopup selectItemAtIndex:f];
    }
    if ([ud objectForKey:@"pref_bitrate_mbps"]) {
        int br = static_cast<int>([ud integerForKey:@"pref_bitrate_mbps"]);
        br = std::clamp(br, 2, 150);
        _bitrateSlider.intValue = br;
        _bitrateLabel.stringValue = [NSString stringWithFormat:@"Default Bitrate: %d Mbps", br];
    }
    if ([ud objectForKey:@"pref_audio_enabled"]) {
        _audioCheck.state = [ud boolForKey:@"pref_audio_enabled"] ? NSControlStateValueOn : NSControlStateValueOff;
    }
    if ([ud objectForKey:@"pref_mute_host"]) {
        _muteHostCheck.state = [ud boolForKey:@"pref_mute_host"] ? NSControlStateValueOn : NSControlStateValueOff;
    }
    if ([ud objectForKey:@"pref_chroma_444"]) {
        _chroma444Check.state = [ud boolForKey:@"pref_chroma_444"] ? NSControlStateValueOn : NSControlStateValueOff;
    }
    if ([ud objectForKey:@"pref_hdr10"]) {
        _hdr10Check.state = [ud boolForKey:@"pref_hdr10"] ? NSControlStateValueOn : NSControlStateValueOff;
    }
    if ([ud objectForKey:@"pref_cmd_to_ctrl"]) {
        _cmdCtrlCheck.state = [ud boolForKey:@"pref_cmd_to_ctrl"] ? NSControlStateValueOn : NSControlStateValueOff;
    }
    if ([ud objectForKey:@"pref_match_res"]) {
        _matchResCheck.state = [ud boolForKey:@"pref_match_res"] ? NSControlStateValueOn : NSControlStateValueOff;
    }
    if ([ud objectForKey:@"pref_res_preset_v3"]) {
        NSInteger rp = [ud integerForKey:@"pref_res_preset_v3"];
        if (rp >= 0 && rp < _resScalePopup.numberOfItems) [_resScalePopup selectItemAtIndex:rp];
    } else if ([ud objectForKey:@"pref_res_mode"]) {
        NSInteger rm = [ud integerForKey:@"pref_res_mode"];
        NSInteger migrated = (rm == 2) ? 14 : ((rm == 1) ? 1 : 0);
        if (migrated >= 0 && migrated < _resScalePopup.numberOfItems) [_resScalePopup selectItemAtIndex:migrated];
    }
    if ([ud objectForKey:@"pref_custom_w"] && [ud objectForKey:@"pref_custom_h"]) {
        uint16_t cw = static_cast<uint16_t>(std::clamp<NSInteger>([ud integerForKey:@"pref_custom_w"], 640, 4096));
        uint16_t ch = static_cast<uint16_t>(std::clamp<NSInteger>([ud integerForKey:@"pref_custom_h"], 480, 2160));
        novadesk::sanitize_stream_resolution(cw, ch);
        if (cw > 0) _customWField.stringValue = [NSString stringWithFormat:@"%u", cw];
        if (ch > 0) _customHField.stringValue = [NSString stringWithFormat:@"%u", ch];
    }
    if ([ud objectForKey:@"pref_vdisp_mode_v2"]) {
        NSInteger mode = [ud integerForKey:@"pref_vdisp_mode_v2"];
        NSInteger idx = 0; // default: Solo (2)
        if (mode == 1) idx = 1;      // Extend
        else if (mode == 0) idx = 2; // Physical
        if (idx < _vdispModePopup.numberOfItems) [_vdispModePopup selectItemAtIndex:idx];
    }
    _resScalePopup.enabled = (_matchResCheck.state == NSControlStateValueOn);
    _customResRow.hidden = !(_matchResCheck.state == NSControlStateValueOn && _resScalePopup.indexOfSelectedItem == 15);
    [self syncHubPresetTiles];
}

- (void)saveStreamPrefs {
    NSUserDefaults* ud = [NSUserDefaults standardUserDefaults];
    [ud setInteger:_presetPopup.indexOfSelectedItem forKey:@"pref_preset"];
    [ud setInteger:_codecPopup.indexOfSelectedItem forKey:@"pref_codec"];
    [ud setInteger:_fpsPopup.indexOfSelectedItem forKey:@"pref_fps_idx"];
    [ud setInteger:_fecPopup.indexOfSelectedItem forKey:@"pref_fec"];
    [ud setInteger:_bitrateSlider.intValue forKey:@"pref_bitrate_mbps"];
    [ud setBool:(_audioCheck.state == NSControlStateValueOn) forKey:@"pref_audio_enabled"];
    [ud setBool:(_muteHostCheck.state == NSControlStateValueOn) forKey:@"pref_mute_host"];
    [ud setBool:(_chroma444Check.state == NSControlStateValueOn) forKey:@"pref_chroma_444"];
    [ud setBool:(_hdr10Check.state == NSControlStateValueOn) forKey:@"pref_hdr10"];
    [ud setBool:(_cmdCtrlCheck.state == NSControlStateValueOn) forKey:@"pref_cmd_to_ctrl"];
    [ud setBool:(_matchResCheck.state == NSControlStateValueOn) forKey:@"pref_match_res"];
    [ud setInteger:_resScalePopup.indexOfSelectedItem forKey:@"pref_res_preset_v3"];
    int cwRaw = std::max(0, _customWField ? _customWField.intValue : 1920);
    int chRaw = std::max(0, _customHField ? _customHField.intValue : 1200);
    if (cwRaw > 0 && chRaw > 0) {
        uint16_t cw = static_cast<uint16_t>(std::clamp(cwRaw, 1, 65535));
        uint16_t ch = static_cast<uint16_t>(std::clamp(chRaw, 1, 65535));
        novadesk::sanitize_stream_resolution(cw, ch);
        [ud setInteger:cw forKey:@"pref_custom_w"];
        [ud setInteger:ch forKey:@"pref_custom_h"];
    }
    NSInteger vidx = _vdispModePopup.indexOfSelectedItem;
    NSInteger mode = (vidx == 1) ? 1 : ((vidx == 2) ? 0 : 2);
    [ud setInteger:mode forKey:@"pref_vdisp_mode_v2"];
}

- (void)saveLastHost:(NSString*)ip port:(NSString*)port {
    NSUserDefaults* ud = [NSUserDefaults standardUserDefaults];
    [ud setObject:ip forKey:@"last_host_ip"];
    [ud setObject:port forKey:@"last_host_port"];
}

// ============================================================================
// Devices Actions
// ============================================================================
- (void)gridConnectClicked:(NSButton*)sender {
    NSInteger idx = sender.tag;
    if (idx < 0 || static_cast<size_t>(idx) >= _displayDevices.size()) return;
    const auto d = _displayDevices[static_cast<size_t>(idx)];
    NSString* ip = safeNSString(d.ip);
    _ipField.stringValue = ip;
    _portField.stringValue = [NSString stringWithFormat:@"%u", d.port];

    if (d.paired && !d.token.empty()) {
        [self connectToHostIP:ip
                         port:d.port
                          pin:@""
                 trustedToken:safeNSString(d.token)];
    } else {
        [self setQuickConnectVisible:YES];
        [_mainWindow makeFirstResponder:_pinField];
        _statusLabel.stringValue = [NSString stringWithFormat:@"Enter 6-digit PIN once to pair %@.",
                                    safeNSString(d.hostname)];
    }
}

- (void)gridFilesClicked:(NSButton*)sender {
    NSInteger idx = sender.tag;
    if (idx < 0 || static_cast<size_t>(idx) >= _displayDevices.size()) return;
    const auto d = _displayDevices[static_cast<size_t>(idx)];
    NSString* ip = safeNSString(d.ip);
    _ipField.stringValue = ip;
    _portField.stringValue = [NSString stringWithFormat:@"%u", d.port];

    if (d.paired && !d.token.empty()) {
        [self openFilesForHostIP:ip
                            port:d.port
                             pin:@""
                    trustedToken:safeNSString(d.token)];
    } else {
        [self setQuickConnectVisible:YES];
        [_mainWindow makeFirstResponder:_pinField];
        _statusLabel.stringValue = [NSString stringWithFormat:@"Enter 6-digit PIN to open encrypted files on %@.",
                                    safeNSString(d.hostname)];
    }
}

- (void)gridWakeClicked:(NSButton*)sender {
    NSInteger idx = sender.tag;
    if (idx < 0 || static_cast<size_t>(idx) >= _displayDevices.size()) return;
    const auto d = _displayDevices[static_cast<size_t>(idx)];
    if (d.mac_address.empty()) {
        _statusLabel.stringValue = @"No MAC address saved for Wake-on-LAN.";
        return;
    }
    BOOL ok = novadesk::send_wake_on_lan(d.mac_address);
    NSString* msg = ok
        ? [NSString stringWithFormat:@"Wake-on-LAN magic packet sent to %@ (%@)",
           safeNSString(d.hostname), safeNSString(d.mac_address)]
        : @"Failed to send Wake-on-LAN packet.";
    if (_statusLabel) _statusLabel.stringValue = msg;
    if (_bottomBarLabel) _bottomBarLabel.stringValue = msg;
}

- (void)gridUnpairClicked:(NSButton*)sender {
    NSInteger idx = sender.tag;
    if (idx < 0 || static_cast<size_t>(idx) >= _displayDevices.size()) return;
    const auto d = _displayDevices[static_cast<size_t>(idx)];
    if (!d.host_id.empty()) {
        novadesk::remove_saved_device(d.host_id);
    }
    [self rebuildDeviceCardsForce:YES];
    [self updatePairedCountLabel];
    _statusLabel.stringValue = @"Device unpaired. PIN will be requested on next connection.";
}

- (void)deviceCardClicked:(NSButton*)sender {
    [self gridConnectClicked:sender];
}

- (void)savedConnectClicked:(NSButton*)sender {
    [self gridConnectClicked:sender];
}

- (void)savedFilesClicked:(NSButton*)sender {
    [self gridFilesClicked:sender];
}

- (void)savedUnpairClicked:(NSButton*)sender {
    [self gridUnpairClicked:sender];
}

- (void)scanClicked:(id)sender {
    (void)sender;
    _scanner.send_probe();
}

- (void)presetChanged:(id)sender {
    (void)sender;
    NSInteger pidx = _presetPopup.indexOfSelectedItem;
    if (pidx > 0) {
        novadesk::StreamConfig tmp{};
        novadesk::StreamPreset pr = novadesk::StreamPreset::CUSTOM;
        if (pidx == 1) pr = novadesk::StreamPreset::DESKTOP_444;
        else if (pidx == 2) pr = novadesk::StreamPreset::GAMING_ULL;
        else if (pidx == 3) pr = novadesk::StreamPreset::CINEMA_4K_HDR;
        else if (pidx == 4) pr = novadesk::StreamPreset::WAN_SAVER;
        novadesk::apply_stream_preset(tmp, pr);

        NSInteger ci = (tmp.video_codec == novadesk::VideoCodec::AV1) ? 2 :
                       ((tmp.video_codec == novadesk::VideoCodec::HEVC) ? 1 : 0);
        [_codecPopup selectItemAtIndex:ci];
        NSInteger fi = (tmp.target_fps >= 100) ? 3 :
                       (tmp.target_fps >= 70 ? 2 : (tmp.target_fps >= 50 ? 1 : 0));
        [_fpsPopup selectItemAtIndex:fi];
        int br = std::clamp<int>(static_cast<int>(tmp.bitrate_kbps / 1000), 2, 150);
        _bitrateSlider.intValue = br;
        _bitrateLabel.stringValue = [NSString stringWithFormat:@"Default Bitrate: %d Mbps", br];
        _chroma444Check.state = (tmp.chroma == novadesk::ChromaFormat::YUV444) ? NSControlStateValueOn : NSControlStateValueOff;
        _hdr10Check.state = (tmp.color_depth == novadesk::ColorDepth::BIT10_HDR) ? NSControlStateValueOn : NSControlStateValueOff;
        NSInteger fci = (tmp.fec_mode == novadesk::FecMode::OFF) ? 1 :
                        ((tmp.fec_mode == novadesk::FecMode::STRONG) ? 2 : 0);
        [_fecPopup selectItemAtIndex:fci];
    }
    [self saveStreamPrefs];
    [self syncHubPresetTiles];
}

- (void)streamPrefChanged:(id)sender {
    (void)sender;
    _resScalePopup.enabled = (_matchResCheck.state == NSControlStateValueOn);
    _customResRow.hidden = !(_matchResCheck.state == NSControlStateValueOn && _resScalePopup.indexOfSelectedItem == 15);
    [self saveStreamPrefs];
    [self syncHubPresetTiles];
}

- (void)bitrateChanged:(id)sender {
    (void)sender;
    _bitrateLabel.stringValue = [NSString stringWithFormat:@"Default Bitrate: %d Mbps", _bitrateSlider.intValue];
    [self saveStreamPrefs];
    [self syncHubPresetTiles];
}

- (novadesk::MacConnectOptions)currentOptionsWithIP:(NSString*)ip
                                               port:(uint16_t)port
                                                pin:(NSString*)pin
                                       trustedToken:(NSString*)token {
    novadesk::MacConnectOptions opts;
    opts.host = ip.UTF8String;
    opts.port = port;
    opts.pin = pin ? pin.UTF8String : "";
    opts.client_id = novadesk::load_or_create_client_id();
    opts.trusted_token = token ? token.UTF8String : "";
    opts.request_pair = true;

    NSString* trimHost = [ip stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
    NSString* relaySpec = _relayServerField
        ? [_relayServerField.stringValue stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]]
        : @"";
    if (relaySpec.length > 0 && trimHost.length >= 3) {
        NSString* up = [trimHost uppercaseString];
        if ([up hasPrefix:@"RD-"]) {
            novadesk::parse_host_port(relaySpec.UTF8String, novadesk::kRelayTcpPort,
                                      opts.relay_server, opts.relay_port);
            opts.remote_id = trimHost.UTF8String;
        }
    }

    int fpsVals[4] = {30, 60, 75, 120};
    NSInteger fidx = _fpsPopup.indexOfSelectedItem;
    opts.stream.target_fps = static_cast<uint16_t>(fpsVals[(fidx >= 0 && fidx < 4) ? fidx : 1]);
    opts.stream.bitrate_kbps = static_cast<uint32_t>(_bitrateSlider.intValue * 1000);
    NSInteger cidx = _codecPopup.indexOfSelectedItem;
    if (cidx == 2) opts.stream.video_codec = novadesk::VideoCodec::AV1;
    else if (cidx == 1) opts.stream.video_codec = novadesk::VideoCodec::HEVC;
    else opts.stream.video_codec = novadesk::VideoCodec::H264;
    opts.stream.audio_codec = novadesk::OpusAudioEncoder::is_compiled()
                                  ? novadesk::AudioCodec::OPUS
                                  : novadesk::AudioCodec::IMA_ADPCM;
    opts.stream.audio_enabled = (_audioCheck.state == NSControlStateValueOn) ? 1 : 0;
    opts.stream.mute_host_audio = (_muteHostCheck && _muteHostCheck.state == NSControlStateValueOn) ? 1 : 0;
    opts.stream.chroma = (_chroma444Check && _chroma444Check.state == NSControlStateValueOn)
                             ? novadesk::ChromaFormat::YUV444
                             : novadesk::ChromaFormat::YUV420;
    opts.stream.color_depth = (_hdr10Check && _hdr10Check.state == NSControlStateValueOn)
                                  ? novadesk::ColorDepth::BIT10_HDR
                                  : novadesk::ColorDepth::BIT8_SDR;
    NSInteger fci = _fecPopup ? _fecPopup.indexOfSelectedItem : 0;
    opts.stream.fec_mode = (fci == 1) ? novadesk::FecMode::OFF
                                      : ((fci == 2) ? novadesk::FecMode::STRONG : novadesk::FecMode::AUTO);
    opts.stream.audio_bitrate_kbps = 128;
    opts.stream.abr_enabled = 1;
    opts.stream.low_latency_mode = 1;

    NSInteger vidx = _vdispModePopup ? _vdispModePopup.indexOfSelectedItem : 0;
    if (vidx == 1) opts.stream.virtual_display_mode = 1;      // Virtual Extend
    else if (vidx == 2) opts.stream.virtual_display_mode = 0; // Physical Only
    else opts.stream.virtual_display_mode = 2;                // Virtual Solo (default)

    static constexpr uint16_t kPresetRes[12][2] = {
        {1280, 800},
        {1440, 900},
        {1600, 1000},
        {1680, 1050},
        {1920, 1080},
        {1920, 1200},
        {2048, 1280},
        {2560, 1440},
        {2560, 1600},
        {2880, 1800},
        {3440, 1440},
        {3840, 2160},
    };
    NSInteger rmode = _resScalePopup.indexOfSelectedItem;
    if (_matchResCheck.state == NSControlStateValueOn && rmode != 14) {
        if (rmode == 0 || rmode == 1) {
            NSScreen* scr = _mainWindow.screen ?: [NSScreen mainScreen];
            if (scr) {
                CGSize sz = scr.frame.size;
                CGFloat scale = (rmode == 1) ? std::max<CGFloat>(1.0, scr.backingScaleFactor) : 1.0;
                uint16_t w = static_cast<uint16_t>(std::clamp<int>(static_cast<int>(sz.width * scale), 640, 4096));
                uint16_t h = static_cast<uint16_t>(std::clamp<int>(static_cast<int>(sz.height * scale), 480, 2160));
                novadesk::sanitize_stream_resolution(w, h);
                opts.stream.desired_width = w;
                opts.stream.desired_height = h;
            }
        } else if (rmode >= 2 && rmode <= 13) {
            opts.stream.desired_width = kPresetRes[rmode - 2][0];
            opts.stream.desired_height = kPresetRes[rmode - 2][1];
        } else if (rmode == 15) {
            int cwRaw = std::max(0, _customWField ? _customWField.intValue : 1920);
            int chRaw = std::max(0, _customHField ? _customHField.intValue : 1200);
            uint16_t w = (cwRaw > 0 && chRaw > 0) ? static_cast<uint16_t>(std::clamp(cwRaw, 1, 65535)) : 1920;
            uint16_t h = (cwRaw > 0 && chRaw > 0) ? static_cast<uint16_t>(std::clamp(chRaw, 1, 65535)) : 1200;
            novadesk::sanitize_stream_resolution(w, h);
            opts.stream.desired_width = w;
            opts.stream.desired_height = h;
        }
    }

    opts.map_cmd_to_ctrl = (_cmdCtrlCheck.state == NSControlStateValueOn);
    return opts;
}

- (void)connectClicked:(id)sender {
    (void)sender;
    NSString* ip = _ipField.stringValue;
    NSString* pin = _pinField.stringValue;
    if (ip.length == 0) {
        _statusLabel.stringValue = @"Enter Host IP.";
        return;
    }
    NSString* tok = @"";
    if (pin.length == 0) {
        novadesk::SavedDevice saved;
        if (novadesk::find_saved_device(ip.UTF8String, saved)) {
            tok = safeNSString(saved.token);
        } else {
            _statusLabel.stringValue = @"Enter 6-digit PIN once to pair this device.";
            [_mainWindow makeFirstResponder:_pinField];
            return;
        }
    }
    uint16_t port = static_cast<uint16_t>(_portField.intValue > 0 ? _portField.intValue : 47989);
    [self connectToHostIP:ip port:port pin:pin trustedToken:tok];
}

- (void)connectToHostIP:(NSString*)ip port:(uint16_t)port pin:(NSString*)pin trustedToken:(NSString*)tok {
    if (!_connectBtn.enabled || ip.length == 0) return;
    if (_activeStream) {
        [_activeStream.window close];
        _activeStream = nil;
    }
    [self saveLastHost:ip port:[NSString stringWithFormat:@"%u", port]];

    _connectBtn.enabled = NO;
    [_spinner startAnimation:nil];
    _statusLabel.stringValue = tok.length > 0
        ? @"Connecting with trusted pairing (No PIN)..."
        : @"Pairing and connecting (X25519 + ChaCha20-Poly1305)...";

    novadesk::MacConnectOptions opts = [self currentOptionsWithIP:ip port:port pin:pin trustedToken:tok];
    __weak NDAppDelegate* weakSelf = self;
    NDStreamWindowController* ctrl = [[NDStreamWindowController alloc]
        initWithOptions:opts
               onClosed:^(NSString*) {
                   __strong NDAppDelegate* s = weakSelf;
                   if (!s) return;
                   s->_activeStream = nil;
                   s->_statusLabel.stringValue = @"Session closed cleanly.";
               }];
    ctrl.onDevicePaired = ^{
        __strong NDAppDelegate* s = weakSelf;
        if (s) [s rebuildDeviceCardsForce:YES];
    };
    ctrl.onThumbnailSaved = ^{
        __strong NDAppDelegate* s = weakSelf;
        if (s) [s rebuildDeviceCardsForce:YES];
    };
    ctrl.onTransferProgress = ^(uint32_t tid, NSString* fn, NSString* fp, BOOL inc,
                                uint64_t done, uint64_t tot, BOOL comp, BOOL fail) {
        __strong NDAppDelegate* s = weakSelf;
        if (s) {
            [s upsertTransferId:tid filename:fn fullPath:fp incoming:inc
                      bytesDone:done totalBytes:tot completed:comp failed:fail];
        }
    };

    _activeStream = ctrl;
    BOOL usedToken = (tok.length > 0);
    [ctrl connectAsyncWithCompletion:^(BOOL ok, NSString* err) {
        __strong NDAppDelegate* s = weakSelf;
        if (!s) return;
        s->_connectBtn.enabled = YES;
        [s->_spinner stopAnimation:nil];
        if (ok) {
            s->_statusLabel.stringValue = @"Streaming active (Ctrl+Opt+H hides pill, Ctrl+Opt+Q disconnects).";
        } else {
            s->_activeStream = nil;
            s->_statusLabel.stringValue = err ?: @"Connection failed.";
            if (usedToken && err && [err rangeOfString:@"PIN" options:NSCaseInsensitiveSearch].location != NSNotFound) {
                [s->_mainWindow makeFirstResponder:s->_pinField];
            }
        }
    }];
}

- (void)openStandaloneFiles:(id)sender {
    (void)sender;
    NSString* ip = _ipField.stringValue;
    NSString* pin = _pinField.stringValue;
    if (ip.length == 0) {
        _statusLabel.stringValue = @"Enter Host IP.";
        return;
    }
    NSString* tok = @"";
    if (pin.length == 0) {
        novadesk::SavedDevice saved;
        if (novadesk::find_saved_device(ip.UTF8String, saved)) {
            tok = safeNSString(saved.token);
        } else {
            _statusLabel.stringValue = @"Enter 6-digit PIN once to pair this device.";
            [_mainWindow makeFirstResponder:_pinField];
            return;
        }
    }
    uint16_t port = static_cast<uint16_t>(_portField.intValue > 0 ? _portField.intValue : 47989);
    [self openFilesForHostIP:ip port:port pin:pin trustedToken:tok];
}

- (void)openFilesForHostIP:(NSString*)ip port:(uint16_t)port pin:(NSString*)pin trustedToken:(NSString*)tok {
    if (!_filesBtn.enabled || ip.length == 0) return;
    if (_standaloneFM) {
        [_standaloneFM.window close];
        _standaloneFM = nil;
    }
    [self saveLastHost:ip port:[NSString stringWithFormat:@"%u", port]];

    _filesBtn.enabled = NO;
    [_spinner startAnimation:nil];
    _statusLabel.stringValue = @"Opening encrypted File Manager...";

    NDFileManagerWindowController* fm = [[NDFileManagerWindowController alloc] initWithRemoteHostName:ip];
    __weak NDAppDelegate* weakSelf = self;
    fm.onClosed = ^{
        NDAppDelegate* s = weakSelf;
        if (s) s->_standaloneFM = nil;
    };
    fm.onDevicePaired = ^{
        NDAppDelegate* s = weakSelf;
        if (s) [s rebuildDeviceCards];
    };
    _standaloneFM = fm;
    BOOL usedToken = (tok.length > 0);
    [fm connectStandaloneHost:ip.UTF8String
                         port:port
                          pin:(pin ? pin.UTF8String : "")
                     clientId:novadesk::load_or_create_client_id()
                 trustedToken:(tok ? tok.UTF8String : "")
                   completion:^(BOOL ok, NSString* err) {
        __strong NDAppDelegate* s = weakSelf;
        if (!s) return;
        s->_filesBtn.enabled = YES;
        [s->_spinner stopAnimation:nil];
        if (ok) {
            s->_statusLabel.stringValue = @"Remote File Manager connected.";
        } else {
            s->_standaloneFM = nil;
            s->_statusLabel.stringValue = err ?: @"File Manager connection failed.";
            if (usedToken && err && [err rangeOfString:@"PIN" options:NSCaseInsensitiveSearch].location != NSNotFound) {
                [s->_mainWindow makeFirstResponder:s->_pinField];
            }
        }
    }];
}

// ============================================================================
// Host Actions & Telemetry
// ============================================================================
- (void)setPinKeycapsString:(NSString*)pin {
    _currentHostPin = [pin copy] ?: @"000000";
    for (NSArray<NSTextField*>* arr in @[_pinKeycaps ?: @[], _hubPinKeycaps ?: @[]]) {
        for (NSUInteger i = 0; i < arr.count; ++i) {
            arr[i].stringValue = (i < _currentHostPin.length)
                ? [_currentHostPin substringWithRange:NSMakeRange(i, 1)]
                : @"0";
        }
    }
}

- (void)setHostStatusPillOnline:(BOOL)online port:(uint16_t)port {
    NSColor* fill = online ? kEmeraldBg() : kBgPillVer();
    NSColor* bdr = online ? kEmeraldBdr() : kBorderHair(0.10);
    NSColor* fg = online ? kEmerald() : kTextSec();
    NSString* txt = online
        ? [NSString stringWithFormat:@"● Host Live :%u", port]
        : @"● Offline";
    if (_hostStatusPill && _hostStatusPillLabel) {
        _hostStatusPill.fillColor = fill;
        _hostStatusPill.borderColor = bdr;
        _hostStatusPillLabel.textColor = fg;
        _hostStatusPillLabel.stringValue = txt;
    }
    if (_hubHostPill && _hubHostPillLabel) {
        _hubHostPill.fillColor = fill;
        _hubHostPill.borderColor = bdr;
        _hubHostPillLabel.textColor = fg;
        _hubHostPillLabel.stringValue = txt;
    }
    if (_hubHostSwitch) {
        _hubHostSwitch.state = online ? NSControlStateValueOn : NSControlStateValueOff;
    }
}

- (void)updatePairedCountLabel {
    size_t cnt = _hostEngine ? _hostEngine->trusted_clients().size() : novadesk::list_trusted_clients().size();
    _hostPairedLabel.stringValue = [NSString stringWithFormat:@"%zu %s", cnt, cnt == 1 ? "paired device" : "paired devices"];
}

- (void)refreshHostPermissionsUI {
    BOOL hasScreen = CGPreflightScreenCaptureAccess();
    BOOL hasAx = AXIsProcessTrusted();
    _permScreenLabel.stringValue = hasScreen ? @"Granted" : @"Permission required";
    _permScreenLabel.textColor = hasScreen ? kEmerald() : kCoralEnd();
    _permScreenBtn.hidden = hasScreen;
    _permAxLabel.stringValue = hasAx ? @"Granted" : @"Required for remote input";
    _permAxLabel.textColor = hasAx ? kEmerald() : kTextMuted();
}

- (void)requestScreenPermClicked:(id)sender {
    (void)sender;
    CGRequestScreenCaptureAccess();
    [self refreshHostPermissionsUI];
}

- (void)copyHostPin:(id)sender {
    (void)sender;
    NSPasteboard* pb = [NSPasteboard generalPasteboard];
    [pb clearContents];
    [pb setString:(_currentHostPin ?: @"") forType:NSPasteboardTypeString];
}

- (void)regenerateHostPin:(id)sender {
    (void)sender;
    std::string newPin = novadesk::generate_random_pin();
    novadesk::save_host_pin(newPin);
    [self setPinKeycapsString:safeNSString(newPin)];
    if (_hostEngine && _hostEngine->is_running()) {
        _hostEngine->set_pin(newPin);
    }
}

- (void)revokeHostPaired:(id)sender {
    (void)sender;
    if (_hostEngine) _hostEngine->revoke_trusted_clients();
    else novadesk::clear_trusted_clients();
    [self updatePairedCountLabel];
    [self rebuildDeviceCards];
    if (!_hostEngine || !_hostEngine->is_running()) {
        _hostStatusLabel.stringValue = @"All paired devices revoked. Host Offline.";
    } else {
        [self updateHostStatusTimer];
    }
}

- (void)disconnectHostClientClicked:(id)sender {
    (void)sender;
    if (_hostEngine) _hostEngine->disconnect_client();
}

- (void)updateHostStatusTimer {
    if (!_hostEngine || !_hostEngine->is_running()) return;
    [self refreshHostPermissionsUI];
    [self updatePairedCountLabel];
    auto st = _hostEngine->stats();
    _hostDisconnectBtn.enabled = st.client_connected ? YES : NO;
    if (st.client_connected) {
        _hostStatusLabel.stringValue = [NSString stringWithFormat:@"%@  ·  %@",
                                        safeNSString(st.client_addr), safeNSString(st.encoder_name)];
        _hostMetricRes.stringValue = (st.width > 0 && st.height > 0)
            ? [NSString stringWithFormat:@"%ux%u", st.width, st.height]
            : @"Active";
        _hostMetricFps.stringValue = [NSString stringWithFormat:@"%u FPS", st.current_fps];
        _hostMetricEnc.stringValue = [NSString stringWithFormat:@"%.1f ms", st.encode_us / 1000.0];
        _hostMetricBw.stringValue = [NSString stringWithFormat:@"%.1f Mbps", st.bitrate_kbps / 1000.0];
        if (_hubTelemetryLabel) {
            _hubTelemetryLabel.stringValue = [NSString stringWithFormat:@"%u FPS · %.1f ms · %.1f Mbps",
                                              st.current_fps, st.encode_us / 1000.0, st.bitrate_kbps / 1000.0];
        }
        if (_hubSparkView && _hubEncHistory) {
            [_hubEncHistory addObject:@(std::max(0.2, st.encode_us / 1000.0))];
            if (_hubEncHistory.count > 24) [_hubEncHistory removeObjectAtIndex:0];
            _hubSparkView.samples = [_hubEncHistory copy];
        }
    } else {
        NSString* permHint = @"Waiting for incoming connection...";
        if (!CGPreflightScreenCaptureAccess()) {
            permHint = @"Waiting... (Needs Screen Recording permission in System Settings)";
        } else if (!AXIsProcessTrusted()) {
            permHint = @"Waiting... (Needs Accessibility permission for remote input)";
        }
        _hostStatusLabel.stringValue = permHint;
        _hostMetricRes.stringValue = @"Standby";
        _hostMetricFps.stringValue = @"—";
        _hostMetricEnc.stringValue = @"—";
        _hostMetricBw.stringValue = @"—";
        if (_hubTelemetryLabel) {
            _hubTelemetryLabel.stringValue = [NSString stringWithFormat:@"Host Live · Waiting (Port %u)",
                                              _activeHostPort ? _activeHostPort : novadesk::kControlPort];
        }
    }
}

- (void)toggleHostClicked:(id)sender {
    (void)sender;
    if (_hostEngine && _hostEngine->is_running()) {
        [_hostStatusTimer invalidate];
        _hostStatusTimer = nil;
        _hostEngine->stop();
        _hostEngine.reset();
        _activeHostPort = novadesk::kControlPort;
        _hostToggleBtn.pillStyle = NDButtonStylePrimaryCoral;
        _hostToggleBtn.title = @"Start Mac Host";
        [_hostToggleBtn setSymbol:@"play.fill"];
        _sidebarQuitBtn.toolTip = @"Quit RaguDesk";
        [self setHostStatusPillOnline:NO port:0];
        _hostDisconnectBtn.enabled = NO;
        _hostStatusLabel.stringValue = @"Host Offline.";
        _hostMetricRes.stringValue = @"Standby";
        _hostMetricFps.stringValue = @"—";
        _hostMetricEnc.stringValue = @"—";
        _hostMetricBw.stringValue = @"—";
        if (_hubTelemetryLabel) {
            _hubTelemetryLabel.stringValue = @"Standby · VideoToolbox Ready";
        }
        [self refreshTelemetryStrip];
        return;
    }

    if (!CGPreflightScreenCaptureAccess()) {
        CGRequestScreenCaptureAccess();
    }

    auto cap = std::make_unique<novadesk::MacScreenCapture>();
    auto enc = std::make_unique<novadesk::MacVTEncoder>();
    auto inp = std::make_unique<novadesk::MacInputInjector>();
    auto aud = std::make_unique<novadesk::MacAudioCapture>();
    auto clip = std::make_unique<novadesk::MacClipboard>();

    _hostEngine = std::make_unique<novadesk::HostEngine>(
        std::move(cap), std::move(enc), std::move(inp), std::move(aud), std::move(clip));
    _hostEngine->set_audio_encoder(std::make_unique<novadesk::OpusAudioEncoder>());
    __weak NDAppDelegate* weakSelf = self;
    _hostEngine->on_file_transfer = [weakSelf](const novadesk::FileTransferEvent& ev) {
        @autoreleasepool {
            uint32_t tid = ev.transfer_id;
            NSString* fn = safeNSString(ev.filename);
            NSString* fp = safeNSString(ev.full_path);
            BOOL inc = ev.incoming ? YES : NO;
            uint64_t done = ev.bytes_done;
            uint64_t tot = ev.total_bytes;
            BOOL comp = ev.completed ? YES : NO;
            BOOL fail = ev.failed ? YES : NO;
            dispatch_async(dispatch_get_main_queue(), ^{
                NDAppDelegate* s = weakSelf;
                if (s) {
                    [s upsertTransferId:tid filename:fn fullPath:fp
                               incoming:inc bytesDone:done totalBytes:tot
                              completed:comp failed:fail];
                }
            });
        }
    };

    novadesk::HostOptions opts;
    opts.os_name = "macos";
    opts.pin = _currentHostPin ? _currentHostPin.UTF8String : "";
    opts.enable_audio = false;
    opts.virtual_display_mode = 0;
    opts.tcp_port = novadesk::kControlPort;
    opts.udp_port = novadesk::kMediaPort;
    if (_relayServerField && _relayServerField.stringValue.length > 0) {
        std::string rspec = _relayServerField.stringValue.UTF8String;
        novadesk::parse_host_port(rspec, novadesk::kRelayTcpPort, opts.relay_server, opts.relay_port);
    }
    BOOL started = _hostEngine->start(opts) ? YES : NO;
    if (!started) {
        opts.tcp_port = 47995;
        opts.udp_port = 47996;
        started = _hostEngine->start(opts) ? YES : NO;
    }
    if (started) {
        _activeHostPort = opts.tcp_port;
        _hostToggleBtn.pillStyle = NDButtonStyleDangerSubtle;
        _hostToggleBtn.title = @"Stop Mac Host";
        [_hostToggleBtn setSymbol:@"stop.fill"];
        _sidebarQuitBtn.toolTip = @"Stop Host & Exit";
        [self setHostStatusPillOnline:YES port:opts.tcp_port];
        [self updateHostStatusTimer];
        [self refreshTelemetryStrip];
        _hostStatusTimer = [NSTimer scheduledTimerWithTimeInterval:1.0
                                                            target:self
                                                          selector:@selector(updateHostStatusTimer)
                                                          userInfo:nil
                                                           repeats:YES];
    } else {
        _hostEngine.reset();
        _activeHostPort = novadesk::kControlPort;
        _hostStatusLabel.stringValue = @"Failed to start host (ports 47989 and 47995 may be in use).";
        [self refreshTelemetryStrip];
    }
}

@end

int main(int argc, const char** argv) {
    (void)argc;
    (void)argv;
    ::signal(SIGPIPE, SIG_IGN);
    @autoreleasepool {
        [NSApplication sharedApplication];
        NDAppDelegate* del = [[NDAppDelegate alloc] init];
        [NSApp setDelegate:del];
        [NSApp run];
    }
    return 0;
}
