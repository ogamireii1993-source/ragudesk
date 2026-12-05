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
#include "../../core/session.hpp"
#include "../../core/trust_store.hpp"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <memory>
#include <mutex>
#include <signal.h>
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
@end

@implementation NDPaddedTextFieldCell
- (NSRect)drawingRectForBounds:(NSRect)rect {
    NSRect inset = NSInsetRect(rect, 9.0, 2.0);
    return [super drawingRectForBounds:inset];
}

- (NSRect)titleRectForBounds:(NSRect)rect {
    NSRect inset = NSInsetRect(rect, 9.0, 2.0);
    return [super titleRectForBounds:inset];
}

- (void)editWithFrame:(NSRect)rect inView:(NSView*)controlView editor:(NSText*)textObj
             delegate:(id)delegate event:(NSEvent*)event {
    [super editWithFrame:NSInsetRect(rect, 9.0, 2.0) inView:controlView editor:textObj delegate:delegate event:event];
}

- (void)selectWithFrame:(NSRect)rect inView:(NSView*)controlView editor:(NSText*)textObj
               delegate:(id)delegate start:(NSInteger)selStart length:(NSInteger)selLength {
    [super selectWithFrame:NSInsetRect(rect, 9.0, 2.0) inView:controlView editor:textObj delegate:delegate
                     start:selStart length:selLength];
}
@end

typedef NS_ENUM(NSInteger, NDButtonStyle) {
    NDButtonStylePrimaryCoral = 0,
    NDButtonStyleSecondaryDark = 1,
    NDButtonStyleDangerSubtle = 2,
};

@interface NDPillButton : NSButton
@property(nonatomic, assign) NDButtonStyle pillStyle;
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
    b.bezelStyle = NSBezelStyleRegularSquare;
    b.target = target;
    b.action = action;
    b.font = [NSFont systemFontOfSize:12 weight:NSFontWeightSemibold];
    b.wantsLayer = YES;
    b.layer.cornerRadius = (style == NDButtonStyleDangerSubtle) ? 10.0 : 8.0;

    b->_labelView = [NSTextField labelWithString:(title ?: @"")];
    b->_labelView.font = b.font;
    b->_labelView.alignment = NSTextAlignmentCenter;
    b->_labelView.lineBreakMode = NSLineBreakByTruncatingTail;
    b->_labelView.translatesAutoresizingMaskIntoConstraints = NO;
    b.title = title ?: @"";

    NSStackView* contentStack = nil;
    if (sym.length > 0) {
        b->_iconView = [[NSImageView alloc] init];
        if (@available(macOS 11.0, *)) {
            b->_iconView.image = [NSImage imageWithSystemSymbolName:sym accessibilityDescription:title];
            b->_iconView.symbolConfiguration = [NSImageSymbolConfiguration configurationWithPointSize:11.5 weight:NSFontWeightSemibold];
        }
        b->_iconView.translatesAutoresizingMaskIntoConstraints = NO;
        [b->_iconView.widthAnchor constraintEqualToConstant:14].active = YES;
        [b->_iconView.heightAnchor constraintEqualToConstant:14].active = YES;
        contentStack = [NSStackView stackViewWithViews:@[b->_iconView, b->_labelView]];
    } else {
        contentStack = [NSStackView stackViewWithViews:@[b->_labelView]];
    }
    contentStack.orientation = NSUserInterfaceLayoutOrientationHorizontal;
    contentStack.alignment = NSLayoutAttributeCenterY;
    contentStack.spacing = 6;
    contentStack.translatesAutoresizingMaskIntoConstraints = NO;
    [b addSubview:contentStack];

    [NSLayoutConstraint activateConstraints:@[
        [contentStack.centerXAnchor constraintEqualToAnchor:b.centerXAnchor],
        [contentStack.centerYAnchor constraintEqualToAnchor:b.centerYAnchor],
        [contentStack.leadingAnchor constraintGreaterThanOrEqualToAnchor:b.leadingAnchor constant:8],
        [contentStack.trailingAnchor constraintLessThanOrEqualToAnchor:b.trailingAnchor constant:-8]
    ]];

    [b refreshVisuals];
    return b;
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
    self.layer.cornerRadius = (pillStyle == NDButtonStyleDangerSubtle) ? 10.0 : 8.0;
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
    self.alphaValue = self.enabled ? 1.0 : 0.45;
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
+ (instancetype)navWithTitle:(NSString*)title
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
}

+ (instancetype)navWithTitle:(NSString*)title
                      symbol:(NSString*)sym
                         tag:(NSInteger)tag
                      target:(id)target
                      action:(SEL)action {
    NDNavButton* b = [[NDNavButton alloc] initWithFrame:NSZeroRect];
    b.tag = tag;
    b.target = target;
    b.action = action;
    b.bordered = NO;
    b.title = @"";
    b.wantsLayer = YES;
    b.layer.cornerRadius = 10.0;
    b.translatesAutoresizingMaskIntoConstraints = NO;
    [b.heightAnchor constraintEqualToConstant:38].active = YES;

    b->_iconView = [[NSImageView alloc] init];
    if (@available(macOS 11.0, *)) {
        b->_iconView.image = [NSImage imageWithSystemSymbolName:sym accessibilityDescription:title];
        b->_iconView.symbolConfiguration = [NSImageSymbolConfiguration configurationWithPointSize:14 weight:NSFontWeightMedium];
    }
    b->_iconView.translatesAutoresizingMaskIntoConstraints = NO;
    [b addSubview:b->_iconView];

    b->_labelView = [NSTextField labelWithString:title];
    b->_labelView.font = [NSFont systemFontOfSize:13 weight:NSFontWeightSemibold];
    b->_labelView.lineBreakMode = NSLineBreakByTruncatingTail;
    b->_labelView.translatesAutoresizingMaskIntoConstraints = NO;
    [b addSubview:b->_labelView];

    [NSLayoutConstraint activateConstraints:@[
        [b->_iconView.leadingAnchor constraintEqualToAnchor:b.leadingAnchor constant:12],
        [b->_iconView.centerYAnchor constraintEqualToAnchor:b.centerYAnchor],
        [b->_iconView.widthAnchor constraintEqualToConstant:16],
        [b->_iconView.heightAnchor constraintEqualToConstant:16],

        [b->_labelView.leadingAnchor constraintEqualToAnchor:b->_iconView.trailingAnchor constant:10],
        [b->_labelView.trailingAnchor constraintLessThanOrEqualToAnchor:b.trailingAnchor constant:-10],
        [b->_labelView.centerYAnchor constraintEqualToAnchor:b.centerYAnchor]
    ]];

    [b refreshVisuals];
    return b;
}

- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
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
            _grad.startPoint = CGPointMake(0.0, 0.5);
            _grad.endPoint = CGPointMake(1.0, 0.5);
            _grad.cornerRadius = 10.0;
            [self.layer insertSublayer:_grad atIndex:0];
        }
        _grad.colors = @[(id)kCoralStart().CGColor, (id)kCoralEnd().CGColor];
        _grad.frame = self.bounds;
        self.layer.backgroundColor = [NSColor clearColor].CGColor;
        self.layer.borderWidth = 0.0;
        self.layer.shadowColor = kCoralStart().CGColor;
        self.layer.shadowOpacity = 0.28f;
        self.layer.shadowRadius = 8.0;
        self.layer.shadowOffset = CGSizeMake(0.0, -2.0);
        _labelView.textColor = [NSColor whiteColor];
        if (@available(macOS 10.14, *)) {
            _iconView.contentTintColor = [NSColor whiteColor];
        }
    } else {
        if (_grad) {
            [_grad removeFromSuperlayer];
            _grad = nil;
        }
        self.layer.shadowOpacity = 0.0f;
        if (_hovered) {
            self.layer.backgroundColor = kBgNavHover().CGColor;
            self.layer.borderWidth = 0.0;
            _labelView.textColor = kTextPrimary();
            if (@available(macOS 10.14, *)) _iconView.contentTintColor = kTextPrimary();
        } else if (_drawerOpen) {
            self.layer.backgroundColor = [kBgNavHover() colorWithAlphaComponent:0.65].CGColor;
            self.layer.borderWidth = 1.0;
            self.layer.borderColor = kBorderHair(0.08).CGColor;
            _labelView.textColor = kTextBody();
            if (@available(macOS 10.14, *)) _iconView.contentTintColor = kCoralEnd();
        } else {
            self.layer.backgroundColor = [NSColor clearColor].CGColor;
            self.layer.borderWidth = 0.0;
            _labelView.textColor = kTextSec();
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
    NSView* _fill;
    NSLayoutConstraint* _fillW;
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

        _fill = [[NSView alloc] init];
        _fill.wantsLayer = YES;
        _fill.layer.backgroundColor = kEmeraldBar().CGColor;
        _fill.layer.cornerRadius = 2.5;
        _fill.translatesAutoresizingMaskIntoConstraints = NO;
        [self addSubview:_fill];

        _fillW = [_fill.widthAnchor constraintEqualToConstant:0];
        [NSLayoutConstraint activateConstraints:@[
            [_fill.leadingAnchor constraintEqualToAnchor:self.leadingAnchor],
            [_fill.topAnchor constraintEqualToAnchor:self.topAnchor],
            [_fill.bottomAnchor constraintEqualToAnchor:self.bottomAnchor],
            _fillW
        ]];
    }
    return self;
}

