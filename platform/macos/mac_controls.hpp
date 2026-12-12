#pragma once

#import "mac_theme.hpp"
#import "mac_strings.hpp"

typedef NS_ENUM(NSInteger, NDButtonStyle) {
    NDButtonStylePrimary = 0,
    NDButtonStyleSecondaryDark = 1,
    NDButtonStyleDangerSubtle = 2,
    NDButtonStyleFilterIdle = 3,
    NDButtonStyleFilterActive = 4,
    NDButtonStyleLilac = 5,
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

@interface NDProgressBarView : NSView
@property(nonatomic, assign) double fraction; // 0.0 .. 1.0
@end
