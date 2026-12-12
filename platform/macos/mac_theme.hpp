#pragma once

#import <Cocoa/Cocoa.h>

// Shared sRGB colors for the native launcher, streaming HUD and file manager.
namespace ragudesk_ui {
inline NSColor* rgb(unsigned hex, CGFloat alpha = 1) {
    return [NSColor colorWithSRGBRed:((hex >> 16) & 255) / 255.0
                              green:((hex >> 8) & 255) / 255.0
                               blue:(hex & 255) / 255.0
                              alpha:alpha];
}
inline NSColor* kBgTop()       { return rgb(0x0B1323); }
inline NSColor* kBgBottom()    { return rgb(0x090E19); }
inline NSColor* kBgSidebar()   { return rgb(0x0E1626); }
inline NSColor* kBgSurface(CGFloat alpha = 1) { return rgb(0x131F32, alpha); }
inline NSColor* kBgPinHero()   { return rgb(0x142338); }
inline NSColor* kBgInput()     { return rgb(0x0A1221); }
inline NSColor* kBgSecondary() { return rgb(0x1D2C43); }
inline NSColor* kBgSecHover()  { return rgb(0x293C59); }
inline NSColor* kBgNavHover()  { return rgb(0x182740); }
inline NSColor* kBgPillVer()   { return rgb(0x1A2841); }
inline NSColor* kBgDropZone()  { return rgb(0x101D31); }
inline NSColor* kBorderHair(CGFloat a = 0.08) { return rgb(0x9BBDF2, a * 1.6); }
inline NSColor* kStroke()      { return rgb(0x263751); }
inline NSColor* kMint()        { return rgb(0x51E4CC); }
inline NSColor* kMintLight()   { return rgb(0x7EEDD5); }
inline NSColor* kAccentBorder(CGFloat a = 0.40) { return rgb(0x51E4CC, a); }
inline NSColor* kEmerald()     { return rgb(0x58E5B6); }
inline NSColor* kEmeraldBar()  { return rgb(0x43D6B2); }
inline NSColor* kEmeraldBg()   { return rgb(0x113436); }
inline NSColor* kEmeraldBdr()  { return rgb(0x51E4CC, 0.32); }
inline NSColor* kFailRed()     { return rgb(0xFF887F); }
inline NSColor* kTextPrimary() { return rgb(0xF1F7FF); }
inline NSColor* kTextBody()    { return rgb(0xE2ECFA); }
inline NSColor* kTextSec()     { return rgb(0x9BADCA); }
inline NSColor* kTextBtnSec()  { return rgb(0xDFEAFA); }
inline NSColor* kTextMuted()   { return rgb(0x90A4C1); }
inline NSColor* kTextMono()    { return rgb(0xB6C5DA); }
inline NSColor* kTextFooter()  { return rgb(0x839ABC); }
inline NSColor* kTrough()      { return rgb(0x203049); }
inline NSColor* kLilac()       { return rgb(0xA49AFF); }
inline NSColor* kLilacText()   { return rgb(0xC6BFFF); }
inline NSColor* kLilacBg()     { return rgb(0xA49AFF, 0.14); }
inline NSColor* kLilacBdr()    { return rgb(0xA49AFF, 0.34); }

inline void drawDisplayMark(NSRect bounds) {
    const CGFloat w = bounds.size.width, h = bounds.size.height;
    NSBezierPath* back = [NSBezierPath bezierPathWithRoundedRect:
        NSMakeRect(w * 0.33, h * 0.36, w * 0.61, h * 0.50) xRadius:w * 0.10 yRadius:h * 0.10];
    back.lineWidth = w * 0.085;
    [kLilac() setStroke];
    [back stroke];
    NSBezierPath* front = [NSBezierPath bezierPathWithRoundedRect:
        NSMakeRect(w * 0.06, h * 0.14, w * 0.61, h * 0.50) xRadius:w * 0.10 yRadius:h * 0.10];
    front.lineWidth = w * 0.085;
    [kBgSidebar() setFill];
    [front fill];
    [kMint() setStroke];
    [front stroke];
}
} // namespace ragudesk_ui