- (void)setFraction:(double)fraction {
    _fraction = std::clamp(fraction, 0.0, 1.0);
    [self updateWidth];
}

- (void)layout {
    [super layout];
    [self updateWidth];
}

- (void)updateWidth {
    CGFloat w = self.bounds.size.width;
    _fillW.constant = (w > 0.0) ? (w * _fraction) : 0.0;
}

@end

@interface NDDropZoneView : NSView <NSDraggingDestination>
@property(nonatomic, copy) void (^onClicked)(void);
@property(nonatomic, copy) void (^onFilesDropped)(NSArray<NSString*>* paths);
@end

@implementation NDDropZoneView {
    CAShapeLayer* _dash;
    NSTextField* _label;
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
        [self.heightAnchor constraintEqualToConstant:46].active = YES;

        _dash = [CAShapeLayer layer];
        _dash.fillColor = [NSColor clearColor].CGColor;
        _dash.lineWidth = 1.0;
        _dash.lineDashPattern = @[@5, @4];
        [self.layer addSublayer:_dash];

        _label = [NSTextField labelWithString:@"Drag & Drop files to send..."];
        _label.font = [NSFont systemFontOfSize:12 weight:NSFontWeightMedium];
        _label.textColor = kTextMono();
        _label.alignment = NSTextAlignmentCenter;
        _label.translatesAutoresizingMaskIntoConstraints = NO;
        [self addSubview:_label];

        [NSLayoutConstraint activateConstraints:@[
            [_label.centerXAnchor constraintEqualToAnchor:self.centerXAnchor],
            [_label.centerYAnchor constraintEqualToAnchor:self.centerYAnchor],
            [_label.leadingAnchor constraintGreaterThanOrEqualToAnchor:self.leadingAnchor constant:10],
            [_label.trailingAnchor constraintLessThanOrEqualToAnchor:self.trailingAnchor constant:-10]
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

- (void)mouseUp:(NSEvent*)event {
    NSPoint p = [self convertPoint:event.locationInWindow fromView:nil];
    if (NSPointInRect(p, self.bounds) && self.onClicked) {
        self.onClicked();
    }
}

- (void)layout {
    [super layout];
    _dash.frame = self.bounds;
    NSRect inset = NSInsetRect(self.bounds, 0.5, 0.5);
    if (inset.size.width > 2 && inset.size.height > 2) {
        CGPathRef path = CGPathCreateWithRoundedRect(inset, 10.0, 10.0, nullptr);
        _dash.path = path;
        CGPathRelease(path);
    }
}

- (void)refreshStyle {
    BOOL hot = (_hovered || _dragActive);
    self.layer.backgroundColor = hot
        ? [kCoralEnd() colorWithAlphaComponent:0.10].CGColor
        : kBgDropZone().CGColor;
    _dash.strokeColor = hot ? kCoralEnd().CGColor : kBorderHair(0.18).CGColor;
    _label.textColor = hot ? kTextPrimary() : kTextMono();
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
// Main Application Delegate
// ============================================================================

@interface NDAppDelegate : NSObject <NSApplicationDelegate>
@end

@implementation NDAppDelegate {
    NSWindow* _mainWindow;
    NSView* _pageDevices;
    NSView* _pageHost;
    NSView* _pageSettings;

    NDNavButton* _navDevices;
    NDNavButton* _navHost;
    NDNavButton* _navTransfers;
    NDNavButton* _navSettings;
    NDPillButton* _sidebarQuitBtn;

    // Right Drawer (File Transfers)
    NSView* _fileDrawer;
    NSLayoutConstraint* _drawerWidthConstraint;
    BOOL _drawerVisible;
    NSStackView* _transfersStack;
    NSTextField* _drawerHintLabel;
    NDDropZoneView* _dropZone;
    std::mutex _transfersMu;
    std::vector<NDTransferRecord> _transfers;

    // Devices page
    NSTextField* _ipField;
    NSTextField* _portField;
    NSTextField* _pinField;
    NDPillButton* _connectBtn;
    NDPillButton* _filesBtn;
    NSProgressIndicator* _spinner;
    NSTextField* _statusLabel;
    NSStackView* _savedDevicesStack;
    NSStackView* _deviceCardsStack;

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
    NSPopUpButton* _codecPopup;
    NSPopUpButton* _fpsPopup;
    NSSlider* _bitrateSlider;
    NSTextField* _bitrateLabel;
    NDToggleSwitch* _audioCheck;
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

    _drawerVisible = YES;
    _pinKeycaps = [NSMutableArray arrayWithCapacity:6];

    [self setupMenus];
    [self buildMainWindow];
    [self loadSavedPrefs];
    [self seedRecentDownloads];
    [self refreshHostPermissionsUI];

    // Optional --tab CLI flag (devices | host | settings)
    NSArray<NSString*>* args = NSProcessInfo.processInfo.arguments;
    for (NSUInteger i = 0; i + 1 < args.count; ++i) {
        if ([args[i] isEqualToString:@"--tab"]) {
            NSString* val = args[i + 1].lowercaseString;
            if ([val isEqualToString:@"host"]) [self selectPage:1];
            else if ([val isEqualToString:@"settings"]) [self selectPage:2];
            else if ([val isEqualToString:@"devices"]) [self selectPage:0];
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
            [s rebuildDeviceCards];
        });
    });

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
    tf.cell = [[NDPaddedTextFieldCell alloc] initTextCell:@""];
    tf.editable = YES;
    tf.selectable = YES;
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
// Main 3-Pane Window (Left Sidebar + Center Workspace + Right File Transfers)
// ============================================================================
- (void)buildMainWindow {
    NSRect frame = NSMakeRect(120, 120, 1160, 680);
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
    _mainWindow.minSize = NSMakeSize(960, 580);

    NSView* root = _mainWindow.contentView;

    // 1. Left Sidebar (214pt, #111722 + 1px right hairline)
    NSView* sidebar = [[NSView alloc] init];
    sidebar.wantsLayer = YES;
    sidebar.layer.backgroundColor = kBgSidebar().CGColor;
    sidebar.translatesAutoresizingMaskIntoConstraints = NO;
    [root addSubview:sidebar];

    NSView* sideBorder = [[NSView alloc] init];
    sideBorder.wantsLayer = YES;
    sideBorder.layer.backgroundColor = kBorderHair(0.08).CGColor;
    sideBorder.translatesAutoresizingMaskIntoConstraints = NO;
    [sidebar addSubview:sideBorder];

    NDGradientView* badge = [[NDGradientView alloc] initWithTopColor:kCoralStart()
                                                         bottomColor:kCoralEnd()
                                                          startPoint:CGPointMake(0.0, 1.0)
                                                            endPoint:CGPointMake(1.0, 0.0)];
    badge.layer.cornerRadius = 8.0;
    badge.layer.masksToBounds = YES;
    badge.translatesAutoresizingMaskIntoConstraints = NO;
    [sidebar addSubview:badge];

    NSTextField* badgeLbl = [NSTextField labelWithString:@"RD"];
    badgeLbl.font = [NSFont monospacedSystemFontOfSize:12 weight:NSFontWeightHeavy];
    badgeLbl.textColor = [NSColor whiteColor];
    badgeLbl.alignment = NSTextAlignmentCenter;
    badgeLbl.translatesAutoresizingMaskIntoConstraints = NO;
    [badge addSubview:badgeLbl];

    NSTextField* brand = [NSTextField labelWithString:@"ragudesk"];
    brand.font = [NSFont systemFontOfSize:16 weight:NSFontWeightBold];
    brand.textColor = kTextPrimary();
    brand.translatesAutoresizingMaskIntoConstraints = NO;
    [sidebar addSubview:brand];

    NSBox* verPill = [self makeCardBoxWithBg:kBgPillVer() radius:6.0 borderColor:kBorderHair(0.10)];
    [sidebar addSubview:verPill];

    NSTextField* verPillTxt = [NSTextField labelWithString:@"1.2"];
    verPillTxt.font = [NSFont monospacedSystemFontOfSize:10 weight:NSFontWeightSemibold];
    verPillTxt.textColor = kTextSec();
    verPillTxt.translatesAutoresizingMaskIntoConstraints = NO;
    [verPill.contentView addSubview:verPillTxt];

    NSTextField* tag = [NSTextField labelWithString:@"Native Remote Desktop"];
    tag.font = [NSFont systemFontOfSize:11 weight:NSFontWeightMedium];
    tag.textColor = kTextMuted();
    tag.translatesAutoresizingMaskIntoConstraints = NO;
    [sidebar addSubview:tag];

    _navDevices = [NDNavButton navWithTitle:@"Devices" symbol:@"desktopcomputer" tag:0 target:self action:@selector(navClicked:)];
    _navHost = [NDNavButton navWithTitle:@"Host" symbol:@"display" tag:1 target:self action:@selector(navClicked:)];
    _navTransfers = [NDNavButton navWithTitle:@"File Transfers" symbol:@"folder.fill" tag:99 target:self action:@selector(toggleDrawerClicked:)];
    _navTransfers.drawerOpen = _drawerVisible;
    _navSettings = [NDNavButton navWithTitle:@"Settings" symbol:@"gearshape.fill" tag:2 target:self action:@selector(navClicked:)];

    NSStackView* navStack = [NSStackView stackViewWithViews:@[_navDevices, _navHost, _navTransfers, _navSettings]];
    navStack.orientation = NSUserInterfaceLayoutOrientationVertical;
    navStack.alignment = NSLayoutAttributeLeading;
    navStack.spacing = 6;
    navStack.translatesAutoresizingMaskIntoConstraints = NO;
    [sidebar addSubview:navStack];
    for (NDNavButton* nb in @[_navDevices, _navHost, _navTransfers, _navSettings]) {
        [nb.widthAnchor constraintEqualToAnchor:navStack.widthAnchor].active = YES;
    }

    _sidebarQuitBtn = [NDPillButton buttonWithTitle:@"Quit RaguDesk"
                                             symbol:nil
                                              style:NDButtonStyleDangerSubtle
                                             target:self
                                             action:@selector(sidebarQuitClicked:)];
    _sidebarQuitBtn.translatesAutoresizingMaskIntoConstraints = NO;
    [sidebar addSubview:_sidebarQuitBtn];

    NSMutableAttributedString* footAttr = [[NSMutableAttributedString alloc]
        initWithString:@"ChaCha20 · VideoToolbox · VAAPI · VKMS"
            attributes:@{
                NSFontAttributeName: [NSFont monospacedSystemFontOfSize:8.0 weight:NSFontWeightRegular],
                NSForegroundColorAttributeName: kTextFooter(),
                NSKernAttributeName: @(-0.15)
            }];
    NSTextField* footer = [NSTextField labelWithAttributedString:footAttr];
    footer.lineBreakMode = NSLineBreakByTruncatingTail;
    footer.translatesAutoresizingMaskIntoConstraints = NO;
    [sidebar addSubview:footer];

    // 2. Center Workspace (#0E131D -> #0A0E15)
    NDGradientView* center = [[NDGradientView alloc] initWithTopColor:kBgTop()
                                                          bottomColor:kBgBottom()
                                                           startPoint:CGPointMake(0.5, 1.0)
                                                             endPoint:CGPointMake(0.5, 0.0)];
    center.translatesAutoresizingMaskIntoConstraints = NO;
    [root addSubview:center];

    _pageDevices = [self buildDevicesPage];
    _pageHost = [self buildHostPage];
    _pageSettings = [self buildSettingsPage];
    for (NSView* p in @[_pageDevices, _pageHost, _pageSettings]) {
        p.translatesAutoresizingMaskIntoConstraints = NO;
        [center addSubview:p];
        [NSLayoutConstraint activateConstraints:@[
            [p.topAnchor constraintEqualToAnchor:center.topAnchor],
            [p.bottomAnchor constraintEqualToAnchor:center.bottomAnchor],
            [p.leadingAnchor constraintEqualToAnchor:center.leadingAnchor],
            [p.trailingAnchor constraintEqualToAnchor:center.trailingAnchor]
        ]];
    }

    // 3. Right File Transfers Drawer (288pt, #111722 + 1px left hairline)
    _fileDrawer = [self buildFileTransfersDrawer];
    [root addSubview:_fileDrawer];
    _drawerWidthConstraint = [_fileDrawer.widthAnchor constraintEqualToConstant:288];

    [NSLayoutConstraint activateConstraints:@[
        [sidebar.topAnchor constraintEqualToAnchor:root.topAnchor],
        [sidebar.bottomAnchor constraintEqualToAnchor:root.bottomAnchor],
        [sidebar.leadingAnchor constraintEqualToAnchor:root.leadingAnchor],
        [sidebar.widthAnchor constraintEqualToConstant:214],

        [sideBorder.topAnchor constraintEqualToAnchor:sidebar.topAnchor],
        [sideBorder.bottomAnchor constraintEqualToAnchor:sidebar.bottomAnchor],
        [sideBorder.trailingAnchor constraintEqualToAnchor:sidebar.trailingAnchor],
        [sideBorder.widthAnchor constraintEqualToConstant:1],

        [badge.topAnchor constraintEqualToAnchor:sidebar.topAnchor constant:38],
        [badge.leadingAnchor constraintEqualToAnchor:sidebar.leadingAnchor constant:14],
        [badge.widthAnchor constraintEqualToConstant:30],
        [badge.heightAnchor constraintEqualToConstant:30],
        [badgeLbl.centerXAnchor constraintEqualToAnchor:badge.centerXAnchor],
        [badgeLbl.centerYAnchor constraintEqualToAnchor:badge.centerYAnchor],

        [brand.centerYAnchor constraintEqualToAnchor:badge.centerYAnchor],
        [brand.leadingAnchor constraintEqualToAnchor:badge.trailingAnchor constant:9],

        [verPill.centerYAnchor constraintEqualToAnchor:brand.centerYAnchor],
        [verPill.leadingAnchor constraintEqualToAnchor:brand.trailingAnchor constant:8],
        [verPill.widthAnchor constraintEqualToConstant:30],
        [verPill.heightAnchor constraintEqualToConstant:20],
        [verPillTxt.centerXAnchor constraintEqualToAnchor:verPill.contentView.centerXAnchor],
        [verPillTxt.centerYAnchor constraintEqualToAnchor:verPill.contentView.centerYAnchor],

        [tag.topAnchor constraintEqualToAnchor:badge.bottomAnchor constant:8],
        [tag.leadingAnchor constraintEqualToAnchor:sidebar.leadingAnchor constant:14],

        [navStack.topAnchor constraintEqualToAnchor:tag.bottomAnchor constant:18],
        [navStack.leadingAnchor constraintEqualToAnchor:sidebar.leadingAnchor constant:12],
        [navStack.trailingAnchor constraintEqualToAnchor:sidebar.trailingAnchor constant:-12],

        [_sidebarQuitBtn.leadingAnchor constraintEqualToAnchor:sidebar.leadingAnchor constant:12],
        [_sidebarQuitBtn.trailingAnchor constraintEqualToAnchor:sidebar.trailingAnchor constant:-12],
        [_sidebarQuitBtn.heightAnchor constraintEqualToConstant:34],
        [_sidebarQuitBtn.bottomAnchor constraintEqualToAnchor:footer.topAnchor constant:-10],

        [footer.bottomAnchor constraintEqualToAnchor:sidebar.bottomAnchor constant:-14],
        [footer.leadingAnchor constraintEqualToAnchor:sidebar.leadingAnchor constant:12],
        [footer.trailingAnchor constraintLessThanOrEqualToAnchor:sidebar.trailingAnchor constant:-8],

        [center.topAnchor constraintEqualToAnchor:root.topAnchor],
        [center.bottomAnchor constraintEqualToAnchor:root.bottomAnchor],
        [center.leadingAnchor constraintEqualToAnchor:sidebar.trailingAnchor],
        [center.trailingAnchor constraintEqualToAnchor:_fileDrawer.leadingAnchor],

        [_fileDrawer.topAnchor constraintEqualToAnchor:root.topAnchor],
        [_fileDrawer.bottomAnchor constraintEqualToAnchor:root.bottomAnchor],
        [_fileDrawer.trailingAnchor constraintEqualToAnchor:root.trailingAnchor],
        _drawerWidthConstraint
    ]];

    [self selectPage:0];
    [_mainWindow center];
    [_mainWindow makeKeyAndOrderFront:nil];
}

// ============================================================================
// Page 0: Devices (Main default screen on Mac)
// ============================================================================
- (NSView*)buildDevicesPage {
    NSView* page = [[NSView alloc] init];

    NSTextField* hdr = [NSTextField labelWithString:@"Remote Devices"];
    hdr.font = [NSFont systemFontOfSize:22 weight:NSFontWeightBold];
    hdr.textColor = kTextPrimary();
    hdr.translatesAutoresizingMaskIntoConstraints = NO;
    [page addSubview:hdr];

    NSTextField* sub = [NSTextField labelWithString:@"1-click trusted devices & LAN discovery (UDP 47988)"];
    sub.font = [NSFont systemFontOfSize:11.5];
    sub.textColor = kTextMuted();
    sub.translatesAutoresizingMaskIntoConstraints = NO;
    [page addSubview:sub];

    NDPillButton* scanBtn = [NDPillButton buttonWithTitle:@"Scan LAN"
                                                   symbol:@"arrow.clockwise"
                                                    style:NDButtonStyleSecondaryDark
                                                   target:self
                                                   action:@selector(scanClicked:)];
    scanBtn.translatesAutoresizingMaskIntoConstraints = NO;
    [page addSubview:scanBtn];

    // Quick Connect Card
    NSBox* qc = [self makeCardBox];
    [page addSubview:qc];
    NSView* qcv = qc.contentView;

    NSFont* mono12 = [NSFont monospacedSystemFontOfSize:12 weight:NSFontWeightMedium];
    _ipField = [self makeDarkTextFieldWithPlaceholder:@"Host IP (192.168.1.x)" font:mono12];
    _portField = [self makeDarkTextFieldWithPlaceholder:@"47989" font:mono12];
    _portField.stringValue = @"47989";
    _pinField = [self makeDarkTextFieldWithPlaceholder:@"6-digit PIN"
                                                  font:[NSFont monospacedSystemFontOfSize:12 weight:NSFontWeightBold]];

    _connectBtn = [NDPillButton buttonWithTitle:@"Connect Desktop"
                                         symbol:nil
                                          style:NDButtonStylePrimaryCoral
                                         target:self
                                         action:@selector(connectClicked:)];
    _connectBtn.keyEquivalent = @"\r";
    _connectBtn.translatesAutoresizingMaskIntoConstraints = NO;

    _filesBtn = [NDPillButton buttonWithTitle:@"Files"
                                       symbol:@"folder.fill"
                                        style:NDButtonStyleSecondaryDark
                                       target:self
                                       action:@selector(openStandaloneFiles:)];
    _filesBtn.translatesAutoresizingMaskIntoConstraints = NO;

    _spinner = [[NSProgressIndicator alloc] init];
    _spinner.style = NSProgressIndicatorStyleSpinning;
    _spinner.controlSize = NSControlSizeSmall;
    _spinner.displayedWhenStopped = NO;
    _spinner.translatesAutoresizingMaskIntoConstraints = NO;

    _statusLabel = [NSTextField labelWithString:@"Select a discovered LAN computer below or enter IP + PIN."];
    _statusLabel.font = [NSFont systemFontOfSize:11.5];
    _statusLabel.textColor = kTextSec();
    _statusLabel.lineBreakMode = NSLineBreakByTruncatingTail;
    _statusLabel.translatesAutoresizingMaskIntoConstraints = NO;

    [qcv addSubview:_ipField];
    [qcv addSubview:_portField];
    [qcv addSubview:_pinField];
    [qcv addSubview:_connectBtn];
    [qcv addSubview:_filesBtn];
    [qcv addSubview:_spinner];
    [qcv addSubview:_statusLabel];

    [NSLayoutConstraint activateConstraints:@[
        [_ipField.topAnchor constraintEqualToAnchor:qcv.topAnchor constant:14],
        [_ipField.leadingAnchor constraintEqualToAnchor:qcv.leadingAnchor constant:15],
        [_ipField.heightAnchor constraintEqualToConstant:30],

        [_portField.topAnchor constraintEqualToAnchor:qcv.topAnchor constant:14],
        [_portField.leadingAnchor constraintEqualToAnchor:_ipField.trailingAnchor constant:8],
        [_portField.widthAnchor constraintEqualToConstant:70],
        [_portField.heightAnchor constraintEqualToConstant:30],

        [_pinField.topAnchor constraintEqualToAnchor:qcv.topAnchor constant:14],
        [_pinField.leadingAnchor constraintEqualToAnchor:_portField.trailingAnchor constant:8],
        [_pinField.widthAnchor constraintEqualToConstant:104],
        [_pinField.heightAnchor constraintEqualToConstant:30],

        [_connectBtn.topAnchor constraintEqualToAnchor:qcv.topAnchor constant:14],
        [_connectBtn.leadingAnchor constraintEqualToAnchor:_pinField.trailingAnchor constant:10],
        [_connectBtn.widthAnchor constraintEqualToConstant:134],
        [_connectBtn.heightAnchor constraintEqualToConstant:30],

        [_filesBtn.topAnchor constraintEqualToAnchor:qcv.topAnchor constant:14],
        [_filesBtn.leadingAnchor constraintEqualToAnchor:_connectBtn.trailingAnchor constant:6],
        [_filesBtn.trailingAnchor constraintEqualToAnchor:qcv.trailingAnchor constant:-15],
        [_filesBtn.widthAnchor constraintEqualToConstant:78],
        [_filesBtn.heightAnchor constraintEqualToConstant:30],

        [_spinner.topAnchor constraintEqualToAnchor:_ipField.bottomAnchor constant:11],
        [_spinner.leadingAnchor constraintEqualToAnchor:qcv.leadingAnchor constant:15],

        [_statusLabel.centerYAnchor constraintEqualToAnchor:_spinner.centerYAnchor],
        [_statusLabel.leadingAnchor constraintEqualToAnchor:_spinner.trailingAnchor constant:8],
        [_statusLabel.trailingAnchor constraintEqualToAnchor:qcv.trailingAnchor constant:-15],
        [_statusLabel.bottomAnchor constraintEqualToAnchor:qcv.bottomAnchor constant:-12]
    ]];

    NSScrollView* scroll = [[NSScrollView alloc] init];
    scroll.hasVerticalScroller = YES;
    scroll.drawsBackground = NO;
    scroll.translatesAutoresizingMaskIntoConstraints = NO;
    [page addSubview:scroll];

    _savedDevicesStack = [[NSStackView alloc] init];
    _savedDevicesStack.orientation = NSUserInterfaceLayoutOrientationVertical;
    _savedDevicesStack.alignment = NSLayoutAttributeWidth;
    _savedDevicesStack.spacing = 10;
    _savedDevicesStack.translatesAutoresizingMaskIntoConstraints = NO;

    _deviceCardsStack = [[NSStackView alloc] init];
    _deviceCardsStack.orientation = NSUserInterfaceLayoutOrientationVertical;
    _deviceCardsStack.alignment = NSLayoutAttributeWidth;
    _deviceCardsStack.spacing = 10;
    _deviceCardsStack.translatesAutoresizingMaskIntoConstraints = NO;

    NDFlippedView* docView = [[NDFlippedView alloc] init];
    docView.translatesAutoresizingMaskIntoConstraints = NO;
    [docView addSubview:_savedDevicesStack];
    [docView addSubview:_deviceCardsStack];
    scroll.documentView = docView;

    [NSLayoutConstraint activateConstraints:@[
        [hdr.topAnchor constraintEqualToAnchor:page.topAnchor constant:26],
        [hdr.leadingAnchor constraintEqualToAnchor:page.leadingAnchor constant:24],

        [sub.topAnchor constraintEqualToAnchor:hdr.bottomAnchor constant:3],
        [sub.leadingAnchor constraintEqualToAnchor:page.leadingAnchor constant:24],

        [scanBtn.centerYAnchor constraintEqualToAnchor:hdr.centerYAnchor constant:4],
        [scanBtn.trailingAnchor constraintEqualToAnchor:page.trailingAnchor constant:-24],
        [scanBtn.widthAnchor constraintEqualToConstant:98],
        [scanBtn.heightAnchor constraintEqualToConstant:30],

        [qc.topAnchor constraintEqualToAnchor:sub.bottomAnchor constant:14],
        [qc.leadingAnchor constraintEqualToAnchor:page.leadingAnchor constant:24],
        [qc.trailingAnchor constraintEqualToAnchor:page.trailingAnchor constant:-24],

        [scroll.topAnchor constraintEqualToAnchor:qc.bottomAnchor constant:16],
        [scroll.leadingAnchor constraintEqualToAnchor:page.leadingAnchor constant:24],
        [scroll.trailingAnchor constraintEqualToAnchor:page.trailingAnchor constant:-24],
        [scroll.bottomAnchor constraintEqualToAnchor:page.bottomAnchor constant:-18],

        [docView.widthAnchor constraintEqualToAnchor:scroll.contentView.widthAnchor],
        [_savedDevicesStack.topAnchor constraintEqualToAnchor:docView.topAnchor],
        [_savedDevicesStack.leadingAnchor constraintEqualToAnchor:docView.leadingAnchor],
        [_savedDevicesStack.trailingAnchor constraintEqualToAnchor:docView.trailingAnchor],

        [_deviceCardsStack.topAnchor constraintEqualToAnchor:_savedDevicesStack.bottomAnchor constant:14],
        [_deviceCardsStack.leadingAnchor constraintEqualToAnchor:docView.leadingAnchor],
        [_deviceCardsStack.trailingAnchor constraintEqualToAnchor:docView.trailingAnchor],
        [_deviceCardsStack.bottomAnchor constraintEqualToAnchor:docView.bottomAnchor]
    ]];

    [self rebuildDeviceCards];
    return page;
}

- (void)rebuildDeviceCards {
    for (NSView* v in [_savedDevicesStack.arrangedSubviews copy]) {
        [_savedDevicesStack removeArrangedSubview:v];
        [v removeFromSuperview];
    }
    for (NSView* v in [_deviceCardsStack.arrangedSubviews copy]) {
        [_deviceCardsStack removeArrangedSubview:v];
        [v removeFromSuperview];
    }

    std::vector<novadesk::DiscoveredHost> copy;
    {
        std::lock_guard<std::mutex> lk(_discMu);
        copy = _hosts;
    }

    // 1. Registered / Paired Devices (1-click, no PIN)
    _savedDevices = novadesk::list_saved_devices();
    if (!_savedDevices.empty()) {
        NSTextField* regHdr = [self makeSectionKicker:@"REGISTERED DEVICES · 1-CLICK"];
        [_savedDevicesStack addArrangedSubview:regHdr];
        [regHdr.leadingAnchor constraintEqualToAnchor:_savedDevicesStack.leadingAnchor].active = YES;

        for (size_t i = 0; i < _savedDevices.size(); ++i) {
            auto d = _savedDevices[i];
            bool online = false;
            for (const auto& h : copy) {
                if ((!h.host_id.empty() && h.host_id == d.host_id) || h.ip == d.ip) {
                    online = true;
                    if (h.ip != d.ip || h.tcp_port != d.port) {
                        d.ip = h.ip;
                        d.port = h.tcp_port;
                        novadesk::upsert_saved_device(d);
                        _savedDevices[i] = d;
                    }
                    break;
                }
            }

            NSBox* card = [self makeCardBox];
            NSView* cv = card.contentView;

            NSView* dot = [[NSView alloc] init];
            dot.wantsLayer = YES;
            dot.layer.backgroundColor = (online ? kEmerald() : kTextFooter()).CGColor;
            dot.layer.cornerRadius = 4.0;
            dot.translatesAutoresizingMaskIntoConstraints = NO;

            NSTextField* name = [NSTextField labelWithString:[NSString stringWithFormat:@"%@  (%@)",
                                                              safeNSString(d.hostname), safeNSString(d.os_name)]];
            name.font = [NSFont systemFontOfSize:14 weight:NSFontWeightBold];
            name.textColor = kTextBody();
            name.lineBreakMode = NSLineBreakByTruncatingTail;
            name.translatesAutoresizingMaskIntoConstraints = NO;

            NSTextField* meta = [NSTextField labelWithString:[NSString stringWithFormat:@"%@:%u  ·  Paired (No PIN)%@",
                                                              safeNSString(d.ip), d.port,
                                                              online ? @"  ·  Online" : @""]];
            meta.font = [NSFont monospacedSystemFontOfSize:11 weight:NSFontWeightRegular];
            meta.textColor = kTextMono();
            meta.lineBreakMode = NSLineBreakByTruncatingTail;
            meta.translatesAutoresizingMaskIntoConstraints = NO;

            NDPillButton* connBtn = [NDPillButton buttonWithTitle:@"Connect"
                                                           symbol:nil
                                                            style:NDButtonStylePrimaryCoral
                                                           target:self
                                                           action:@selector(savedConnectClicked:)];
            connBtn.tag = static_cast<NSInteger>(i);
            connBtn.translatesAutoresizingMaskIntoConstraints = NO;

            NDPillButton* filesBtn = [NDPillButton buttonWithTitle:@"Files"
                                                            symbol:nil
                                                             style:NDButtonStyleSecondaryDark
                                                            target:self
                                                            action:@selector(savedFilesClicked:)];
            filesBtn.tag = static_cast<NSInteger>(i);
            filesBtn.translatesAutoresizingMaskIntoConstraints = NO;

            NDPillButton* unpairBtn = [NDPillButton buttonWithTitle:@"×"
                                                             symbol:nil
                                                              style:NDButtonStyleSecondaryDark
                                                             target:self
                                                             action:@selector(savedUnpairClicked:)];
            unpairBtn.tag = static_cast<NSInteger>(i);
            unpairBtn.toolTip = @"Unpair device";
            unpairBtn.translatesAutoresizingMaskIntoConstraints = NO;

            [cv addSubview:dot];
            [cv addSubview:name];
            [cv addSubview:meta];
            [cv addSubview:connBtn];
            [cv addSubview:filesBtn];
            [cv addSubview:unpairBtn];

            [NSLayoutConstraint activateConstraints:@[
                [dot.leadingAnchor constraintEqualToAnchor:cv.leadingAnchor constant:16],
                [dot.topAnchor constraintEqualToAnchor:cv.topAnchor constant:18],
                [dot.widthAnchor constraintEqualToConstant:8],
                [dot.heightAnchor constraintEqualToConstant:8],

                [name.leadingAnchor constraintEqualToAnchor:dot.trailingAnchor constant:9],
                [name.trailingAnchor constraintLessThanOrEqualToAnchor:connBtn.leadingAnchor constant:-10],
                [name.centerYAnchor constraintEqualToAnchor:dot.centerYAnchor],

                [meta.topAnchor constraintEqualToAnchor:name.bottomAnchor constant:4],
                [meta.leadingAnchor constraintEqualToAnchor:name.leadingAnchor],
                [meta.trailingAnchor constraintLessThanOrEqualToAnchor:connBtn.leadingAnchor constant:-10],
                [meta.bottomAnchor constraintEqualToAnchor:cv.bottomAnchor constant:-14],

                [unpairBtn.centerYAnchor constraintEqualToAnchor:cv.centerYAnchor],
                [unpairBtn.trailingAnchor constraintEqualToAnchor:cv.trailingAnchor constant:-14],
                [unpairBtn.widthAnchor constraintEqualToConstant:30],
                [unpairBtn.heightAnchor constraintEqualToConstant:28],

                [filesBtn.centerYAnchor constraintEqualToAnchor:cv.centerYAnchor],
                [filesBtn.trailingAnchor constraintEqualToAnchor:unpairBtn.leadingAnchor constant:-6],
                [filesBtn.widthAnchor constraintEqualToConstant:62],
                [filesBtn.heightAnchor constraintEqualToConstant:28],

                [connBtn.centerYAnchor constraintEqualToAnchor:cv.centerYAnchor],
                [connBtn.trailingAnchor constraintEqualToAnchor:filesBtn.leadingAnchor constant:-6],
                [connBtn.widthAnchor constraintEqualToConstant:86],
                [connBtn.heightAnchor constraintEqualToConstant:28]
            ]];
            [_savedDevicesStack addArrangedSubview:card];
        }
    }

    // 2. Discovered LAN Hosts
    NSTextField* discHdr = [self makeSectionKicker:@"DISCOVERED ON LOCAL NETWORK"];
    [_deviceCardsStack addArrangedSubview:discHdr];
    [discHdr.leadingAnchor constraintEqualToAnchor:_deviceCardsStack.leadingAnchor].active = YES;

    if (copy.empty()) {
        NSTextField* empty = [NSTextField labelWithString:@"Scanning LAN for RaguDesk hosts (UDP 47988)... Make sure Host is running on Linux."];
        empty.textColor = kTextMuted();
        empty.font = [NSFont systemFontOfSize:12];
        empty.lineBreakMode = NSLineBreakByWordWrapping;
        empty.maximumNumberOfLines = 2;
        [_deviceCardsStack addArrangedSubview:empty];
        return;
    }

    for (size_t i = 0; i < copy.size(); ++i) {
        const auto& h = copy[i];
        novadesk::SavedDevice pairedDev;
        bool isPaired = novadesk::find_saved_device(h.host_id.empty() ? h.ip : h.host_id, pairedDev) ||
                        novadesk::find_saved_device(h.ip, pairedDev);

        NSBox* card = [self makeCardBoxWithBg:kBgSurface()
                                       radius:13.0
                                  borderColor:(isPaired ? [kCoralGlowBdr() colorWithAlphaComponent:0.35] : kBorderHair(0.08))];
        NSView* cv = card.contentView;

        NSView* dot = [[NSView alloc] init];
        dot.wantsLayer = YES;
        dot.layer.backgroundColor = kEmerald().CGColor;
        dot.layer.cornerRadius = 4.0;
        dot.translatesAutoresizingMaskIntoConstraints = NO;

        NSTextField* name = [NSTextField labelWithString:[NSString stringWithFormat:@"%@  (%@)",
                                                          safeNSString(h.hostname), safeNSString(h.os_name)]];
        name.font = [NSFont systemFontOfSize:14 weight:NSFontWeightBold];
        name.textColor = kTextBody();
        name.lineBreakMode = NSLineBreakByTruncatingTail;
        name.translatesAutoresizingMaskIntoConstraints = NO;

        NSTextField* meta = [NSTextField labelWithString:[NSString stringWithFormat:@"%@:%u  ·  %ux%u  ·  %@%@",
                                                          safeNSString(h.ip), h.tcp_port, h.width, h.height,
                                                          safeNSString(h.encoder),
                                                          isPaired ? @"  ·  Paired" : @""]];
        meta.font = [NSFont monospacedSystemFontOfSize:11 weight:NSFontWeightRegular];
        meta.textColor = kTextMono();
        meta.lineBreakMode = NSLineBreakByTruncatingTail;
        meta.translatesAutoresizingMaskIntoConstraints = NO;

        NDPillButton* useBtn = [NDPillButton buttonWithTitle:(isPaired ? @"Connect" : @"Select")
                                                      symbol:nil
                                                       style:(isPaired ? NDButtonStylePrimaryCoral : NDButtonStyleSecondaryDark)
                                                      target:self
                                                      action:@selector(deviceCardClicked:)];
        useBtn.tag = static_cast<NSInteger>(i);
        useBtn.translatesAutoresizingMaskIntoConstraints = NO;

        [cv addSubview:dot];
        [cv addSubview:name];
        [cv addSubview:meta];
        [cv addSubview:useBtn];

        [NSLayoutConstraint activateConstraints:@[
            [dot.leadingAnchor constraintEqualToAnchor:cv.leadingAnchor constant:16],
            [dot.topAnchor constraintEqualToAnchor:cv.topAnchor constant:18],
            [dot.widthAnchor constraintEqualToConstant:8],
            [dot.heightAnchor constraintEqualToConstant:8],

            [name.leadingAnchor constraintEqualToAnchor:dot.trailingAnchor constant:9],
            [name.trailingAnchor constraintLessThanOrEqualToAnchor:useBtn.leadingAnchor constant:-10],
            [name.centerYAnchor constraintEqualToAnchor:dot.centerYAnchor],

            [meta.topAnchor constraintEqualToAnchor:name.bottomAnchor constant:4],
            [meta.leadingAnchor constraintEqualToAnchor:name.leadingAnchor],
            [meta.trailingAnchor constraintLessThanOrEqualToAnchor:useBtn.leadingAnchor constant:-10],
            [meta.bottomAnchor constraintEqualToAnchor:cv.bottomAnchor constant:-14],

            [useBtn.centerYAnchor constraintEqualToAnchor:cv.centerYAnchor],
            [useBtn.trailingAnchor constraintEqualToAnchor:cv.trailingAnchor constant:-15],
            [useBtn.widthAnchor constraintEqualToConstant:92],
            [useBtn.heightAnchor constraintEqualToConstant:28]
        ]];
        [_deviceCardsStack addArrangedSubview:card];
    }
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
    NSString* subStr = [NSString stringWithFormat:@"%@  ·  ~/Downloads/RaguDesk", lanIp];

    _hostSubLabel = [NSTextField labelWithString:subStr];
    _hostSubLabel.font = [NSFont monospacedSystemFontOfSize:11 weight:NSFontWeightRegular];
    _hostSubLabel.textColor = kTextMono();
    _hostSubLabel.translatesAutoresizingMaskIntoConstraints = NO;
    [page addSubview:_hostSubLabel];

    _hostToggleBtn = [NDPillButton buttonWithTitle:@"Start Mac Host"
                                            symbol:@"play.fill"
                                             style:NDButtonStylePrimaryCoral
                                            target:self
                                            action:@selector(toggleHostClicked:)];
    _hostToggleBtn.translatesAutoresizingMaskIntoConstraints = NO;
    [page addSubview:_hostToggleBtn];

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

    NSTextField* pinFootIp = [NSTextField labelWithString:subStr];
    pinFootIp.font = [NSFont monospacedSystemFontOfSize:11 weight:NSFontWeightRegular];
    pinFootIp.textColor = kTextMono();
    pinFootIp.lineBreakMode = NSLineBreakByTruncatingTail;
    pinFootIp.translatesAutoresizingMaskIntoConstraints = NO;
    [phv addSubview:pinFootIp];

    auto pairedCnt = novadesk::list_trusted_clients().size();
    _hostPairedLabel = [NSTextField labelWithString:[NSString stringWithFormat:@"%zu %s",
                                                     pairedCnt, pairedCnt == 1 ? "paired device" : "paired devices"]];
    _hostPairedLabel.font = [NSFont systemFontOfSize:11.5];
    _hostPairedLabel.textColor = kTextMuted();
    _hostPairedLabel.translatesAutoresizingMaskIntoConstraints = NO;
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
    [pcv addSubview:permKicker];

    NSTextField* scrKey = [NSTextField labelWithString:@"Screen Recording"];
    scrKey.font = [NSFont systemFontOfSize:12 weight:NSFontWeightMedium];
    scrKey.textColor = kTextSec();
    scrKey.translatesAutoresizingMaskIntoConstraints = NO;
    [pcv addSubview:scrKey];

    _permScreenLabel = [NSTextField labelWithString:@"Checking..."];
    _permScreenLabel.font = [NSFont monospacedSystemFontOfSize:11.5 weight:NSFontWeightSemibold];
    _permScreenLabel.translatesAutoresizingMaskIntoConstraints = NO;
    [pcv addSubview:_permScreenLabel];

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

        [_hostToggleBtn.centerYAnchor constraintEqualToAnchor:hdr.centerYAnchor constant:6],
        [_hostToggleBtn.trailingAnchor constraintEqualToAnchor:page.trailingAnchor constant:-24],
        [_hostToggleBtn.widthAnchor constraintEqualToConstant:148],
        [_hostToggleBtn.heightAnchor constraintEqualToConstant:32],

        // Pin Hero Card
        [pinHero.topAnchor constraintEqualToAnchor:_hostSubLabel.bottomAnchor constant:14],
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

        [scrKey.topAnchor constraintEqualToAnchor:permKicker.bottomAnchor constant:11],
        [scrKey.leadingAnchor constraintEqualToAnchor:pcv.leadingAnchor constant:16],

        [scrRight.centerYAnchor constraintEqualToAnchor:scrKey.centerYAnchor],
        [scrRight.trailingAnchor constraintEqualToAnchor:pcv.trailingAnchor constant:-16],

        [axKey.topAnchor constraintEqualToAnchor:scrKey.bottomAnchor constant:10],
        [axKey.leadingAnchor constraintEqualToAnchor:pcv.leadingAnchor constant:16],
        [axKey.bottomAnchor constraintEqualToAnchor:pcv.bottomAnchor constant:-14],

        [_permAxLabel.centerYAnchor constraintEqualToAnchor:axKey.centerYAnchor],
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
    sub.translatesAutoresizingMaskIntoConstraints = NO;
    [page addSubview:sub];

    NSScrollView* scroll = [[NSScrollView alloc] init];
    scroll.hasVerticalScroller = YES;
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

    _codecPopup = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(0, 0, 240, 26) pullsDown:NO];
    [_codecPopup addItemsWithTitles:@[@"H.264 Hardware", @"HEVC (H.265) Hardware"]];
    _codecPopup.target = self;
    _codecPopup.action = @selector(streamPrefChanged:);

    _fpsPopup = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(0, 0, 240, 26) pullsDown:NO];
    [_fpsPopup addItemsWithTitles:@[@"30 FPS", @"60 FPS", @"75 FPS", @"120 FPS"]];
    [_fpsPopup selectItemAtIndex:1];
    _fpsPopup.target = self;
    _fpsPopup.action = @selector(streamPrefChanged:);

    _bitrateLabel = [NSTextField labelWithString:@"Default Bitrate: 15 Mbps"];
    _bitrateLabel.font = [NSFont systemFontOfSize:12 weight:NSFontWeightMedium];
    _bitrateLabel.textColor = kTextSec();
    _bitrateSlider = [NSSlider sliderWithValue:15 minValue:5 maxValue:60 target:self action:@selector(bitrateChanged:)];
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
    [customLbl.widthAnchor constraintEqualToConstant:156].active = YES;
    NSTextField* xLbl = [NSTextField labelWithString:@"×"];
    xLbl.textColor = kTextSec();
    NSTextField* hintLbl = [NSTextField labelWithString:@"(640–4096 × 480–2160)"];
    hintLbl.font = [NSFont systemFontOfSize:11];
    hintLbl.textColor = kTextMuted();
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
        [tf.widthAnchor constraintEqualToConstant:156].active = YES;
        [v.widthAnchor constraintEqualToConstant:305].active = YES;
        NSStackView* r = [NSStackView stackViewWithViews:@[tf, v]];
        r.spacing = 12;
        [parent addArrangedSubview:r];
    };
    addPair(vStack, @"Video Codec", _codecPopup);
    addPair(vStack, @"Target Refresh Rate", _fpsPopup);

    [_bitrateSlider.widthAnchor constraintEqualToConstant:305].active = YES;
    [_bitrateLabel.widthAnchor constraintEqualToConstant:156].active = YES;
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
    _cmdCtrlCheck = [NDToggleSwitch switchWithOn:YES emerald:NO target:self action:@selector(streamPrefChanged:)];

    auto makeSwitchRow = ^NSView*(NSString* title, NDToggleSwitch* sw) {
        NSView* r = [[NSView alloc] init];
        r.translatesAutoresizingMaskIntoConstraints = NO;
        NSTextField* lbl = [NSTextField labelWithString:title];
        lbl.font = [NSFont systemFontOfSize:12 weight:NSFontWeightMedium];
        lbl.textColor = kTextBody();
        lbl.lineBreakMode = NSLineBreakByTruncatingTail;
        lbl.translatesAutoresizingMaskIntoConstraints = NO;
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
    [aStack addArrangedSubview:makeSwitchRow(@"Stream System Audio (48 kHz Stereo)", _audioCheck)];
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
    dirVal.translatesAutoresizingMaskIntoConstraints = NO;

    NDPillButton* openDlBtn = [NDPillButton buttonWithTitle:@"Open Folder"
                                                     symbol:@"folder.fill"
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
        [openDlBtn.widthAnchor constraintEqualToConstant:124],
        [openDlBtn.heightAnchor constraintEqualToConstant:28],
        [dirVal.trailingAnchor constraintEqualToAnchor:openDlBtn.leadingAnchor constant:-10],
        [dirVal.centerYAnchor constraintEqualToAnchor:dirRow.centerYAnchor]
    ]];
    [aStack addArrangedSubview:dirRow];

    [NSLayoutConstraint activateConstraints:@[
        [hdr.topAnchor constraintEqualToAnchor:page.topAnchor constant:26],
        [hdr.leadingAnchor constraintEqualToAnchor:page.leadingAnchor constant:24],

        [sub.topAnchor constraintEqualToAnchor:hdr.bottomAnchor constant:3],
        [sub.leadingAnchor constraintEqualToAnchor:page.leadingAnchor constant:24],

        [scroll.topAnchor constraintEqualToAnchor:sub.bottomAnchor constant:14],
        [scroll.leadingAnchor constraintEqualToAnchor:page.leadingAnchor constant:24],
        [scroll.trailingAnchor constraintEqualToAnchor:page.trailingAnchor constant:-24],
        [scroll.bottomAnchor constraintEqualToAnchor:page.bottomAnchor constant:-16],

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
// Right Drawer: File Transfers (Collapsible 288pt panel matching Linux)
// ============================================================================
- (NSView*)buildFileTransfersDrawer {
    NSView* drawer = [[NSView alloc] init];
    drawer.wantsLayer = YES;
    drawer.layer.backgroundColor = kBgSidebar().CGColor;
    drawer.translatesAutoresizingMaskIntoConstraints = NO;

    NSView* leftBorder = [[NSView alloc] init];
    leftBorder.wantsLayer = YES;
    leftBorder.layer.backgroundColor = kBorderHair(0.08).CGColor;
    leftBorder.translatesAutoresizingMaskIntoConstraints = NO;
    [drawer addSubview:leftBorder];

    NSTextField* title = [NSTextField labelWithString:@"File Transfers"];
    title.font = [NSFont systemFontOfSize:15 weight:NSFontWeightBold];
    title.textColor = kTextPrimary();
    title.translatesAutoresizingMaskIntoConstraints = NO;
    [drawer addSubview:title];

    NSTextField* sub = [NSTextField labelWithString:@"Historial y progreso"];
    sub.font = [NSFont systemFontOfSize:11.5];
    sub.textColor = kTextMuted();
    sub.translatesAutoresizingMaskIntoConstraints = NO;
    [drawer addSubview:sub];

    NDIconButton* btnFolder = [NDIconButton iconButtonWithSymbol:@"folder.fill"
                                                         tooltip:@"Open ~/Downloads/RaguDesk"
                                                          target:self
                                                          action:@selector(openDownloadsFolderClicked:)];
    NDIconButton* btnClose = [NDIconButton iconButtonWithSymbol:@"xmark"
                                                        tooltip:@"Hide File Transfers"
                                                         target:self
                                                         action:@selector(hideDrawerClicked:)];
    [drawer addSubview:btnFolder];
    [drawer addSubview:btnClose];

    NSScrollView* scroll = [[NSScrollView alloc] init];
    scroll.hasVerticalScroller = YES;
    scroll.drawsBackground = NO;
    scroll.translatesAutoresizingMaskIntoConstraints = NO;
    [drawer addSubview:scroll];

    NDFlippedView* doc = [[NDFlippedView alloc] init];
    doc.translatesAutoresizingMaskIntoConstraints = NO;
    scroll.documentView = doc;

    _transfersStack = [[NSStackView alloc] init];
    _transfersStack.orientation = NSUserInterfaceLayoutOrientationVertical;
    _transfersStack.alignment = NSLayoutAttributeLeading;
    _transfersStack.spacing = 8;
    _transfersStack.translatesAutoresizingMaskIntoConstraints = NO;
    [doc addSubview:_transfersStack];

    _drawerHintLabel = [NSTextField labelWithString:@"E2EE SHA-256 verified transfers"];
    _drawerHintLabel.font = [NSFont systemFontOfSize:11];
    _drawerHintLabel.textColor = kTextMuted();
    _drawerHintLabel.lineBreakMode = NSLineBreakByTruncatingTail;
    _drawerHintLabel.translatesAutoresizingMaskIntoConstraints = NO;
    [drawer addSubview:_drawerHintLabel];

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
    [drawer addSubview:_dropZone];

    [NSLayoutConstraint activateConstraints:@[
        [leftBorder.topAnchor constraintEqualToAnchor:drawer.topAnchor],
        [leftBorder.bottomAnchor constraintEqualToAnchor:drawer.bottomAnchor],
        [leftBorder.leadingAnchor constraintEqualToAnchor:drawer.leadingAnchor],
        [leftBorder.widthAnchor constraintEqualToConstant:1],

        [title.topAnchor constraintEqualToAnchor:drawer.topAnchor constant:26],
        [title.leadingAnchor constraintEqualToAnchor:drawer.leadingAnchor constant:16],

        [sub.topAnchor constraintEqualToAnchor:title.bottomAnchor constant:2],
        [sub.leadingAnchor constraintEqualToAnchor:drawer.leadingAnchor constant:16],

        [btnClose.centerYAnchor constraintEqualToAnchor:title.centerYAnchor constant:2],
        [btnClose.trailingAnchor constraintEqualToAnchor:drawer.trailingAnchor constant:-14],

        [btnFolder.centerYAnchor constraintEqualToAnchor:btnClose.centerYAnchor],
        [btnFolder.trailingAnchor constraintEqualToAnchor:btnClose.leadingAnchor constant:-4],

        [scroll.topAnchor constraintEqualToAnchor:sub.bottomAnchor constant:12],
        [scroll.leadingAnchor constraintEqualToAnchor:drawer.leadingAnchor constant:14],
        [scroll.trailingAnchor constraintEqualToAnchor:drawer.trailingAnchor constant:-14],
        [scroll.bottomAnchor constraintEqualToAnchor:_drawerHintLabel.topAnchor constant:-10],

        [doc.widthAnchor constraintEqualToAnchor:scroll.contentView.widthAnchor],
        [_transfersStack.topAnchor constraintEqualToAnchor:doc.topAnchor],
        [_transfersStack.leadingAnchor constraintEqualToAnchor:doc.leadingAnchor],
        [_transfersStack.trailingAnchor constraintEqualToAnchor:doc.trailingAnchor],
        [_transfersStack.bottomAnchor constraintEqualToAnchor:doc.bottomAnchor],

        [_drawerHintLabel.leadingAnchor constraintEqualToAnchor:drawer.leadingAnchor constant:14],
        [_drawerHintLabel.trailingAnchor constraintEqualToAnchor:drawer.trailingAnchor constant:-14],
        [_drawerHintLabel.bottomAnchor constraintEqualToAnchor:_dropZone.topAnchor constant:-7],

        [_dropZone.leadingAnchor constraintEqualToAnchor:drawer.leadingAnchor constant:14],
        [_dropZone.trailingAnchor constraintEqualToAnchor:drawer.trailingAnchor constant:-14],
        [_dropZone.bottomAnchor constraintEqualToAnchor:drawer.bottomAnchor constant:-14]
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
        arrow.font = [NSFont systemFontOfSize:13 weight:NSFontWeightHeavy];
        arrow.textColor = t.incoming ? kCoralEnd() : kEmerald();
        arrow.translatesAutoresizingMaskIntoConstraints = NO;

        NSTextField* fname = [NSTextField labelWithString:safeNSString(t.filename)];
        fname.font = [NSFont systemFontOfSize:12 weight:NSFontWeightSemibold];
        fname.textColor = kTextBody();
        fname.lineBreakMode = NSLineBreakByTruncatingMiddle;
        fname.translatesAutoresizingMaskIntoConstraints = NO;

        NSString* speedStr = (!t.completed && !t.failed && t.speedMBps > 0.05)
            ? [NSString stringWithFormat:@"%.1f MB/s", t.speedMBps]
            : formatByteCount(t.totalBytes);
        NSTextField* speed = [NSTextField labelWithString:speedStr];
        speed.font = [NSFont monospacedDigitSystemFontOfSize:11 weight:NSFontWeightRegular];
        speed.textColor = kTextSec();
        speed.translatesAutoresizingMaskIntoConstraints = NO;

        double frac = t.completed ? 1.0 : ((t.totalBytes > 0) ? static_cast<double>(t.bytesDone) / static_cast<double>(t.totalBytes) : 0.0);
        frac = std::clamp(frac, 0.0, 1.0);
        NDProgressBarView* pb = [[NDProgressBarView alloc] initWithFrame:NSZeroRect];
        pb.fraction = frac;

        NSTextField* status = nil;
        if (t.failed) {
            status = [NSTextField labelWithString:@"Transfer failed"];
            status.textColor = kFailRed();
            status.font = [NSFont systemFontOfSize:11 weight:NSFontWeightSemibold];
        } else if (t.completed) {
            status = [NSTextField labelWithString:@"✓ 100% Completed"];
            status.textColor = kEmerald();
            status.font = [NSFont systemFontOfSize:11 weight:NSFontWeightSemibold];
        } else {
            status = [NSTextField labelWithString:[NSString stringWithFormat:@"%.0f%% transferring", frac * 100.0]];
            status.textColor = kTextMuted();
            status.font = [NSFont systemFontOfSize:11];
        }
        status.lineBreakMode = NSLineBreakByTruncatingTail;
        status.translatesAutoresizingMaskIntoConstraints = NO;

        [cv addSubview:arrow];
        [cv addSubview:fname];
        [cv addSubview:speed];
        [cv addSubview:pb];
        [cv addSubview:status];

        NDPillButton* openBtn = nil;
        if (t.completed) {
            openBtn = [NDPillButton buttonWithTitle:@"Open Folder"
                                             symbol:nil
                                              style:NDButtonStyleSecondaryDark
                                             target:self
                                             action:@selector(openTransferFolderClicked:)];
            openBtn.tag = static_cast<NSInteger>(i);
            openBtn.font = [NSFont systemFontOfSize:10.5 weight:NSFontWeightSemibold];
            openBtn.translatesAutoresizingMaskIntoConstraints = NO;
            [cv addSubview:openBtn];
        }

        [NSLayoutConstraint activateConstraints:@[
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
            [status.leadingAnchor constraintEqualToAnchor:cv.leadingAnchor constant:10],
            [status.bottomAnchor constraintEqualToAnchor:cv.bottomAnchor constant:-9]
        ]];

        if (openBtn) {
            [NSLayoutConstraint activateConstraints:@[
                [openBtn.centerYAnchor constraintEqualToAnchor:status.centerYAnchor],
                [openBtn.trailingAnchor constraintEqualToAnchor:cv.trailingAnchor constant:-10],
                [openBtn.widthAnchor constraintEqualToConstant:82],
                [openBtn.heightAnchor constraintEqualToConstant:22],
                [status.trailingAnchor constraintLessThanOrEqualToAnchor:openBtn.leadingAnchor constant:-6]
            ]];
        } else {
            [status.trailingAnchor constraintLessThanOrEqualToAnchor:cv.trailingAnchor constant:-10].active = YES;
        }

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
    _pageSettings.hidden = (idx != 2);
    _navDevices.navActive = (idx == 0);
    _navHost.navActive = (idx == 1);
    _navSettings.navActive = (idx == 2);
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
    _drawerWidthConstraint.constant = _drawerVisible ? 288.0 : 0.0;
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

    if ([ud objectForKey:@"pref_codec"]) {
        NSInteger c = [ud integerForKey:@"pref_codec"];
        if (c >= 0 && c < _codecPopup.numberOfItems) [_codecPopup selectItemAtIndex:c];
    }
    if ([ud objectForKey:@"pref_fps_idx"]) {
        NSInteger f = [ud integerForKey:@"pref_fps_idx"];
        if (f >= 0 && f < _fpsPopup.numberOfItems) [_fpsPopup selectItemAtIndex:f];
    }
    if ([ud objectForKey:@"pref_bitrate_mbps"]) {
        int br = static_cast<int>([ud integerForKey:@"pref_bitrate_mbps"]);
        br = std::clamp(br, 5, 60);
        _bitrateSlider.intValue = br;
        _bitrateLabel.stringValue = [NSString stringWithFormat:@"Default Bitrate: %d Mbps", br];
    }
    if ([ud objectForKey:@"pref_audio_enabled"]) {
        _audioCheck.state = [ud boolForKey:@"pref_audio_enabled"] ? NSControlStateValueOn : NSControlStateValueOff;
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
}

- (void)saveStreamPrefs {
    NSUserDefaults* ud = [NSUserDefaults standardUserDefaults];
    [ud setInteger:_codecPopup.indexOfSelectedItem forKey:@"pref_codec"];
    [ud setInteger:_fpsPopup.indexOfSelectedItem forKey:@"pref_fps_idx"];
    [ud setInteger:_bitrateSlider.intValue forKey:@"pref_bitrate_mbps"];
    [ud setBool:(_audioCheck.state == NSControlStateValueOn) forKey:@"pref_audio_enabled"];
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
- (void)deviceCardClicked:(NSButton*)sender {
    novadesk::DiscoveredHost chosen;
    bool found = false;
    {
        std::lock_guard<std::mutex> lk(_discMu);
        NSInteger idx = sender.tag;
        if (idx >= 0 && static_cast<size_t>(idx) < _hosts.size()) {
            chosen = _hosts[static_cast<size_t>(idx)];
            found = true;
        }
    }
    if (!found) return;

    NSString* ip = safeNSString(chosen.ip);
    _ipField.stringValue = ip;
    _portField.stringValue = [NSString stringWithFormat:@"%u", chosen.tcp_port];

    novadesk::SavedDevice paired;
    if (novadesk::find_saved_device(chosen.host_id.empty() ? chosen.ip : chosen.host_id, paired) ||
        novadesk::find_saved_device(chosen.ip, paired)) {
        [self connectToHostIP:ip
                         port:chosen.tcp_port
                          pin:@""
                 trustedToken:safeNSString(paired.token)];
    } else {
        [_mainWindow makeFirstResponder:_pinField];
        _statusLabel.stringValue = [NSString stringWithFormat:@"Selected %@ — enter 6-digit PIN once to pair.",
                                    safeNSString(chosen.hostname)];
    }
}

- (void)savedConnectClicked:(NSButton*)sender {
    NSInteger idx = sender.tag;
    if (idx < 0 || static_cast<size_t>(idx) >= _savedDevices.size()) return;
    const auto& d = _savedDevices[static_cast<size_t>(idx)];
    NSString* ip = safeNSString(d.ip);
    _ipField.stringValue = ip;
    _portField.stringValue = [NSString stringWithFormat:@"%u", d.port];
    [self connectToHostIP:ip
                     port:d.port
                      pin:@""
             trustedToken:safeNSString(d.token)];
}

- (void)savedFilesClicked:(NSButton*)sender {
    NSInteger idx = sender.tag;
    if (idx < 0 || static_cast<size_t>(idx) >= _savedDevices.size()) return;
    const auto& d = _savedDevices[static_cast<size_t>(idx)];
    NSString* ip = safeNSString(d.ip);
    _ipField.stringValue = ip;
    _portField.stringValue = [NSString stringWithFormat:@"%u", d.port];
    [self openFilesForHostIP:ip
                        port:d.port
                         pin:@""
                trustedToken:safeNSString(d.token)];
}

- (void)savedUnpairClicked:(NSButton*)sender {
    NSInteger idx = sender.tag;
    if (idx < 0 || static_cast<size_t>(idx) >= _savedDevices.size()) return;
    novadesk::remove_saved_device(_savedDevices[static_cast<size_t>(idx)].host_id);
    [self rebuildDeviceCards];
    [self updatePairedCountLabel];
    _statusLabel.stringValue = @"Device unpaired. PIN will be requested on next connection.";
}

- (void)scanClicked:(id)sender {
    (void)sender;
    _scanner.send_probe();
}

- (void)streamPrefChanged:(id)sender {
    (void)sender;
    _resScalePopup.enabled = (_matchResCheck.state == NSControlStateValueOn);
    _customResRow.hidden = !(_matchResCheck.state == NSControlStateValueOn && _resScalePopup.indexOfSelectedItem == 15);
    [self saveStreamPrefs];
}

- (void)bitrateChanged:(id)sender {
    (void)sender;
    _bitrateLabel.stringValue = [NSString stringWithFormat:@"Default Bitrate: %d Mbps", _bitrateSlider.intValue];
    [self saveStreamPrefs];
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

    int fpsVals[4] = {30, 60, 75, 120};
    NSInteger fidx = _fpsPopup.indexOfSelectedItem;
    opts.stream.target_fps = static_cast<uint16_t>(fpsVals[(fidx >= 0 && fidx < 4) ? fidx : 1]);
    opts.stream.bitrate_kbps = static_cast<uint32_t>(_bitrateSlider.intValue * 1000);
    opts.stream.video_codec = (_codecPopup.indexOfSelectedItem == 1)
                                  ? novadesk::VideoCodec::HEVC
                                  : novadesk::VideoCodec::H264;
    opts.stream.audio_codec = novadesk::AudioCodec::IMA_ADPCM;
    opts.stream.audio_enabled = (_audioCheck.state == NSControlStateValueOn) ? 1 : 0;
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
        if (s) [s rebuildDeviceCards];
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
    for (NSUInteger i = 0; i < _pinKeycaps.count; ++i) {
        _pinKeycaps[i].stringValue = (i < _currentHostPin.length)
            ? [_currentHostPin substringWithRange:NSMakeRange(i, 1)]
            : @"0";
    }
}

- (void)setHostStatusPillOnline:(BOOL)online port:(uint16_t)port {
    if (online) {
        _hostStatusPill.fillColor = kEmeraldBg();
        _hostStatusPill.borderColor = kEmeraldBdr();
        _hostStatusPillLabel.textColor = kEmerald();
        _hostStatusPillLabel.stringValue = [NSString stringWithFormat:@"● Online : %u", port];
    } else {
        _hostStatusPill.fillColor = kBgPillVer();
        _hostStatusPill.borderColor = kBorderHair(0.10);
        _hostStatusPillLabel.textColor = kTextSec();
        _hostStatusPillLabel.stringValue = @"● Offline";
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
    }
}

- (void)toggleHostClicked:(id)sender {
    (void)sender;
    if (_hostEngine && _hostEngine->is_running()) {
        [_hostStatusTimer invalidate];
        _hostStatusTimer = nil;
        _hostEngine->stop();
        _hostEngine.reset();
        _hostToggleBtn.pillStyle = NDButtonStylePrimaryCoral;
        _hostToggleBtn.title = @"Start Mac Host";
        _sidebarQuitBtn.title = @"Quit RaguDesk";
        [self setHostStatusPillOnline:NO port:0];
        _hostDisconnectBtn.enabled = NO;
        _hostStatusLabel.stringValue = @"Host Offline.";
        _hostMetricRes.stringValue = @"Standby";
        _hostMetricFps.stringValue = @"—";
        _hostMetricEnc.stringValue = @"—";
        _hostMetricBw.stringValue = @"—";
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
    __weak NDAppDelegate* weakSelf = self;
    _hostEngine->on_file_transfer = [weakSelf](const novadesk::FileTransferEvent& ev) {
        NSString* fn = safeNSString(ev.filename);
        NSString* fp = safeNSString(ev.full_path);
        dispatch_async(dispatch_get_main_queue(), ^{
            NDAppDelegate* s = weakSelf;
            if (s) {
                [s upsertTransferId:ev.transfer_id filename:fn fullPath:fp
                           incoming:ev.incoming ? YES : NO
                          bytesDone:ev.bytes_done totalBytes:ev.total_bytes
                          completed:ev.completed ? YES : NO
                             failed:ev.failed ? YES : NO];
            }
        });
    };

    novadesk::HostOptions opts;
    opts.os_name = "macos";
    opts.pin = _currentHostPin ? _currentHostPin.UTF8String : "";
    opts.enable_audio = false;
    opts.virtual_display_mode = 0;
    if (_hostEngine->start(opts)) {
        _hostToggleBtn.pillStyle = NDButtonStyleDangerSubtle;
        _hostToggleBtn.title = @"Stop Mac Host";
        _sidebarQuitBtn.title = @"Stop Host & Exit";
        [self setHostStatusPillOnline:YES port:opts.tcp_port];
        [self updateHostStatusTimer];
        _hostStatusTimer = [NSTimer scheduledTimerWithTimeInterval:1.0
                                                            target:self
                                                          selector:@selector(updateHostStatusTimer)
                                                          userInfo:nil
                                                           repeats:YES];
    } else {
        _hostEngine.reset();
        _hostStatusLabel.stringValue = @"Failed to start host (port 47989 may be in use).";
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
