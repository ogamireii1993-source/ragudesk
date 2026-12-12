#import "mac_controls.hpp"
#import <QuartzCore/QuartzCore.h>

#include <algorithm>

using namespace ragudesk_ui;

@implementation NDPillButton {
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
    b.translatesAutoresizingMaskIntoConstraints = NO;

    b->_labelView = [NSTextField labelWithString:(title ?: @"")];
    b->_labelView.font = b.font;
    b->_labelView.alignment = NSTextAlignmentCenter;
    b->_labelView.lineBreakMode = NSLineBreakByTruncatingTail;
    b->_labelView.translatesAutoresizingMaskIntoConstraints = NO;
    b.title = title ?: @"";

    NSMutableArray<NSView*>* content = [NSMutableArray array];
    if (sym.length > 0) {
        b->_iconView = [[NSImageView alloc] init];
        b->_iconView.image = [NSImage imageWithSystemSymbolName:sym accessibilityDescription:title];
        b->_iconView.symbolConfiguration = [NSImageSymbolConfiguration
            configurationWithPointSize:title.length ? 11.5 : 12.5 weight:NSFontWeightSemibold];
        b->_iconView.translatesAutoresizingMaskIntoConstraints = NO;
        [b->_iconView.widthAnchor constraintEqualToConstant:14].active = YES;
        [b->_iconView.heightAnchor constraintEqualToConstant:14].active = YES;
        [content addObject:b->_iconView];
    }
    if (!sym.length || title.length) [content addObject:b->_labelView];
    NSStackView* contentStack = [NSStackView stackViewWithViews:content];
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

- (void)refreshVisuals {
    const BOOL hot = _hovered && self.enabled;
    self.alphaValue = self.enabled ? 1.0 : 0.52;
    NSColor* fill = hot ? kBgSecHover() : kBgSecondary();
    NSColor* border = hot ? kBorderHair(0.18) : kStroke();
    NSColor* text = kTextBtnSec();
    switch (_pillStyle) {
        case NDButtonStylePrimary:
            fill = hot ? kMintLight() : kMint();
            border = nil;
            text = kBgBottom();
            break;
        case NDButtonStyleDangerSubtle:
            fill = hot ? kFailRed() : [kFailRed() colorWithAlphaComponent:0.12];
            border = [kFailRed() colorWithAlphaComponent:0.36];
            text = hot ? kBgBottom() : kFailRed();
            break;
        case NDButtonStyleFilterActive:
        case NDButtonStyleLilac:
            fill = hot ? [kLilac() colorWithAlphaComponent:0.24] : kLilacBg();
            border = kLilacBdr();
            text = hot ? kTextPrimary() : kLilacText();
            break;
        case NDButtonStyleFilterIdle:
            fill = hot ? kBgNavHover() : NSColor.clearColor;
            border = nil;
            text = hot ? kTextPrimary() : kTextSec();
            break;
        case NDButtonStyleSecondaryDark:
            break;
    }
    self.layer.backgroundColor = fill.CGColor;
    self.layer.borderWidth = border ? 1 : 0;
    self.layer.borderColor = border.CGColor;
    _labelView.textColor = text;
    _iconView.contentTintColor = text;
}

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
