#import "mac_client_window.hpp"
#import "mac_audio.hpp"
#import "mac_file_manager.hpp"
#import "mac_gamepad_client.hpp"
#import "mac_metal_view.hpp"
#import "mac_videotoolbox.hpp"
#import <CoreVideo/CoreVideo.h>

#include "../../core/audio_codec.hpp"
#include "../../core/gamepad_protocol.hpp"
#include "../../core/net_socket.hpp"
#include "../../core/relay.hpp"
#include "../../core/session.hpp"
#include "../../core/trust_store.hpp"
#include "../../core/video_transport.hpp"
#include "../common/opus_codec.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <mutex>
#include <thread>
#include <tuple>
#include <unordered_map>

namespace {
struct OutTcpMsg {
    novadesk::TcpMsgType type;
    std::vector<uint8_t> payload;
};

NSColor* ndColor(double r, double g, double b, double a = 1.0) {
    return [NSColor colorWithSRGBRed:r green:g blue:b alpha:a];
}

NSColor* kBgSidebar()   { return ndColor(0x11 / 255.0, 0x17 / 255.0, 0x22 / 255.0); }
NSColor* kBgSurface(double a = 1.0)  { return ndColor(0x16 / 255.0, 0x1E / 255.0, 0x2B / 255.0, a); }
NSColor* kBorderHair(double a = 0.08) { return ndColor(1.0, 1.0, 1.0, a); }
NSColor* kCoralBorder(double a = 0.30) { return ndColor(0xF4 / 255.0, 0xA2 / 255.0, 0x84 / 255.0, a); }
NSColor* kTextPrimary() { return ndColor(0xF8 / 255.0, 0xFA / 255.0, 0xFC / 255.0); }
NSColor* kTextSec()     { return ndColor(0x94 / 255.0, 0xA3 / 255.0, 0xB8 / 255.0); }
NSColor* kTextMuted()   { return ndColor(0x7D / 255.0, 0x8B / 255.0, 0x9D / 255.0); }
NSColor* kCoral()       { return ndColor(0xE9 / 255.0, 0x53 / 255.0, 0x4F / 255.0); }
NSColor* kEmerald()     { return ndColor(0x34 / 255.0, 0xD3 / 255.0, 0x99 / 255.0); }
NSColor* kBtnChip()     { return ndColor(1.0, 1.0, 1.0, 0.08); }

NSImage* loadRaguDeskFaviconImage() {
    static NSImage* cached = nil;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        NSString* resPath = [[NSBundle mainBundle] pathForResource:@"ragudesk-icon" ofType:@"png"];
        if (resPath.length > 0) {
            cached = [[NSImage alloc] initWithContentsOfFile:resPath];
        }
        if (!cached) {
            NSImage* appIcon = [NSApp applicationIconImage];
            if (appIcon && appIcon.isValid && appIcon.size.width > 16) {
                cached = appIcon;
            }
        }
    });
    return cached;
}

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
} // namespace

@interface NDHudDragView : NSView
@property(nonatomic, copy) void (^onDragStart)(void);
@property(nonatomic, copy) void (^onDragDelta)(CGFloat dx, CGFloat dyDown);
@property(nonatomic, copy) void (^onDragEnd)(BOOL didDrag);
@property(nonatomic, copy) void (^onClick)(NSPoint localPoint);
@property(nonatomic, copy) void (^onHoverChanged)(BOOL hovered);
@end

@implementation NDHudDragView {
    BOOL _mouseDown;
    BOOL _didDrag;
    NSPoint _downWinPt;
    NSTrackingArea* _trackArea;
}

- (NSView*)hitTest:(NSPoint)point {
    if (self.hidden || self.alphaValue <= 0.01) return nil;
    return NSPointInRect(point, self.frame) ? self : nil;
}

- (BOOL)acceptsFirstMouse:(NSEvent*)event {
    (void)event;
    return YES;
}

- (void)resetCursorRects {
    [self addCursorRect:self.bounds cursor:[NSCursor arrowCursor]];
}

- (void)updateTrackingAreas {
    [super updateTrackingAreas];
    if (_trackArea) {
        [self removeTrackingArea:_trackArea];
    }
    NSTrackingAreaOptions opts = NSTrackingMouseEnteredAndExited | NSTrackingActiveInKeyWindow |
                                 NSTrackingInVisibleRect;
    _trackArea = [[NSTrackingArea alloc] initWithRect:self.bounds options:opts owner:self userInfo:nil];
    [self addTrackingArea:_trackArea];
}

- (void)mouseEntered:(NSEvent*)event {
    (void)event;
    [[NSCursor arrowCursor] set];
    if (_onHoverChanged) _onHoverChanged(YES);
}

- (void)mouseExited:(NSEvent*)event {
    (void)event;
    if (_onHoverChanged) _onHoverChanged(NO);
}

- (void)mouseDown:(NSEvent*)event {
    _mouseDown = YES;
    _didDrag = NO;
    _downWinPt = event.locationInWindow;
    if (_onDragStart) _onDragStart();
}

- (void)mouseDragged:(NSEvent*)event {
    if (!_mouseDown) return;
    CGFloat dx = event.locationInWindow.x - _downWinPt.x;
    CGFloat dyDown = -(event.locationInWindow.y - _downWinPt.y);
    if (!_didDrag && (dx * dx + dyDown * dyDown >= 25.0)) {
        _didDrag = YES;
    }
    if (_didDrag) {
        [[NSCursor closedHandCursor] set];
        if (_onDragDelta) _onDragDelta(dx, dyDown);
    }
}

- (void)mouseUp:(NSEvent*)event {
    BOOL wasDown = _mouseDown;
    BOOL wasDrag = _didDrag;
    _mouseDown = NO;
    _didDrag = NO;
    if (!wasDown) return;
    if (wasDrag) {
        [[NSCursor arrowCursor] set];
    }
    if (_onDragEnd) _onDragEnd(wasDrag);
    if (!wasDrag && _onClick) {
        NSPoint lp = [self convertPoint:event.locationInWindow fromView:nil];
        _onClick(lp);
    }
}

- (void)rightMouseDown:(NSEvent*)event { (void)event; }
- (void)rightMouseUp:(NSEvent*)event { (void)event; }
- (void)rightMouseDragged:(NSEvent*)event { (void)event; }
- (void)otherMouseDown:(NSEvent*)event { (void)event; }
- (void)otherMouseUp:(NSEvent*)event { (void)event; }
- (void)otherMouseDragged:(NSEvent*)event { (void)event; }
- (void)scrollWheel:(NSEvent*)event { (void)event; }

@end

@interface NDHudIconView : NSView
@end

@implementation NDHudIconView
- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    NSRect b = self.bounds;
    NSImage* img = loadRaguDeskFaviconImage();
    if (img) {
        NSBezierPath* clip = [NSBezierPath bezierPathWithRoundedRect:b
                                                             xRadius:std::max<CGFloat>(4.0, b.size.width * 0.22)
                                                             yRadius:std::max<CGFloat>(4.0, b.size.height * 0.22)];
        [clip addClip];
        [img drawInRect:b fromRect:NSZeroRect operation:NSCompositingOperationSourceOver fraction:1.0];
        return;
    }
    CGFloat rad = std::max<CGFloat>(5.0, b.size.width * 0.24);
    NSBezierPath* bg = [NSBezierPath bezierPathWithRoundedRect:b xRadius:rad yRadius:rad];
    [kCoral() setFill];
    [bg fill];

    NSDictionary* attrs = @{
        NSFontAttributeName: [NSFont monospacedSystemFontOfSize:std::max<CGFloat>(9.0, b.size.width * 0.42)
                                                          weight:NSFontWeightHeavy],
        NSForegroundColorAttributeName: [NSColor whiteColor]
    };
    NSString* txt = @"RD";
    NSSize ts = [txt sizeWithAttributes:attrs];
    [txt drawAtPoint:NSMakePoint((b.size.width - ts.width) * 0.5, (b.size.height - ts.height) * 0.5)
      withAttributes:attrs];
}
@end

@interface NDHudGripView : NSView
@end

@implementation NDHudGripView
- (void)drawRect:(NSRect)dirtyRect {
    (void)dirtyRect;
    NSRect b = self.bounds;
    [kTextMuted() setFill];
    CGFloat cx = b.size.width * 0.5;
    CGFloat cy = b.size.height * 0.5;
    for (int row = -1; row <= 1; ++row) {
        CGFloat py = cy + row * 4.5 - 1.1;
        for (int col = 0; col < 2; ++col) {
            CGFloat px = cx + (col == 0 ? -2.8 : 0.8);
            [[NSBezierPath bezierPathWithOvalInRect:NSMakeRect(px, py, 2.2, 2.2)] fill];
        }
    }
}
@end

@implementation NDStreamWindowController {
    novadesk::MacConnectOptions _opts;
    void (^_onClosed)(NSString*);

    NDMetalView* _metalView;

    // Obsidian Floating Pill + Collapsible Favicon Bubble + Expandable Control Center
    NDHudDragView* _orbPill;
    NDHudIconView* _orbFaviconBox;
    NDHudGripView* _orbGripView;
    NSView* _orbDot;
    NSTextField* _orbLabel;
    NSView* _orbMinChip;
    NDHudDragView* _faviconBubble;
    NSView* _bubbleDot;
    NSView* _controlPanel;
    NSTextField* _tileFpsVal;
    NSTextField* _tileRttVal;
    NSTextField* _tileEncVal;
    NSTextField* _tileBwVal;
    NSSegmentedControl* _qualitySeg;
    NSSegmentedControl* _fpsSeg;
    NSSegmentedControl* _codecSeg;
    NSPopUpButton* _resPopup;
    NSView* _customResRow;
    NSTextField* _customWField;
    NSTextField* _customHField;
    NSPopUpButton* _displayPopup;
    NSButton* _btnAudio;
    NSButton* _btnMic;
    NSButton* _btnCmdCtrl;
    NSButton* _btnLock;
    NSButton* _btnPrivacy;
    BOOL _hudCollapsed;
    BOOL _hudDragging;
    BOOL _hudHovered;
    CGFloat _hudAnchorNX;
    CGFloat _hudAnchorNY;
    CGFloat _dragOrigLeft;
    CGFloat _dragOrigTop;
    NSLayoutConstraint* _pillLeadingC;
    NSLayoutConstraint* _pillTopC;
    NSLayoutConstraint* _bubbleLeadingC;
    NSLayoutConstraint* _bubbleTopC;
    NSLayoutConstraint* _panelLeadingC;
    NSLayoutConstraint* _panelTopC;
    BOOL _panelExpanded;
    BOOL _audioMuted;
    std::atomic<bool> _micEnabled;
    std::atomic<uint32_t> _micSeq;
    BOOL _privacyOn;
    id _keyMonitor;
    BOOL _manualMouseLock;
    BOOL _autoLockedByHost;
    BOOL _autoGameLockEnabled;

    NDFileManagerWindowController* _fileManager;
    std::mutex _dlDirMu;
    std::string _activeDownloadDir;
    std::mutex _txFileMu;
    std::unordered_map<uint32_t, std::tuple<std::string, std::string, uint64_t>> _txFiles;

    novadesk::SecureTcpChannel _tcpCh;
    novadesk::UdpSocket _udpSock;
    novadesk::Endpoint _hostUdpEp;
    uint64_t _relayBridgeToken;
    bool _udpIsRelayed;
    novadesk::SessionCipher _udpTxCipher;
    novadesk::SessionCipher _udpRxCipher;
    std::mutex _udpTxMu;
    uint64_t _udpTxSeq;
    uint32_t _sessionId;
    uint32_t _mouseSeq;
    std::atomic<uint32_t> _fileTid;
    std::vector<novadesk::RemoteDisplayInfo> _displays;
    std::mutex _peerIdMu;
    std::string _peerHostId;

    // Non-blocking outbound TCP priority queue
    std::mutex _txMu;
    std::condition_variable _txCv;
    std::deque<OutTcpMsg> _highTxQ;
    std::deque<OutTcpMsg> _lowTxQ;
    std::thread _txThread;

    // 2-slot Video Decode Queue (separates UDP rx from VideoToolbox decode)
    std::mutex _decMu;
    std::condition_variable _decCv;
    std::deque<novadesk::ReassembledFrame> _decQueue;
    std::thread _decodeThread;

    novadesk::MacVTDecoder _decoder;
    novadesk::MacAudioPlayer _audioPlayer;
    bool _audioOk;
    novadesk::MacGamepadClient _gamepadClient;
    std::atomic<uint32_t> _gamepadStateSeq;

    std::atomic<bool> _running;
    std::atomic<bool> _closed;
    std::atomic<bool> _remoteClosed;
    std::atomic<bool> _cancelTransfers;
    std::thread _udpThread;
    std::thread _tcpThread;
    std::thread _micThread;
    NSTimer* _hudTimer;
    NSTimer* _clipTimer;
    NSInteger _lastClipCount;
    std::string _lastClipText;

    std::mutex _statsMu;
    uint32_t _clientFps;
    uint32_t _rttUs;
    uint32_t _hostEncUs;
    uint32_t _decodeUs;
    uint32_t _hostBitrateKbps;
    uint32_t _lossPermille;
    std::string _hostEncoderName;
    uint16_t _streamWidth;
    uint16_t _streamHeight;
}

- (instancetype)initWithOptions:(const novadesk::MacConnectOptions&)opts
                       onClosed:(void (^)(NSString*))onClosed {
    NSRect frame = NSMakeRect(100, 100, 1280, 760);
    NSWindow* win = [[NSWindow alloc]
        initWithContentRect:frame
                  styleMask:(NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                             NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable)
                    backing:NSBackingStoreBuffered
                      defer:NO];
    win.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
    win.backgroundColor = [NSColor blackColor];
    win.title = [NSString stringWithFormat:@"RaguDesk 2.0 — %s:%u", opts.host.c_str(), opts.port];

    self = [super initWithWindow:win];
    if (self) {
        _opts = opts;
        _onClosed = [onClosed copy];
        _hudCollapsed = NO;
        _hudDragging = NO;
        _hudHovered = NO;
        _hudAnchorNX = 0.5;
        _hudAnchorNY = 0.0;
        _dragOrigLeft = 10.0;
        _dragOrigTop = 10.0;
        _panelExpanded = NO;
        _audioMuted = (opts.stream.audio_enabled == 0);
        _micEnabled = (opts.stream.mic_enabled != 0);
        _micSeq = 1;
        _privacyOn = NO;
        _manualMouseLock = NO;
        _autoLockedByHost = NO;
        _autoGameLockEnabled = YES;
        _udpTxSeq = 1;
        _mouseSeq = 1;
        _fileTid = 1;
        _gamepadStateSeq = 1;
        _running = false;
        _closed = false;
        _remoteClosed = false;
        _cancelTransfers = false;
        _activeDownloadDir = novadesk::default_downloads_dir();
        win.delegate = self;
        [self buildUI];
        [self installKeyMonitor];
    }
    return self;
}

- (void)installKeyMonitor {
    if (_keyMonitor) return;
    __weak NDStreamWindowController* weakSelf = self;
    _keyMonitor = [NSEvent addLocalMonitorForEventsMatchingMask:
        (NSEventMaskKeyDown | NSEventMaskKeyUp | NSEventMaskFlagsChanged)
        handler:^NSEvent*(NSEvent* ev) {
            NDStreamWindowController* s = weakSelf;
            if (!s || !s->_running || !s.window || ev.window != s.window ||
                !s.window.isKeyWindow || !s->_metalView) {
                return ev;
            }
            id fr = s.window.firstResponder;
            BOOL editingText = ([fr isKindOfClass:[NSText class]] ||
                                [fr isKindOfClass:[NSTextView class]]);
            if (editingText && !s->_metalView.relativeMouseMode) {
                return ev;
            }
            switch (ev.type) {
                case NSEventTypeKeyDown:
                    [s->_metalView handleKeyDownEvent:ev];
                    return nil;
                case NSEventTypeKeyUp:
                    [s->_metalView handleKeyUpEvent:ev];
                    return nil;
                case NSEventTypeFlagsChanged:
                    [s->_metalView handleFlagsChangedEvent:ev];
                    return nil;
                default:
                    return ev;
            }
        }];
}

- (void)buildUI {
    NSView* content = self.window.contentView;
    _metalView = [[NDMetalView alloc] initWithFrame:content.bounds];
    _metalView.autoresizingMask = NSViewWidthSizable | NSViewHeightSizable;
    _metalView.mapCmdToCtrl = _opts.map_cmd_to_ctrl ? YES : NO;
    [content addSubview:_metalView];

    // 1. Movable Coral-Obsidian HUD Pill + Collapsible Floating Favicon Bubble
    _orbPill = [[NDHudDragView alloc] init];
    _orbPill.wantsLayer = YES;
    _orbPill.layer.backgroundColor = [kBgSidebar() colorWithAlphaComponent:0.92].CGColor;
    _orbPill.layer.cornerRadius = 17.0;
    _orbPill.layer.borderWidth = 1.0;
    _orbPill.layer.borderColor = kBorderHair(0.14).CGColor;
    _orbPill.toolTip = @"Drag to move · Click telemetry for Controls · Click icon or — to minimize (Ctrl+Opt+H)";
    _orbPill.translatesAutoresizingMaskIntoConstraints = NO;
    [_orbPill setContentHuggingPriority:NSLayoutPriorityRequired forOrientation:NSLayoutConstraintOrientationHorizontal];
    [content addSubview:_orbPill];

    _orbFaviconBox = [[NDHudIconView alloc] init];
    _orbFaviconBox.translatesAutoresizingMaskIntoConstraints = NO;
    [_orbPill addSubview:_orbFaviconBox];

    _orbGripView = [[NDHudGripView alloc] init];
    _orbGripView.translatesAutoresizingMaskIntoConstraints = NO;
    [_orbPill addSubview:_orbGripView];

    _orbDot = [[NSView alloc] init];
    _orbDot.wantsLayer = YES;
    _orbDot.layer.backgroundColor = kEmerald().CGColor;
    _orbDot.layer.cornerRadius = 3.0;
    _orbDot.translatesAutoresizingMaskIntoConstraints = NO;
    [_orbPill addSubview:_orbDot];

    _orbLabel = [NSTextField labelWithString:@"Connecting...  ▾"];
    _orbLabel.font = [NSFont monospacedDigitSystemFontOfSize:11 weight:NSFontWeightSemibold];
    _orbLabel.textColor = kTextPrimary();
    _orbLabel.translatesAutoresizingMaskIntoConstraints = NO;
    [_orbLabel setContentCompressionResistancePriority:NSLayoutPriorityRequired forOrientation:NSLayoutConstraintOrientationHorizontal];
    [_orbPill addSubview:_orbLabel];

    _orbMinChip = [[NSView alloc] init];
    _orbMinChip.wantsLayer = YES;
    _orbMinChip.layer.backgroundColor = kBtnChip().CGColor;
    _orbMinChip.layer.cornerRadius = 10.0;
    _orbMinChip.layer.borderWidth = 0.75;
    _orbMinChip.layer.borderColor = kBorderHair(0.12).CGColor;
    _orbMinChip.translatesAutoresizingMaskIntoConstraints = NO;
    [_orbPill addSubview:_orbMinChip];

    NSTextField* minTxt = [NSTextField labelWithString:@"—"];
    minTxt.font = [NSFont systemFontOfSize:11 weight:NSFontWeightBold];
    minTxt.textColor = kTextSec();
    minTxt.alignment = NSTextAlignmentCenter;
    minTxt.translatesAutoresizingMaskIntoConstraints = NO;
    [_orbMinChip addSubview:minTxt];

    _pillLeadingC = [_orbPill.leadingAnchor constraintEqualToAnchor:content.leadingAnchor constant:10];
    _pillTopC = [_orbPill.topAnchor constraintEqualToAnchor:content.topAnchor constant:10];
    [NSLayoutConstraint activateConstraints:@[
        _pillLeadingC,
        _pillTopC,
        [_orbPill.heightAnchor constraintEqualToConstant:34],

        [_orbFaviconBox.leadingAnchor constraintEqualToAnchor:_orbPill.leadingAnchor constant:5],
        [_orbFaviconBox.centerYAnchor constraintEqualToAnchor:_orbPill.centerYAnchor],
        [_orbFaviconBox.widthAnchor constraintEqualToConstant:24],
        [_orbFaviconBox.heightAnchor constraintEqualToConstant:24],

        [_orbGripView.leadingAnchor constraintEqualToAnchor:_orbFaviconBox.trailingAnchor constant:6],
        [_orbGripView.centerYAnchor constraintEqualToAnchor:_orbPill.centerYAnchor],
        [_orbGripView.widthAnchor constraintEqualToConstant:8],
        [_orbGripView.heightAnchor constraintEqualToConstant:16],

        [_orbDot.leadingAnchor constraintEqualToAnchor:_orbGripView.trailingAnchor constant:6],
        [_orbDot.centerYAnchor constraintEqualToAnchor:_orbPill.centerYAnchor],
        [_orbDot.widthAnchor constraintEqualToConstant:6],
        [_orbDot.heightAnchor constraintEqualToConstant:6],

        [_orbLabel.leadingAnchor constraintEqualToAnchor:_orbDot.trailingAnchor constant:7],
        [_orbLabel.centerYAnchor constraintEqualToAnchor:_orbPill.centerYAnchor],

        [_orbMinChip.leadingAnchor constraintEqualToAnchor:_orbLabel.trailingAnchor constant:8],
        [_orbMinChip.trailingAnchor constraintEqualToAnchor:_orbPill.trailingAnchor constant:-6],
        [_orbMinChip.centerYAnchor constraintEqualToAnchor:_orbPill.centerYAnchor],
        [_orbMinChip.widthAnchor constraintEqualToConstant:22],
        [_orbMinChip.heightAnchor constraintEqualToConstant:22],

        [minTxt.centerXAnchor constraintEqualToAnchor:_orbMinChip.centerXAnchor],
        [minTxt.centerYAnchor constraintEqualToAnchor:_orbMinChip.centerYAnchor]
    ]];

    _faviconBubble = [[NDHudDragView alloc] init];
    _faviconBubble.wantsLayer = YES;
    _faviconBubble.layer.backgroundColor = [kBgSidebar() colorWithAlphaComponent:0.92].CGColor;
    _faviconBubble.layer.cornerRadius = 11.0;
    _faviconBubble.layer.borderWidth = 1.1;
    _faviconBubble.layer.borderColor = kBorderHair(0.16).CGColor;
    _faviconBubble.toolTip = @"RaguDesk · Click: Expand HUD · Drag: Move (Ctrl+Opt+H)";
    _faviconBubble.hidden = YES;
    _faviconBubble.translatesAutoresizingMaskIntoConstraints = NO;
    [content addSubview:_faviconBubble];

    NDHudIconView* bubbleIcon = [[NDHudIconView alloc] init];
    bubbleIcon.translatesAutoresizingMaskIntoConstraints = NO;
    [_faviconBubble addSubview:bubbleIcon];

    NSView* bubbleHalo = [[NSView alloc] init];
    bubbleHalo.wantsLayer = YES;
    bubbleHalo.layer.backgroundColor = ndColor(10 / 255.0, 12 / 255.0, 18 / 255.0, 1.0).CGColor;
    bubbleHalo.layer.cornerRadius = 5.0;
    bubbleHalo.translatesAutoresizingMaskIntoConstraints = NO;
    [_faviconBubble addSubview:bubbleHalo];

    _bubbleDot = [[NSView alloc] init];
    _bubbleDot.wantsLayer = YES;
    _bubbleDot.layer.backgroundColor = kEmerald().CGColor;
    _bubbleDot.layer.cornerRadius = 3.5;
    _bubbleDot.translatesAutoresizingMaskIntoConstraints = NO;
    [bubbleHalo addSubview:_bubbleDot];

    _bubbleLeadingC = [_faviconBubble.leadingAnchor constraintEqualToAnchor:content.leadingAnchor constant:10];
    _bubbleTopC = [_faviconBubble.topAnchor constraintEqualToAnchor:content.topAnchor constant:10];
    [NSLayoutConstraint activateConstraints:@[
        _bubbleLeadingC,
        _bubbleTopC,
        [_faviconBubble.widthAnchor constraintEqualToConstant:42],
        [_faviconBubble.heightAnchor constraintEqualToConstant:42],

        [bubbleIcon.centerXAnchor constraintEqualToAnchor:_faviconBubble.centerXAnchor],
        [bubbleIcon.centerYAnchor constraintEqualToAnchor:_faviconBubble.centerYAnchor],
        [bubbleIcon.widthAnchor constraintEqualToConstant:34],
        [bubbleIcon.heightAnchor constraintEqualToConstant:34],

        [bubbleHalo.trailingAnchor constraintEqualToAnchor:_faviconBubble.trailingAnchor constant:-2],
        [bubbleHalo.bottomAnchor constraintEqualToAnchor:_faviconBubble.bottomAnchor constant:-2],
        [bubbleHalo.widthAnchor constraintEqualToConstant:10],
        [bubbleHalo.heightAnchor constraintEqualToConstant:10],

        [_bubbleDot.centerXAnchor constraintEqualToAnchor:bubbleHalo.centerXAnchor],
        [_bubbleDot.centerYAnchor constraintEqualToAnchor:bubbleHalo.centerYAnchor],
        [_bubbleDot.widthAnchor constraintEqualToConstant:7],
        [_bubbleDot.heightAnchor constraintEqualToConstant:7]
    ]];

    // 2. Coral-Obsidian Control Center Panel
    _controlPanel = [[NSView alloc] init];
    _controlPanel.wantsLayer = YES;
    _controlPanel.layer.backgroundColor = kBgSurface(0.96).CGColor;
    _controlPanel.layer.cornerRadius = 14.0;
    _controlPanel.layer.borderWidth = 1.0;
    _controlPanel.layer.borderColor = kCoralBorder(0.30).CGColor;
    _controlPanel.hidden = YES;
    _controlPanel.translatesAutoresizingMaskIntoConstraints = NO;
    [content addSubview:_controlPanel];

    _panelLeadingC = [_controlPanel.leadingAnchor constraintEqualToAnchor:content.leadingAnchor constant:10];
    _panelTopC = [_controlPanel.topAnchor constraintEqualToAnchor:content.topAnchor constant:52];
    [NSLayoutConstraint activateConstraints:@[
        _panelLeadingC,
        _panelTopC,
        [_controlPanel.widthAnchor constraintEqualToConstant:408]
    ]];

    NSStackView* pStack = [[NSStackView alloc] init];
    pStack.orientation = NSUserInterfaceLayoutOrientationVertical;
    pStack.alignment = NSLayoutAttributeLeading;
    pStack.spacing = 10;
    pStack.edgeInsets = NSEdgeInsetsMake(14, 16, 14, 16);
    pStack.translatesAutoresizingMaskIntoConstraints = NO;
    [_controlPanel addSubview:pStack];

    [NSLayoutConstraint activateConstraints:@[
        [pStack.leadingAnchor constraintEqualToAnchor:_controlPanel.leadingAnchor],
        [pStack.trailingAnchor constraintEqualToAnchor:_controlPanel.trailingAnchor],
        [pStack.topAnchor constraintEqualToAnchor:_controlPanel.topAnchor],
        [pStack.bottomAnchor constraintEqualToAnchor:_controlPanel.bottomAnchor]
    ]];

    // 4-Tile Telemetry Strip
    auto makeMetricBox = ^NSView*(NSString* keyTxt, NSString* initVal, NSTextField* __strong* outVal) {
        NSBox* tile = [[NSBox alloc] init];
        tile.boxType = NSBoxCustom;
        tile.titlePosition = NSNoTitle;
        tile.cornerRadius = 8.0;
        tile.fillColor = kBgSidebar();
        tile.borderColor = kBorderHair(0.08);
        tile.borderWidth = 1.0;
        tile.contentViewMargins = NSZeroSize;
        tile.translatesAutoresizingMaskIntoConstraints = NO;
        [tile.widthAnchor constraintEqualToConstant:89].active = YES;
        [tile.heightAnchor constraintEqualToConstant:46].active = YES;

        NSTextField* k = [NSTextField labelWithString:keyTxt];
        k.font = [NSFont systemFontOfSize:9 weight:NSFontWeightBold];
        k.textColor = kTextMuted();
        k.translatesAutoresizingMaskIntoConstraints = NO;

        NSTextField* v = [NSTextField labelWithString:initVal];
        v.font = [NSFont monospacedDigitSystemFontOfSize:13 weight:NSFontWeightBold];
        v.textColor = kTextPrimary();
        v.lineBreakMode = NSLineBreakByTruncatingTail;
        v.translatesAutoresizingMaskIntoConstraints = NO;

        [tile.contentView addSubview:k];
        [tile.contentView addSubview:v];
        [NSLayoutConstraint activateConstraints:@[
            [k.topAnchor constraintEqualToAnchor:tile.contentView.topAnchor constant:7],
            [k.leadingAnchor constraintEqualToAnchor:tile.contentView.leadingAnchor constant:9],
            [v.bottomAnchor constraintEqualToAnchor:tile.contentView.bottomAnchor constant:-7],
            [v.leadingAnchor constraintEqualToAnchor:tile.contentView.leadingAnchor constant:9],
            [v.trailingAnchor constraintLessThanOrEqualToAnchor:tile.contentView.trailingAnchor constant:-6]
        ]];
        if (outVal) *outVal = v;
        return tile;
    };

    NSStackView* telemetryRow = [NSStackView stackViewWithViews:@[
        makeMetricBox(@"FPS", @"--", &_tileFpsVal),
        makeMetricBox(@"RTT", @"--", &_tileRttVal),
        makeMetricBox(@"ENCODE", @"--", &_tileEncVal),
        makeMetricBox(@"BITRATE", @"--", &_tileBwVal)
    ]];
    telemetryRow.spacing = 6;
    [pStack addArrangedSubview:telemetryRow];

    auto addHairline = ^{
        NSView* sep = [[NSView alloc] init];
        sep.wantsLayer = YES;
        sep.layer.backgroundColor = kBorderHair(0.08).CGColor;
        sep.translatesAutoresizingMaskIntoConstraints = NO;
        [sep.widthAnchor constraintEqualToConstant:376].active = YES;
        [sep.heightAnchor constraintEqualToConstant:1].active = YES;
        [pStack addArrangedSubview:sep];
    };
    addHairline();

    auto addRow = ^(NSString* title, NSView* ctrl) {
        NSTextField* lbl = [NSTextField labelWithString:title];
        lbl.font = [NSFont systemFontOfSize:11 weight:NSFontWeightSemibold];
        lbl.textColor = kTextSec();
        [lbl.widthAnchor constraintEqualToConstant:68].active = YES;
        NSStackView* row = [NSStackView stackViewWithViews:@[lbl, ctrl]];
        row.spacing = 8;
        [pStack addArrangedSubview:row];
    };

    _qualitySeg = [NSSegmentedControl segmentedControlWithLabels:@[@"10M", @"20M", @"45M", @"100M"]
                                                    trackingMode:NSSegmentSwitchTrackingSelectOne
                                                          target:self
                                                          action:@selector(streamSettingsChanged:)];
    if (@available(macOS 10.14, *)) _qualitySeg.selectedSegmentBezelColor = kCoral();
    _qualitySeg.selectedSegment = (_opts.stream.bitrate_kbps >= 75000) ? 3
                                : (_opts.stream.bitrate_kbps >= 32000 ? 2
                                : (_opts.stream.bitrate_kbps >= 15000 ? 1 : 0));
    addRow(@"Bitrate", _qualitySeg);

    _fpsSeg = [NSSegmentedControl segmentedControlWithLabels:@[@"30", @"60", @"75", @"120"]
                                                trackingMode:NSSegmentSwitchTrackingSelectOne
                                                      target:self
                                                      action:@selector(streamSettingsChanged:)];
    if (@available(macOS 10.14, *)) _fpsSeg.selectedSegmentBezelColor = kCoral();
    _fpsSeg.selectedSegment = (_opts.stream.target_fps >= 100) ? 3
                            : (_opts.stream.target_fps >= 70 ? 2
                            : (_opts.stream.target_fps >= 50 ? 1 : 0));
    addRow(@"FPS", _fpsSeg);

    _codecSeg = [NSSegmentedControl segmentedControlWithLabels:@[@"H.264 HW", @"HEVC HW", @"AV1 HW"]
                                                  trackingMode:NSSegmentSwitchTrackingSelectOne
                                                        target:self
                                                        action:@selector(streamSettingsChanged:)];
    if (@available(macOS 10.14, *)) _codecSeg.selectedSegmentBezelColor = kCoral();
    _codecSeg.selectedSegment = (_opts.stream.video_codec == novadesk::VideoCodec::AV1) ? 2
                              : ((_opts.stream.video_codec == novadesk::VideoCodec::HEVC) ? 1 : 0);
    addRow(@"Codec", _codecSeg);

    _resPopup = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(0, 0, 220, 24) pullsDown:NO];
    _resPopup.controlSize = NSControlSizeSmall;
    [_resPopup addItemsWithTitles:@[
        @"Match Mac (Logical)",
        @"Match Mac (Retina 2x)",
        @"1280 × 800 (16:10)",
        @"1440 × 900 (16:10)",
        @"1600 × 1000 (16:10)",
        @"1680 × 1050 (16:10)",
        @"1920 × 1080 (Full HD)",
        @"1920 × 1200 (WUXGA)",
        @"2048 × 1280 (HiDPI)",
        @"2560 × 1440 (QHD)",
        @"2560 × 1600 (WQXGA)",
        @"2880 × 1800 (Retina)",
        @"3440 × 1440 (Ultrawide)",
        @"3840 × 2160 (4K UHD)",
        @"Host Native",
        @"Custom..."
    ]];
    _resPopup.target = self;
    _resPopup.action = @selector(resPopupChanged:);
    [_resPopup.widthAnchor constraintEqualToConstant:298].active = YES;
    addRow(@"Screen", _resPopup);

    _customWField = [[NSTextField alloc] initWithFrame:NSMakeRect(0, 0, 68, 22)];
    _customWField.controlSize = NSControlSizeSmall;
    _customWField.font = [NSFont monospacedDigitSystemFontOfSize:11 weight:NSFontWeightRegular];
    _customWField.target = self;
    _customWField.action = @selector(applyCustomResolution:);
    [_customWField.widthAnchor constraintEqualToConstant:68].active = YES;

    _customHField = [[NSTextField alloc] initWithFrame:NSMakeRect(0, 0, 68, 22)];
    _customHField.controlSize = NSControlSizeSmall;
    _customHField.font = [NSFont monospacedDigitSystemFontOfSize:11 weight:NSFontWeightRegular];
    _customHField.target = self;
    _customHField.action = @selector(applyCustomResolution:);
    [_customHField.widthAnchor constraintEqualToConstant:68].active = YES;

    NSButton* applyResBtn = [NSButton buttonWithTitle:@"Apply" target:self action:@selector(applyCustomResolution:)];
    applyResBtn.bezelStyle = NSBezelStyleRounded;
    applyResBtn.controlSize = NSControlSizeSmall;
    if (@available(macOS 10.14, *)) applyResBtn.bezelColor = kCoral();
    [applyResBtn.widthAnchor constraintEqualToConstant:58].active = YES;

    NSTextField* cSpacer = [NSTextField labelWithString:@""];
    [cSpacer.widthAnchor constraintEqualToConstant:68].active = YES;
    NSTextField* cxLbl = [NSTextField labelWithString:@"×"];
    NSStackView* crStack = [NSStackView stackViewWithViews:@[cSpacer, _customWField, cxLbl, _customHField, applyResBtn]];
    crStack.spacing = 6;
    _customResRow = crStack;
    _customResRow.hidden = YES;
    [pStack addArrangedSubview:_customResRow];

    // Pre-select matching preset or Custom... from initial stream config
    static const uint16_t kInitPresets[12][2] = {
        {1280, 800}, {1440, 900}, {1600, 1000}, {1680, 1050},
        {1920, 1080}, {1920, 1200}, {2048, 1280}, {2560, 1440},
        {2560, 1600}, {2880, 1800}, {3440, 1440}, {3840, 2160},
    };
    NSInteger initSel = 0;
    if (_opts.stream.desired_width == 0 || _opts.stream.desired_height == 0) {
        initSel = 14;
    } else {
        bool matched = false;
        NSScreen* scr = [NSScreen mainScreen];
        if (scr) {
            uint16_t logW = static_cast<uint16_t>(std::clamp<int>(static_cast<int>(scr.frame.size.width), 640, 4096) & ~1);
            uint16_t logH = static_cast<uint16_t>(std::clamp<int>(static_cast<int>(scr.frame.size.height), 480, 2160) & ~1);
            CGFloat sc = std::max<CGFloat>(1.0, scr.backingScaleFactor);
            uint16_t retW = static_cast<uint16_t>(std::clamp<int>(static_cast<int>(scr.frame.size.width * sc), 640, 4096) & ~1);
            uint16_t retH = static_cast<uint16_t>(std::clamp<int>(static_cast<int>(scr.frame.size.height * sc), 480, 2160) & ~1);
            if (_opts.stream.desired_width == logW && _opts.stream.desired_height == logH) {
                initSel = 0;
                matched = true;
            } else if (sc > 1.0 && _opts.stream.desired_width == retW && _opts.stream.desired_height == retH) {
                initSel = 1;
                matched = true;
            }
        }
        if (!matched) {
            for (int i = 0; i < 12; ++i) {
                if (_opts.stream.desired_width == kInitPresets[i][0] &&
                    _opts.stream.desired_height == kInitPresets[i][1]) {
                    initSel = 2 + i;
                    matched = true;
                    break;
                }
            }
        }
        if (!matched) {
            initSel = 15;
            _customWField.stringValue = [NSString stringWithFormat:@"%u", _opts.stream.desired_width];
            _customHField.stringValue = [NSString stringWithFormat:@"%u", _opts.stream.desired_height];
            _customResRow.hidden = NO;
        }
    }
    if (_customWField.stringValue.length == 0) _customWField.stringValue = @"1920";
    if (_customHField.stringValue.length == 0) _customHField.stringValue = @"1200";
    [_resPopup selectItemAtIndex:initSel];

    _displayPopup = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(0, 0, 220, 24) pullsDown:NO];
    _displayPopup.target = self;
    _displayPopup.action = @selector(streamSettingsChanged:);
    [_displayPopup addItemWithTitle:@"Monitor 1"];
    [_displayPopup.widthAnchor constraintEqualToConstant:298].active = YES;
    addRow(@"Display", _displayPopup);

    // 2x3 Action Grid
    auto makeTile = ^NSButton*(NSString* title, NSString* sym, SEL act) {
        NSButton* b = [NSButton buttonWithTitle:title target:self action:act];
        b.bezelStyle = NSBezelStyleRounded;
        if (@available(macOS 11.0, *)) {
            b.image = [NSImage imageWithSystemSymbolName:sym accessibilityDescription:title];
            b.imagePosition = NSImageLeading;
        }
        b.font = [NSFont systemFontOfSize:11 weight:NSFontWeightMedium];
        [b.widthAnchor constraintEqualToConstant:121].active = YES;
        [b.heightAnchor constraintEqualToConstant:28].active = YES;
        return b;
    };

    addHairline();

    NSButton* btnFiles = makeTile(@"Files", @"folder.fill", @selector(openFileManager:));
    _btnAudio = makeTile(_audioMuted ? @"Muted" : @"Audio On", @"speaker.wave.2.fill", @selector(toggleAudio:));
    _btnLock = makeTile(@"Game Mode", @"cursorarrow.motionlines", @selector(toggleMouseLock:));
    _btnCmdCtrl = makeTile(_opts.map_cmd_to_ctrl ? @"Cmd→Ctrl" : @"Cmd=Super", @"command", @selector(toggleCmdMap:));
    _btnPrivacy = makeTile(@"Privacy", @"eye.slash.fill", @selector(togglePrivacy:));
    NSButton* btnFull = makeTile(@"Fullscreen", @"arrow.up.left.and.arrow.down.right", @selector(toggleFull:));
    _btnMic = makeTile(_micEnabled.load() ? @"Mic On" : @"Mic Off", @"mic.fill", @selector(toggleMic:));

    NSStackView* gRow1 = [NSStackView stackViewWithViews:@[btnFiles, _btnAudio, _btnLock]];
    gRow1.spacing = 6;
    NSStackView* gRow2 = [NSStackView stackViewWithViews:@[_btnCmdCtrl, _btnPrivacy, btnFull]];
    gRow2.spacing = 6;
    [pStack addArrangedSubview:gRow1];
    [pStack addArrangedSubview:gRow2];

    NSButton* btnDisc = [NSButton buttonWithTitle:@"Disconnect Session" target:self action:@selector(disconnectClicked:)];
    btnDisc.bezelStyle = NSBezelStyleRounded;
    if (@available(macOS 10.14, *)) {
        btnDisc.contentTintColor = kCoral();
    }
    [btnDisc.widthAnchor constraintEqualToConstant:249].active = YES;
    [btnDisc.heightAnchor constraintEqualToConstant:28].active = YES;
    NSStackView* gRow3 = [NSStackView stackViewWithViews:@[_btnMic, btnDisc]];
    gRow3.spacing = 6;
    [pStack addArrangedSubview:gRow3];

    // Bind HUD drag/collapse handlers + MetalView callbacks (all non-blocking!)
    __weak NDStreamWindowController* weakSelf = self;
    auto bindHudView = ^(NDHudDragView* hudView, BOOL isBubble) {
        hudView.onHoverChanged = ^(BOOL hovered) {
            __strong NDStreamWindowController* s = weakSelf;
            if (!s) return;
            s->_hudHovered = hovered;
            [s refreshHudBorder];
        };
        hudView.onDragStart = ^{
            __strong NDStreamWindowController* s = weakSelf;
            if (!s) return;
            s->_dragOrigLeft = isBubble ? s->_bubbleLeadingC.constant : s->_pillLeadingC.constant;
            s->_dragOrigTop = isBubble ? s->_bubbleTopC.constant : s->_pillTopC.constant;
        };
        hudView.onDragDelta = ^(CGFloat dx, CGFloat dyDown) {
            __strong NDStreamWindowController* s = weakSelf;
            if (!s) return;
            s->_hudDragging = YES;
            [s refreshHudBorder];
            NSSize cs = s.window.contentView.bounds.size;
            CGFloat cw = std::max<CGFloat>(1.0, cs.width);
            CGFloat ch = std::max<CGFloat>(1.0, cs.height);
            CGFloat rw = isBubble ? 42.0 : std::max<CGFloat>(160.0, s->_orbPill.fittingSize.width);
            CGFloat rh = isBubble ? 42.0 : 34.0;
            CGFloat availX = std::max<CGFloat>(0.0, cw - 20.0 - rw);
            CGFloat availY = std::max<CGFloat>(0.0, ch - 20.0 - rh);
            CGFloat nl = std::clamp<CGFloat>(s->_dragOrigLeft + dx, 10.0, 10.0 + availX);
            CGFloat nt = std::clamp<CGFloat>(s->_dragOrigTop + dyDown, 10.0, 10.0 + availY);
            s->_hudAnchorNX = (availX > 1.0) ? std::clamp<CGFloat>((nl - 10.0) / availX, 0.0, 1.0) : 0.5;
            s->_hudAnchorNY = (availY > 1.0) ? std::clamp<CGFloat>((nt - 10.0) / availY, 0.0, 1.0) : 0.0;
            [s layoutHudOverlay];
        };
        hudView.onDragEnd = ^(BOOL didDrag) {
            __strong NDStreamWindowController* s = weakSelf;
            if (!s) return;
            (void)didDrag;
            s->_hudDragging = NO;
            [s refreshHudBorder];
            if (!s->_panelExpanded && (!s->_customResRow || s->_customResRow.hidden)) {
                [s.window makeFirstResponder:s->_metalView];
            }
        };
    };
    bindHudView(_orbPill, NO);
    bindHudView(_faviconBubble, YES);
    _orbPill.onClick = ^(NSPoint localPt) {
        __strong NDStreamWindowController* s = weakSelf;
        if (!s) return;
        NSRect favHit = NSInsetRect(s->_orbFaviconBox.frame, -3.0, -3.0);
        NSRect minHit = NSInsetRect(s->_orbMinChip.frame, -4.0, -4.0);
        if (NSPointInRect(localPt, favHit) || NSPointInRect(localPt, minHit)) {
            [s setHudCollapsed:YES];
        } else {
            [s toggleControlPanel:nil];
        }
    };
    _faviconBubble.onClick = ^(NSPoint localPt) {
        __strong NDStreamWindowController* s = weakSelf;
        (void)localPt;
        if (!s) return;
        [s setHudCollapsed:NO];
    };
    [self layoutHudOverlay];

    _metalView.onMouseMove = ^(float x, float y, BOOL relative) {
        __strong NDStreamWindowController* s = weakSelf;
        if (!s || !s->_running) return;
        novadesk::ByteWriter w;
        w.write_u8(static_cast<uint8_t>(novadesk::UdpMsgType::UDP_MOUSE_MOVE));
        w.write_u32(s->_mouseSeq++);
        w.write_u8(relative ? novadesk::kMouseFlagRelative : 0);
        w.write_f32(x);
        w.write_f32(y);
        [s sendUdpPayload:w.data()];
    };
    _metalView.onMouseButton = ^(uint8_t btn, BOOL down, float nx, float ny) {
        __strong NDStreamWindowController* s = weakSelf;
        if (!s || !s->_running) return;
        novadesk::ByteWriter w;
        w.write_u8(btn);
        w.write_u8(down ? 1 : 0);
        w.write_f32(nx);
        w.write_f32(ny);
        [s enqueueTcpHigh:novadesk::TcpMsgType::INPUT_MOUSE_BUTTON payload:w.data()];
    };
    _metalView.onMouseWheel = ^(float dx, float dy) {
        __strong NDStreamWindowController* s = weakSelf;
        if (!s || !s->_running) return;
        novadesk::ByteWriter w;
        w.write_f32(dx);
        w.write_f32(dy);
        [s enqueueTcpHigh:novadesk::TcpMsgType::INPUT_MOUSE_WHEEL payload:w.data()];
    };
    _metalView.onKeyEvent = ^(uint16_t hid, BOOL down, uint16_t mods) {
        __strong NDStreamWindowController* s = weakSelf;
        if (!s || !s->_running) return;
        novadesk::ByteWriter w;
        w.write_u16(hid);
        w.write_u8(down ? 1 : 0);
        w.write_u16(mods);
        [s enqueueTcpHigh:novadesk::TcpMsgType::INPUT_KEY payload:w.data()];
    };
    _metalView.onDropFiles = ^(NSArray<NSString*>* paths) {
        __strong NDStreamWindowController* s = weakSelf;
        if (!s) return;
        for (NSString* p in paths) {
            [s uploadLocalFile:p toRemoteDir:@""];
        }
    };
    _metalView.onHotkey = ^(NSString* action) {
        __strong NDStreamWindowController* s = weakSelf;
        if (!s) return;
        if ([action isEqualToString:@"fullscreen"]) [s toggleFull:nil];
        else if ([action isEqualToString:@"mouselock"]) [s toggleMouseLock:nil];
        else if ([action isEqualToString:@"hud"]) [s toggleHud];
        else if ([action isEqualToString:@"mute"]) [s toggleAudio:nil];
        else if ([action isEqualToString:@"mic"]) [s toggleMic:nil];
        else if ([action isEqualToString:@"quit"]) [s.window close];
    };
}

- (void)enqueueTcpHigh:(novadesk::TcpMsgType)type payload:(std::vector<uint8_t>)payload {
    {
        std::lock_guard<std::mutex> lk(_txMu);
        _highTxQ.push_back(OutTcpMsg{type, std::move(payload)});
    }
    _txCv.notify_one();
}

- (void)enqueueTcpLow:(novadesk::TcpMsgType)type payload:(std::vector<uint8_t>)payload {
    {
        std::lock_guard<std::mutex> lk(_txMu);
        _lowTxQ.push_back(OutTcpMsg{type, std::move(payload)});
    }
    _txCv.notify_one();
}

- (void)sendUdpPayload:(const std::vector<uint8_t>&)payload {
    std::lock_guard<std::mutex> lk(_udpTxMu);
    auto pkt = novadesk::build_udp_packet(_sessionId, _udpTxSeq++, _udpTxCipher, true,
                                          payload.data(), payload.size());
    if (_udpIsRelayed && _relayBridgeToken != 0) {
        pkt = novadesk::pack_relay_udp(_relayBridgeToken, pkt.data(), pkt.size());
    }
    _udpSock.send_to(pkt.data(), pkt.size(), _hostUdpEp);
}

- (void)connectAsyncWithCompletion:(void (^)(BOOL ok, NSString* errorMsg))completion {
    novadesk::MacConnectOptions opts = _opts;
    std::thread([self, opts, completion]() {
        @autoreleasepool {
            if (self->_closed.load() || !self->_udpSock.bind_any(0)) {
                BOOL wasClosed = self->_closed.load();
                dispatch_async(dispatch_get_main_queue(), ^{
                    if (completion) completion(NO, wasClosed ? @"Connection cancelled." : @"Failed to bind UDP socket.");
                });
                return;
            }
            self->_udpSock.configure_buffers(4 * 1024 * 1024, 4 * 1024 * 1024);

            novadesk::TcpSocket sock;
            self->_relayBridgeToken = 0;
            self->_udpIsRelayed = false;
            self->_hostUdpEp = novadesk::Endpoint{};

            if (!opts.relay_server.empty() && !opts.remote_id.empty()) {
                auto rres = novadesk::relay_connect_client(
                    opts.relay_server, opts.relay_port, opts.remote_id,
                    opts.relay_token, self->_udpSock, 6000, opts.force_relay);
                if (!rres.ok) {
                    self->_udpSock.close();
                    NSString* err = safeNSString(rres.error);
                    dispatch_async(dispatch_get_main_queue(), ^{
                        if (completion) completion(NO, err.length ? err : @"Relay connection failed.");
                    });
                    return;
                }
                sock = std::move(rres.tcp_sock);
                self->_hostUdpEp = rres.udp_ep;
                self->_relayBridgeToken = rres.bridge_token;
                self->_udpIsRelayed = rres.udp_is_relayed;
            } else {
                sock = novadesk::TcpSocket::connect_to(opts.host, opts.port, 5000);
                if (!sock.valid()) {
                    self->_udpSock.close();
                    dispatch_async(dispatch_get_main_queue(), ^{
                        if (completion) completion(NO, @"Unable to reach remote host TCP port.");
                    });
                    return;
                }
            }
            if (self->_closed.load()) {
                sock.close();
                self->_udpSock.close();
                dispatch_async(dispatch_get_main_queue(), ^{
                    if (completion) completion(NO, @"Connection cancelled.");
                });
                return;
            }

            novadesk::SessionCipher cipher;
            std::string cid = opts.client_id.empty() ? novadesk::load_or_create_client_id() : opts.client_id;
            auto hs = novadesk::perform_client_handshake(
                sock, opts.pin, opts.stream, novadesk::get_local_hostname(), cipher, true,
                cid, opts.trusted_token, opts.request_pair);
            if (!hs.ok) {
                self->_udpSock.close();
                NSString* err = safeNSString(hs.error);
                dispatch_async(dispatch_get_main_queue(), ^{
                    if (completion) completion(NO, err.length ? err : @"Handshake failed");
                });
                return;
            }

            self->_sessionId = hs.session_id;
            self->_displays = hs.displays;
            {
                std::lock_guard<std::mutex> lk(self->_peerIdMu);
                self->_peerHostId = hs.host_id;
            }
            self->_tcpCh.attach(std::move(sock), cipher, true);
            self->_udpTxCipher = cipher;
            self->_udpRxCipher = cipher;
            if (!self->_hostUdpEp.valid) {
                self->_hostUdpEp = novadesk::UdpSocket::resolve(opts.host, hs.udp_port);
            }

            self->_decoder.init(opts.stream.video_codec,
                                opts.stream.color_depth == novadesk::ColorDepth::BIT10_HDR,
                                opts.stream.chroma == novadesk::ChromaFormat::YUV444);
            self->_audioOk = self->_audioPlayer.init(48000, 2);

            for (int i = 0; i < 3; ++i) {
                std::vector<uint8_t> b = {static_cast<uint8_t>(novadesk::UdpMsgType::UDP_BIND)};
                [self sendUdpPayload:b];
            }

            NSString* peerName = safeNSString(hs.peer_name);
            NSString* hostStr = safeNSString(opts.host);
            dispatch_async(dispatch_get_main_queue(), ^{
                if (self->_closed.load()) {
                    self->_tcpCh.close();
                    self->_udpSock.close();
                    self->_audioPlayer.close();
                    if (completion) completion(NO, @"Connection cancelled.");
                    return;
                }

                self.window.title = [NSString stringWithFormat:@"RaguDesk 2.0 — %@ (%@)", peerName, hostStr];
                uint16_t initialDispIdx = self->_displays.empty() ? 0 : self->_displays[0].index;
                [self reloadDisplayPopupSelectingIndex:initialDispIdx];

                [self showWindow:nil];
                [self.window makeKeyAndOrderFront:nil];
                [self.window makeFirstResponder:self->_metalView];
                [self layoutHudOverlay];

                self->_running = true;
                self->_txThread = std::thread([self]() { [self txLoop]; });
                self->_decodeThread = std::thread([self]() { [self decodeLoop]; });
                self->_udpThread = std::thread([self]() { [self udpLoop]; });
                self->_tcpThread = std::thread([self]() { [self tcpLoop]; });
                self->_micThread = std::thread([self]() { [self micLoop]; });

                __weak NDStreamWindowController* weakSelf = self;
                novadesk::MacGamepadCallbacks gpCbs;
                gpCbs.onGamepadConnect = [weakSelf](const novadesk::GamepadInfo& info) {
                    @autoreleasepool {
                        __strong NDStreamWindowController* s = weakSelf;
                        if (!s || !s->_running.load()) return;
                        [s enqueueTcpHigh:novadesk::TcpMsgType::GAMEPAD_CONNECT
                                  payload:novadesk::serialize_gamepad_info(info)];
                    }
                };
                gpCbs.onGamepadDisconnect = [weakSelf](uint8_t slot) {
                    @autoreleasepool {
                        __strong NDStreamWindowController* s = weakSelf;
                        if (!s || !s->_running.load()) return;
                        novadesk::ByteWriter w(4);
                        w.write_u8(slot);
                        [s enqueueTcpHigh:novadesk::TcpMsgType::GAMEPAD_DISCONNECT
                                  payload:w.data()];
                    }
                };
                gpCbs.onGamepadState = [weakSelf](const novadesk::GamepadState& state) {
                    @autoreleasepool {
                        __strong NDStreamWindowController* s = weakSelf;
                        if (!s || !s->_running.load()) return;
                        novadesk::GamepadState st = state;
                        st.seq = s->_gamepadStateSeq.fetch_add(1, std::memory_order_relaxed);
                        novadesk::ByteWriter w(96);
                        w.write_u8(static_cast<uint8_t>(novadesk::UdpMsgType::UDP_GAMEPAD_STATE));
                        novadesk::serialize_gamepad_state(st, w);
                        [s sendUdpPayload:w.data()];
                    }
                };
                gpCbs.onGamepadRawHidIn = [weakSelf](uint8_t slot, const uint8_t* usb64, size_t len) {
                    @autoreleasepool {
                        __strong NDStreamWindowController* s = weakSelf;
                        if (!s || !s->_running.load() || !usb64 || len == 0) return;
                        novadesk::GamepadState st{};
                        st.slot = slot;
                        st.flags = novadesk::GP_STATE_HAS_RAW_HID;
                        st.seq = s->_gamepadStateSeq.fetch_add(1, std::memory_order_relaxed);
                        st.raw_hid_report.assign(usb64, usb64 + len);
                        novadesk::ByteWriter w(32 + len);
                        w.write_u8(static_cast<uint8_t>(novadesk::UdpMsgType::UDP_GAMEPAD_STATE));
                        novadesk::serialize_gamepad_state(st, w);
                        [s sendUdpPayload:w.data()];
                    }
                };
                self->_gamepadClient.start(std::move(gpCbs));

                self->_lastClipCount = [NSPasteboard generalPasteboard].changeCount;
                self->_hudTimer = [NSTimer scheduledTimerWithTimeInterval:0.5
                                                                   target:self
                                                                 selector:@selector(updateHudTimer)
                                                                 userInfo:nil
                                                                  repeats:YES];
                self->_clipTimer = [NSTimer scheduledTimerWithTimeInterval:0.35
                                                                    target:self
                                                                  selector:@selector(pollClipboardTimer)
                                                                  userInfo:nil
                                                                   repeats:YES];
                if (completion) completion(YES, nil);
            });
        }
    }).detach();
}

- (void)txLoop {
    while (_running) {
        OutTcpMsg msg;
        {
            std::unique_lock<std::mutex> lk(_txMu);
            _txCv.wait(lk, [&]() {
                return !_running || !_highTxQ.empty() || !_lowTxQ.empty();
            });
            if (!_running) break;
            if (!_highTxQ.empty()) {
                msg = std::move(_highTxQ.front());
                _highTxQ.pop_front();
            } else {
                msg = std::move(_lowTxQ.front());
                _lowTxQ.pop_front();
            }
        }
        if (!_tcpCh.send_msg(msg.type, msg.payload)) {
            _running = false;
            _decCv.notify_all();
            break;
        }
    }
}

- (void)udpLoop {
    novadesk::VideoReassembler reassembler;
    novadesk::ImaAdpcmDecoder adpcm;
    novadesk::OpusAudioDecoder opusDec;
    bool opusReady = false;
    uint32_t lastAudioSeq = 0;
    std::vector<int16_t> opusPcm;
    std::vector<int16_t> opusPlc;
    novadesk::ImaAdpcm4chDecoder hapticAdpcm;
    uint8_t buf[2048];
    std::vector<uint8_t> payload;
    std::vector<uint8_t> hidOutReport;
    std::vector<novadesk::ReassembledFrame> completed;
    auto lastMaint = std::chrono::steady_clock::now();
    auto lastBind = std::chrono::steady_clock::now();

    auto pushCompletedFrames = [&]() {
        for (auto& rf : completed) {
            bool isKey = (rf.video_flags & novadesk::kVideoFlagKeyframe) != 0;
            if (reassembler.waiting_for_idr() && !isKey) {
                continue; // Avoid feeding broken P-frames into VideoToolbox
            }
            {
                std::lock_guard<std::mutex> lk(_decMu);
                if (_decQueue.size() >= 2 && isKey) {
                    _decQueue.clear();
                } else if (_decQueue.size() >= 2) {
                    _decQueue.pop_front(); // Drop oldest un-decoded frame
                }
                _decQueue.push_back(std::move(rf));
            }
            _decCv.notify_one();
        }
    };

    auto processPacket = [&](int n) {
        const uint8_t* rawPtr = buf;
        size_t rawLen = static_cast<size_t>(n);
        uint64_t rtok = 0;
        const uint8_t* inner = nullptr;
        size_t innerLen = 0;
        if (novadesk::unpack_relay_udp(rawPtr, rawLen, rtok, inner, innerLen)) {
            if (innerLen == 0) return;
            rawPtr = inner;
            rawLen = innerLen;
        }
        if (!novadesk::parse_udp_packet(rawPtr, rawLen, _sessionId,
                                        _udpRxCipher, true, payload) || payload.empty()) {
            return;
        }
        auto mtype = static_cast<novadesk::UdpMsgType>(payload[0]);
        if (mtype == novadesk::UdpMsgType::UDP_VIDEO_FRAG) {
            completed.clear();
            reassembler.push_fragment(payload.data(), payload.size(), completed);
            pushCompletedFrames();
        } else if (mtype == novadesk::UdpMsgType::UDP_VIDEO_FEC) {
            completed.clear();
            reassembler.push_fec_packet(payload.data(), payload.size(), completed);
            pushCompletedFrames();
        } else if (mtype == novadesk::UdpMsgType::UDP_AUDIO && _audioOk && !_audioMuted) {
            novadesk::ByteReader ar(payload);
            (void)ar.read_u8();
            uint32_t aseq = ar.read_u32();
            auto acodec = static_cast<novadesk::AudioCodec>(ar.read_u8());
            uint16_t samples = ar.read_u16();
            (void)ar.read_u64();
            if (ar.ok() && samples > 0) {
                if (acodec == novadesk::AudioCodec::OPUS) {
                    if (!opusReady) opusReady = opusDec.init(48000, 2);
                    if (opusReady) {
                        if (lastAudioSeq > 0 && aseq > lastAudioSeq + 1 && aseq - lastAudioSeq <= 3) {
                            uint32_t miss = aseq - lastAudioSeq - 1;
                            for (uint32_t g = 0; g < miss; ++g) {
                                if (opusDec.decode_plc(samples, opusPlc) && !opusPlc.empty()) {
                                    _audioPlayer.write_frames(opusPlc.data(), opusPlc.size() / 2);
                                }
                            }
                        }
                        if (opusDec.decode(ar.ptr(), ar.remaining(), samples, opusPcm) && !opusPcm.empty()) {
                            _audioPlayer.write_frames(opusPcm.data(), opusPcm.size() / 2);
                        }
                    }
                    lastAudioSeq = aseq;
                } else if (acodec == novadesk::AudioCodec::IMA_ADPCM) {
                    auto pcm = adpcm.decode(ar.ptr(), ar.remaining(), samples);
                    if (!pcm.empty()) _audioPlayer.write_frames(pcm.data(), pcm.size() / 2);
                    lastAudioSeq = aseq;
                } else if (acodec == novadesk::AudioCodec::PCM16 && ar.remaining() >= samples * 4) {
                    _audioPlayer.write_frames(reinterpret_cast<const int16_t*>(ar.ptr()), samples);
                    lastAudioSeq = aseq;
                }
            }
        } else if (mtype == novadesk::UdpMsgType::UDP_GAMEPAD_HID_OUT) {
            novadesk::ByteReader hr(payload);
            (void)hr.read_u8();
            uint8_t slot = 0;
            uint32_t seq = 0;
            if (novadesk::parse_gamepad_hid_out(hr, slot, seq, hidOutReport) && !hidOutReport.empty()) {
                (void)seq;
                _gamepadClient.handleRawHidOut(slot, hidOutReport.data(), hidOutReport.size());
            }
        } else if (mtype == novadesk::UdpMsgType::UDP_HAPTIC_AUDIO) {
            novadesk::ByteReader hr(payload);
            (void)hr.read_u8();
            novadesk::HapticAudioHeader hdr{};
            const uint8_t* hdata = nullptr;
            size_t hlen = 0;
            if (novadesk::parse_haptic_audio_packet(hr, hdr, hdata, hlen) &&
                hdr.channels == 4 && hdr.frames > 0 && hdata && hlen > 0) {
                if (hdr.codec == novadesk::AudioCodec::IMA_ADPCM) {
                    auto pcm4ch = hapticAdpcm.decode(hdata, hlen, hdr.frames);
                    if (!pcm4ch.empty()) {
                        _gamepadClient.pushHapticAudio4ch(hdr.slot, pcm4ch.data(), pcm4ch.size() / 4u);
                    }
                } else if (hdr.codec == novadesk::AudioCodec::PCM16 &&
                           hlen >= static_cast<size_t>(hdr.frames) * 4u * sizeof(int16_t)) {
                    std::vector<int16_t> pcm4ch(static_cast<size_t>(hdr.frames) * 4u);
                    std::memcpy(pcm4ch.data(), hdata, pcm4ch.size() * sizeof(int16_t));
                    _gamepadClient.pushHapticAudio4ch(hdr.slot, pcm4ch.data(), hdr.frames);
                }
            }
        }
    };

    while (_running) {
        @autoreleasepool {
            novadesk::Endpoint src;
            int n = _udpSock.recv_from(buf, sizeof(buf), src, 3);
            if (n > 0) {
                processPacket(n);
                while (_running && (n = _udpSock.recv_from_nowait(buf, sizeof(buf), src)) > 0) {
                    processPacket(n);
                }
            }

            auto now = std::chrono::steady_clock::now();
            if (now - lastMaint >= std::chrono::milliseconds(3)) {
                lastMaint = now;
                std::vector<novadesk::NackRequest> nacks;
                bool pli = false;
                reassembler.poll_maintenance(nacks, pli);
                for (const auto& nk : nacks) {
                    novadesk::ByteWriter w;
                    w.write_u8(static_cast<uint8_t>(novadesk::UdpMsgType::UDP_VIDEO_NACK));
                    w.write_u32(nk.frame_id);
                    w.write_u16(nk.base_idx);
                    w.write_u64(nk.missing_mask);
                    [self sendUdpPayload:w.data()];
                }
                if (pli) {
                    std::vector<uint8_t> p = {static_cast<uint8_t>(novadesk::UdpMsgType::UDP_PLI)};
                    [self sendUdpPayload:p];
                }
            }
            if (now - lastBind >= std::chrono::seconds(2)) {
                lastBind = now;
                std::vector<uint8_t> b = {static_cast<uint8_t>(novadesk::UdpMsgType::UDP_BIND)};
                [self sendUdpPayload:b];
            }
        }
    }
}

- (void)decodeLoop {
    auto activeCodec = _opts.stream.video_codec;
    bool activeHdr = (_opts.stream.color_depth == novadesk::ColorDepth::BIT10_HDR);
    bool active444 = (_opts.stream.chroma == novadesk::ChromaFormat::YUV444);
    auto fpsStart = std::chrono::steady_clock::now();
    auto connectTs = fpsStart;
    auto lastThumb = fpsStart;
    BOOL savedFirstThumb = NO;
    auto lastPli = fpsStart - std::chrono::milliseconds(200);
    uint32_t fpsCnt = 0;

    while (_running) {
        @autoreleasepool {
            novadesk::ReassembledFrame rf;
            {
                std::unique_lock<std::mutex> lk(_decMu);
                _decCv.wait(lk, [&]() { return !_running || !_decQueue.empty(); });
                if (!_running) break;
                rf = std::move(_decQueue.front());
                _decQueue.pop_front();
            }

            auto fcodec = novadesk::video_codec_from_flags(rf.video_flags);
            bool fHdr = (rf.video_flags & novadesk::kVideoFlagHdr10) != 0;
            bool f444 = (rf.video_flags & novadesk::kVideoFlag444) != 0;
            if (fcodec != activeCodec || fHdr != activeHdr || f444 != active444) {
                _decoder.init(fcodec, fHdr, f444);
                activeCodec = fcodec;
                activeHdr = fHdr;
                active444 = f444;
            }

            uint64_t t0 = novadesk::steady_now_us();
            CVPixelBufferRef pb = _decoder.decode_to_pixel_buffer(rf.data.data(), rf.data.size());
            uint64_t t1 = novadesk::steady_now_us();

            auto now = std::chrono::steady_clock::now();
            if (pb) {
                ++fpsCnt;
                uint16_t fw = static_cast<uint16_t>(CVPixelBufferGetWidth(pb));
                uint16_t fh = static_cast<uint16_t>(CVPixelBufferGetHeight(pb));
                BOOL wantThumb = (!savedFirstThumb && now - connectTs >= std::chrono::milliseconds(1500)) ||
                                 (savedFirstThumb && now - lastThumb >= std::chrono::seconds(15));
                if (wantThumb && fw > 0 && fh > 0 &&
                    CVPixelBufferGetPixelFormatType(pb) == kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange &&
                    CVPixelBufferGetPlaneCount(pb) >= 2) {
                    if (CVPixelBufferLockBaseAddress(pb, kCVPixelBufferLock_ReadOnly) == kCVReturnSuccess) {
                        const uint8_t* yPlane = static_cast<const uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(pb, 0));
                        const uint8_t* uvPlane = static_cast<const uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(pb, 1));
                        size_t yStride = CVPixelBufferGetBytesPerRowOfPlane(pb, 0);
                        size_t uvStride = CVPixelBufferGetBytesPerRowOfPlane(pb, 1);
                        size_t yH = CVPixelBufferGetHeightOfPlane(pb, 0);
                        size_t uvH = CVPixelBufferGetHeightOfPlane(pb, 1);
                        if (yPlane && uvPlane && yStride >= fw && yH >= fh && uvH > 0) {
                            constexpr uint32_t kTW = 320;
                            constexpr uint32_t kTH = 180;
                            std::vector<uint8_t> bgra(static_cast<size_t>(kTW) * kTH * 4u);
                            bool fullRange = (CVPixelBufferGetPixelFormatType(pb) == kCVPixelFormatType_420YpCbCr8BiPlanarFullRange);
                            for (uint32_t dy = 0; dy < kTH; ++dy) {
                                uint32_t sy = (dy * fh) / kTH;
                                if (sy >= fh) sy = fh - 1;
                                uint32_t uvy = std::min<uint32_t>(sy / 2, static_cast<uint32_t>(uvH - 1));
                                const uint8_t* yRow = yPlane + static_cast<size_t>(sy) * yStride;
                                const uint8_t* uvRow = uvPlane + static_cast<size_t>(uvy) * uvStride;
                                uint8_t* dstRow = bgra.data() + static_cast<size_t>(dy) * kTW * 4u;
                                for (uint32_t dx = 0; dx < kTW; ++dx) {
                                    uint32_t sx = (dx * fw) / kTW;
                                    if (sx >= fw) sx = fw - 1;
                                    uint32_t uvx = (sx & ~1u);
                                    if (uvx + 1 >= uvStride) uvx = (uvStride >= 2) ? static_cast<uint32_t>(uvStride - 2) : 0;
                                    int c = fullRange ? static_cast<int>(yRow[sx]) : (static_cast<int>(yRow[sx]) - 16);
                                    int d = static_cast<int>(uvRow[uvx]) - 128;
                                    int e = static_cast<int>(uvRow[uvx + 1]) - 128;
                                    int r = (fullRange ? (256 * c + 403 * e + 128) : (298 * c + 459 * e + 128)) >> 8;
                                    int g = (fullRange ? (256 * c - 48 * d - 120 * e + 128) : (298 * c - 55 * d - 136 * e + 128)) >> 8;
                                    int b = (fullRange ? (256 * c + 475 * d + 128) : (298 * c + 541 * d + 128)) >> 8;
                                    dstRow[dx * 4 + 0] = static_cast<uint8_t>(std::clamp(b, 0, 255));
                                    dstRow[dx * 4 + 1] = static_cast<uint8_t>(std::clamp(g, 0, 255));
                                    dstRow[dx * 4 + 2] = static_cast<uint8_t>(std::clamp(r, 0, 255));
                                    dstRow[dx * 4 + 3] = 255;
                                }
                            }
                            CVPixelBufferUnlockBaseAddress(pb, kCVPixelBufferLock_ReadOnly);
                            savedFirstThumb = YES;
                            lastThumb = now;
                            std::string hid;
                            {
                                std::lock_guard<std::mutex> lk(_peerIdMu);
                                hid = _peerHostId;
                            }
                            if (!hid.empty()) {
                                novadesk::save_device_thumbnail_bmp(hid, bgra.data(), kTW, kTH, kTW * 4u);
                            }
                            if (!_opts.host.empty() && _opts.host != hid) {
                                novadesk::save_device_thumbnail_bmp(_opts.host, bgra.data(), kTW, kTH, kTW * 4u);
                            }
                            __weak NDStreamWindowController* weakSelf = self;
                            dispatch_async(dispatch_get_main_queue(), ^{
                                NDStreamWindowController* s = weakSelf;
                                if (s && s.onThumbnailSaved) s.onThumbnailSaved();
                            });
                        } else {
                            CVPixelBufferUnlockBaseAddress(pb, kCVPixelBufferLock_ReadOnly);
                        }
                    }
                }
                [_metalView submitPixelBuffer:pb];
                CVPixelBufferRelease(pb);
                std::lock_guard<std::mutex> lk(_statsMu);
                _decodeUs = static_cast<uint32_t>(t1 - t0);
                if (fw > 0 && fh > 0) {
                    _streamWidth = fw;
                    _streamHeight = fh;
                }
            } else if (now - lastPli >= std::chrono::milliseconds(200)) {
                lastPli = now;
                std::vector<uint8_t> pli = {static_cast<uint8_t>(novadesk::UdpMsgType::UDP_PLI)};
                [self sendUdpPayload:pli];
            }

            if (now - fpsStart >= std::chrono::seconds(1)) {
                double secs = std::chrono::duration<double>(now - fpsStart).count();
                std::lock_guard<std::mutex> lk(_statsMu);
                _clientFps = static_cast<uint32_t>(fpsCnt / secs + 0.5);
                fpsCnt = 0;
                fpsStart = now;
            }
        }
    }
}

- (void)tcpLoop {
    novadesk::FileReceiver fileRx;
    std::unordered_map<uint32_t, std::tuple<std::string, std::string, uint64_t>> rxMeta;
    auto lastPing = std::chrono::steady_clock::now();

    while (_running) {
        @autoreleasepool {
            auto now = std::chrono::steady_clock::now();
            if (now - lastPing >= std::chrono::seconds(1)) {
                lastPing = now;
                uint32_t curRtt = 0;
                {
                    std::lock_guard<std::mutex> lk(_statsMu);
                    curRtt = _rttUs;
                }
                novadesk::ByteWriter pw;
                pw.write_u64(novadesk::steady_now_us());
                pw.write_u32(curRtt);
                [self enqueueTcpHigh:novadesk::TcpMsgType::PING payload:pw.data()];
            }
            if (!_tcpCh.poll_readable(50)) continue;

            novadesk::TcpMsgType type{};
            uint8_t flags = 0;
            std::vector<uint8_t> payload;
            if (!_tcpCh.recv_msg(type, payload, flags, 2000)) {
                _remoteClosed = true;
                _running = false;
                dispatch_async(dispatch_get_main_queue(), ^{
                    [self.window close];
                });
                break;
            }

            novadesk::ByteReader r(payload);
            switch (type) {
                case novadesk::TcpMsgType::PONG: {
                    uint64_t ts = r.read_u64();
                    (void)r.read_u32();
                    uint32_t henc = r.read_u32();
                    uint32_t hkbps = r.read_u32();
                    uint32_t lossPm = 0;
                    std::string encName;
                    if (r.remaining() >= 19) {
                        uint16_t v2 = r.read_u16();
                        if (v2 == 0x5632) {
                            (void)r.read_u32(); // capture_us
                            (void)r.read_u32(); // jitter_us
                            lossPm = r.read_u32();
                            uint32_t abrKbps = r.read_u32();
                            (void)r.read_u8();  // zero_copy
                            encName = r.read_str16();
                            if (abrKbps > 0) hkbps = abrKbps;
                        }
                    }
                    if (r.ok()) {
                        uint64_t nowUs = novadesk::steady_now_us();
                        std::lock_guard<std::mutex> lk(_statsMu);
                        _rttUs = (nowUs > ts) ? static_cast<uint32_t>(nowUs - ts) : 0;
                        _hostEncUs = henc;
                        _hostBitrateKbps = hkbps;
                        _lossPermille = lossPm;
                        if (!encName.empty()) _hostEncoderName = encName;
                    }
                    break;
                }
                case novadesk::TcpMsgType::CURSOR_SHAPE: {
                    uint16_t w = r.read_u16();
                    uint16_t h = r.read_u16();
                    uint16_t hx = r.read_u16();
                    uint16_t hy = r.read_u16();
                    BOOL vis = r.read_u8() != 0;
                    size_t bytes = static_cast<size_t>(w) * h * 4;
                    std::vector<uint8_t> rgba(bytes);
                    if (bytes > 0) r.read_bytes(rgba.data(), bytes);
                    if (r.ok()) {
                        BOOL wantAutoLock = (!vis && hx == 1);
                        dispatch_async(dispatch_get_main_queue(), ^{
                            [self->_metalView updateRemoteCursorRGBA:rgba.data()
                                                               width:w height:h hotX:hx hotY:hy visible:vis];
                            if (wantAutoLock) {
                                if (self->_autoGameLockEnabled && !self->_manualMouseLock &&
                                    !self->_panelExpanded && self.window.isKeyWindow &&
                                    !self->_metalView.relativeMouseMode) {
                                    self->_autoLockedByHost = YES;
                                    self->_metalView.relativeMouseMode = YES;
                                    self->_btnLock.title = @"Exit Game";
                                    [self updateHudTimer];
                                }
                            } else if (!wantAutoLock && self->_autoLockedByHost) {
                                self->_autoLockedByHost = NO;
                                if (!self->_manualMouseLock && self->_metalView.relativeMouseMode) {
                                    self->_metalView.relativeMouseMode = NO;
                                    self->_btnLock.title = @"Game Mode";
                                    [self updateHudTimer];
                                }
                            }
                        });
                    }
                    break;
                }
                case novadesk::TcpMsgType::CLIPBOARD_TEXT: {
                    std::string txt = r.read_str32();
                    if (r.ok()) {
                        NSString* ntxt = safeNSString(txt);
                        dispatch_async(dispatch_get_main_queue(), ^{
                            self->_lastClipText = txt;
                            NSPasteboard* pb = [NSPasteboard generalPasteboard];
                            [pb clearContents];
                            [pb setString:ntxt forType:NSPasteboardTypeString];
                            self->_lastClipCount = pb.changeCount;
                        });
                    }
                    break;
                }
                case novadesk::TcpMsgType::FS_LIST_RESP: {
                    BOOL ok = r.read_u8() != 0;
                    std::string path = r.read_str16();
                    uint32_t cnt = r.read_u32();
                    std::vector<novadesk::FsEntry> entries;
                    for (uint32_t i = 0; i < cnt && r.ok(); ++i) {
                        novadesk::FsEntry fe;
                        fe.name = r.read_str16();
                        fe.is_dir = r.read_u8() != 0;
                        fe.size = r.read_u64();
                        fe.mtime = r.read_u64();
                        entries.push_back(std::move(fe));
                    }
                    if (r.ok()) {
                        NSString* ps = safeNSString(path);
                        dispatch_async(dispatch_get_main_queue(), ^{
                            [self->_fileManager handleRemoteListResponseOk:ok path:ps entries:entries];
                        });
                    }
                    break;
                }
                case novadesk::TcpMsgType::FS_OP_RESP: {
                    BOOL ok = r.read_u8() != 0;
                    std::string msg = r.read_str16();
                    if (r.ok()) {
                        NSString* ms = safeNSString(msg);
                        dispatch_async(dispatch_get_main_queue(), ^{
                            [self->_fileManager handleRemoteOpResultOk:ok message:ms];
                        });
                    }
                    break;
                }
                case novadesk::TcpMsgType::FILE_OFFER: {
                    uint32_t tid = r.read_u32();
                    uint64_t sz = r.read_u64();
                    std::string fname = r.read_str16();
                    std::string destDir = (r.remaining() >= 2) ? r.read_str16() : "";
                    if (r.ok()) {
                        if (destDir.empty()) {
                            std::lock_guard<std::mutex> lk(_dlDirMu);
                            destDir = _activeDownloadDir;
                        }
                        std::string cleanName = novadesk::sanitize_filename(fname);
                        std::string estPath = (std::filesystem::path(destDir) / cleanName).string();
                        rxMeta[tid] = std::make_tuple(cleanName, estPath, sz);
                        __weak NDStreamWindowController* weakSelf = self;
                        dispatch_async(dispatch_get_main_queue(), ^{
                            NDStreamWindowController* s = weakSelf;
                            if (s && s.onTransferProgress) {
                                s.onTransferProgress(tid, safeNSString(cleanName), safeNSString(estPath),
                                                     YES, 0, sz, NO, NO);
                            }
                        });
                        fileRx.on_offer(tid, fname, sz, destDir,
                                        [weakSelf, cleanName, estPath](uint32_t cbTid, uint64_t done, uint64_t tot) {
                            dispatch_async(dispatch_get_main_queue(), ^{
                                NDStreamWindowController* s = weakSelf;
                                if (!s) return;
                                [s->_fileManager updateTransferProgressBytes:done total:tot label:@"Downloading..."];
                                if (s.onTransferProgress) {
                                    s.onTransferProgress(cbTid, safeNSString(cleanName), safeNSString(estPath),
                                                         YES, done, tot, NO, NO);
                                }
                            });
                        });
                    }
                    break;
                }
                case novadesk::TcpMsgType::FILE_CHUNK: {
                    uint32_t tid = r.read_u32();
                    uint64_t off = r.read_u64();
                    if (r.ok()) fileRx.on_chunk(tid, off, r.ptr(), r.remaining());
                    break;
                }
                case novadesk::TcpMsgType::FILE_DONE: {
                    uint32_t tid = r.read_u32();
                    uint8_t digest[32]{};
                    r.read_bytes(digest, 32);
                    std::string saved;
                    if (r.ok()) {
                        std::string mName = "file", mPath;
                        uint64_t mSize = 0;
                        auto it = rxMeta.find(tid);
                        if (it != rxMeta.end()) {
                            mName = std::get<0>(it->second);
                            mPath = std::get<1>(it->second);
                            mSize = std::get<2>(it->second);
                            rxMeta.erase(it);
                        }
                        if (fileRx.on_done(tid, digest, saved)) {
                            NSString* msg = [NSString stringWithFormat:@"Downloaded -> %@", safeNSString(saved)];
                            std::string finalName = std::filesystem::path(saved).filename().string();
                            dispatch_async(dispatch_get_main_queue(), ^{
                                [self->_fileManager handleTransferFinishedOk:YES message:msg];
                                if (self.onTransferProgress) {
                                    self.onTransferProgress(tid, safeNSString(finalName), safeNSString(saved),
                                                            YES, mSize, mSize, YES, NO);
                                }
                            });
                        } else {
                            dispatch_async(dispatch_get_main_queue(), ^{
                                [self->_fileManager handleTransferFinishedOk:NO
                                                                     message:@"Download failed (checksum mismatch)"];
                                if (self.onTransferProgress) {
                                    self.onTransferProgress(tid, safeNSString(mName), safeNSString(mPath),
                                                            YES, 0, mSize, NO, YES);
                                }
                            });
                        }
                    }
                    break;
                }
                case novadesk::TcpMsgType::FILE_ACK: {
                    uint32_t tid = r.read_u32();
                    BOOL ok = r.read_u8() != 0;
                    std::string p = r.read_str16();
                    if (r.ok()) {
                        std::string mName, mPath;
                        uint64_t mSize = 0;
                        {
                            std::lock_guard<std::mutex> lk(_txFileMu);
                            auto it = _txFiles.find(tid);
                            if (it != _txFiles.end()) {
                                mName = std::get<0>(it->second);
                                mPath = std::get<1>(it->second);
                                mSize = std::get<2>(it->second);
                                _txFiles.erase(it);
                            }
                        }
                        NSString* msg = ok
                            ? [NSString stringWithFormat:@"Uploaded -> %@", safeNSString(p)]
                            : safeNSString(p);
                        if (mName.empty() && !p.empty()) {
                            mName = std::filesystem::path(p).filename().string();
                        }
                        dispatch_async(dispatch_get_main_queue(), ^{
                            [self->_fileManager handleTransferFinishedOk:ok message:msg];
                            if (self.onTransferProgress && !mName.empty()) {
                                self.onTransferProgress(tid, safeNSString(mName), safeNSString(mPath),
                                                        NO, ok ? mSize : 0, mSize, ok, !ok);
                            }
                        });
                    }
                    break;
                }
                case novadesk::TcpMsgType::DISCONNECT: {
                    _remoteClosed = true;
                    _running = false;
                    dispatch_async(dispatch_get_main_queue(), ^{ [self.window close]; });
                    break;
                }
                case novadesk::TcpMsgType::DISPLAY_LIST: {
                    uint16_t activeIdx = r.read_u16();
                    uint16_t cnt = r.read_u16();
                    std::vector<novadesk::RemoteDisplayInfo> newDisps;
                    newDisps.reserve(cnt);
                    for (uint16_t i = 0; i < cnt && r.ok(); ++i) {
                        novadesk::RemoteDisplayInfo d;
                        d.index = r.read_u16();
                        d.x = r.read_i32();
                        d.y = r.read_i32();
                        d.width = r.read_u16();
                        d.height = r.read_u16();
                        d.refresh_hz = r.read_u16();
                        d.is_primary = r.read_u8();
                        d.name = r.read_str16();
                        newDisps.push_back(std::move(d));
                    }
                    if (r.ok() && !newDisps.empty()) {
                        dispatch_async(dispatch_get_main_queue(), ^{
                            self->_displays = newDisps;
                            [self reloadDisplayPopupSelectingIndex:activeIdx];
                        });
                    }
                    break;
                }
                case novadesk::TcpMsgType::PAIR_GRANT: {
                    std::string hid = r.read_str16();
                    std::string hname = r.read_str16();
                    std::string hos = r.read_str16();
                    std::string tok = r.read_str16();
                    if (r.ok() && !hid.empty() && !tok.empty()) {
                        {
                            std::lock_guard<std::mutex> lk(_peerIdMu);
                            _peerHostId = hid;
                        }
                        novadesk::SavedDevice dev;
                        dev.host_id = hid;
                        dev.hostname = hname;
                        dev.os_name = hos;
                        dev.ip = _opts.host;
                        dev.port = _opts.port;
                        dev.token = tok;
                        dev.route_mode = "lan";
                        novadesk::upsert_saved_device(dev);
                        dispatch_async(dispatch_get_main_queue(), ^{
                            auto cb = self.onDevicePaired;
                            if (cb) cb();
                        });
                    }
                    break;
                }
                case novadesk::TcpMsgType::GAMEPAD_FEEDBACK: {
                    novadesk::GamepadFeedback fb;
                    if (novadesk::parse_gamepad_feedback(r, fb)) {
                        _gamepadClient.handleFeedback(fb);
                    }
                    break;
                }
                default:
                    break;
            }
        }
    }
}

- (void)refreshHudBorder {
    BOOL hi = (_hudDragging || _hudHovered);
    if (_orbPill) {
        _orbPill.layer.borderColor = hi ? kCoralBorder(0.75).CGColor : kBorderHair(0.14).CGColor;
        _orbPill.layer.borderWidth = hi ? 1.5 : 1.0;
    }
    if (_faviconBubble) {
        _faviconBubble.layer.borderColor = hi ? kCoralBorder(0.85).CGColor : kBorderHair(0.16).CGColor;
        _faviconBubble.layer.borderWidth = hi ? 1.6 : 1.1;
    }
}

- (void)layoutHudOverlay {
    NSView* content = self.window.contentView;
    if (!content) return;
    NSSize cs = content.bounds.size;
    if (cs.width < 40 || cs.height < 40) return;

    CGFloat cw = cs.width;
    CGFloat ch = cs.height;
    CGFloat nx = std::clamp<CGFloat>(_hudAnchorNX, 0.0, 1.0);
    CGFloat ny = std::clamp<CGFloat>(_hudAnchorNY, 0.0, 1.0);

    CGFloat pillW = std::max<CGFloat>(160.0, _orbPill ? _orbPill.fittingSize.width : 240.0);
    CGFloat pillH = 34.0;
    CGFloat pAvailX = std::max<CGFloat>(0.0, cw - 20.0 - pillW);
    CGFloat pAvailY = std::max<CGFloat>(0.0, ch - 20.0 - pillH);
    CGFloat pLeft = 10.0 + nx * pAvailX;
    CGFloat pTop = 10.0 + ny * pAvailY;
    _pillLeadingC.constant = pLeft;
    _pillTopC.constant = pTop;

    CGFloat bAvailX = std::max<CGFloat>(0.0, cw - 20.0 - 42.0);
    CGFloat bAvailY = std::max<CGFloat>(0.0, ch - 20.0 - 42.0);
    _bubbleLeadingC.constant = 10.0 + nx * bAvailX;
    _bubbleTopC.constant = 10.0 + ny * bAvailY;

    CGFloat panelW = 408.0;
    CGFloat panelH = std::max<CGFloat>(240.0, _controlPanel ? _controlPanel.fittingSize.height : 360.0);
    CGFloat panelLeft = std::clamp<CGFloat>(pLeft + (pillW - panelW) * 0.5, 10.0,
                                          std::max<CGFloat>(10.0, cw - 10.0 - panelW));
    CGFloat panelTop = (pTop + pillH + 8.0 + panelH + 10.0 <= ch)
        ? (pTop + pillH + 8.0)
        : std::max<CGFloat>(10.0, pTop - 8.0 - panelH);
    _panelLeadingC.constant = panelLeft;
    _panelTopC.constant = panelTop;
}

- (void)setHudCollapsed:(BOOL)collapsed {
    _hudCollapsed = collapsed;
    _orbPill.hidden = collapsed;
    _faviconBubble.hidden = !collapsed;
    if (collapsed) {
        _panelExpanded = NO;
        _controlPanel.hidden = YES;
        [self.window makeFirstResponder:_metalView];
    }
    [self refreshHudBorder];
    [self layoutHudOverlay];
    [self updateHudTimer];
}

- (void)updateHudTimer {
    BOOL locked = _metalView ? _metalView.relativeMouseMode : NO;
    {
        std::lock_guard<std::mutex> lk(_statsMu);
        NSString* resTag = (_streamWidth > 0 && _streamHeight > 0)
            ? [NSString stringWithFormat:@"  ·  %u×%u", _streamWidth, _streamHeight]
            : @"";
        NSString* encTag = (!_hostEncoderName.empty())
            ? [NSString stringWithFormat:@"  ·  %s", _hostEncoderName.c_str()]
            : @"";
        NSString* lockTag = locked ? @"  ·  GAME MODE (Ctrl+Opt+G)" : @"";
        if (_orbDot) {
            _orbDot.layer.backgroundColor = (locked ? kCoral() : kEmerald()).CGColor;
        }
        if (_bubbleDot) {
            _bubbleDot.layer.backgroundColor = (locked ? kCoral() : kEmerald()).CGColor;
        }
        _orbLabel.stringValue = [NSString stringWithFormat:@"%u FPS  ·  %.1f ms%@%@%@  %@",
                                 _clientFps, _rttUs / 1000.0, resTag, encTag, lockTag, _panelExpanded ? @"▴" : @"▾"];
        _tileFpsVal.stringValue = [NSString stringWithFormat:@"%u", _clientFps];
        _tileRttVal.stringValue = [NSString stringWithFormat:@"%.1f ms", _rttUs / 1000.0];
        _tileEncVal.stringValue = [NSString stringWithFormat:@"%.1f ms", _hostEncUs / 1000.0];
        _tileBwVal.stringValue = (_lossPermille > 0)
            ? [NSString stringWithFormat:@"%.1f M (%.1f%%)", _hostBitrateKbps / 1000.0, _lossPermille / 10.0]
            : [NSString stringWithFormat:@"%.1f M", _hostBitrateKbps / 1000.0];
    }
    [self layoutHudOverlay];
}

- (void)pollClipboardTimer {
    NSPasteboard* pb = [NSPasteboard generalPasteboard];
    if (pb.changeCount == _lastClipCount) return;
    _lastClipCount = pb.changeCount;
    NSString* s = [pb stringForType:NSPasteboardTypeString];
    if (!s || s.length == 0) return;
    std::string txt(s.UTF8String);
    if (txt != _lastClipText) {
        _lastClipText = txt;
        novadesk::ByteWriter w;
        w.write_str32(txt);
        [self enqueueTcpHigh:novadesk::TcpMsgType::CLIPBOARD_TEXT payload:w.data()];
    }
}

- (void)reloadDisplayPopupSelectingIndex:(uint16_t)activeIdx {
    [_displayPopup removeAllItems];
    NSInteger selectPos = 0;
    for (size_t i = 0; i < _displays.size(); ++i) {
        const auto& d = _displays[i];
        BOOL isVirt = (d.name.rfind("Virtual", 0) == 0);
        NSString* label = isVirt
            ? [NSString stringWithFormat:@"%@ (%ux%u) [Virtual]",
               safeNSString(d.name), d.width, d.height]
            : [NSString stringWithFormat:@"%@ (%ux%u)",
               safeNSString(d.name), d.width, d.height];
        NSMenuItem* item = [[NSMenuItem alloc] initWithTitle:label action:nil keyEquivalent:@""];
        item.tag = static_cast<NSInteger>(d.index);
        [_displayPopup.menu addItem:item];
        if (d.index == activeIdx) {
            selectPos = static_cast<NSInteger>(i);
            std::lock_guard<std::mutex> lk(_statsMu);
            if (d.width > 0 && d.height > 0) {
                _streamWidth = d.width;
                _streamHeight = d.height;
            }
        }
    }
    if (_displayPopup.numberOfItems == 0) {
        NSMenuItem* item = [[NSMenuItem alloc] initWithTitle:@"Primary Display" action:nil keyEquivalent:@""];
        item.tag = 0;
        [_displayPopup.menu addItem:item];
        selectPos = 0;
    }
    if (selectPos >= 0 && selectPos < _displayPopup.numberOfItems) {
        [_displayPopup selectItemAtIndex:selectPos];
    }
}

- (void)resPopupChanged:(id)sender {
    NSInteger idx = _resPopup ? _resPopup.indexOfSelectedItem : 0;
    if (idx == 15) {
        NSInteger dPos = _displayPopup ? _displayPopup.indexOfSelectedItem : 0;
        if (dPos >= 0 && static_cast<size_t>(dPos) < _displays.size()) {
            const auto& d = _displays[static_cast<size_t>(dPos)];
            if (d.width > 0 && d.height > 0) {
                _customWField.stringValue = [NSString stringWithFormat:@"%u", d.width];
                _customHField.stringValue = [NSString stringWithFormat:@"%u", d.height];
            }
        }
        _customResRow.hidden = NO;
        [self layoutHudOverlay];
        [self.window makeFirstResponder:_customWField];
        return;
    }
    _customResRow.hidden = YES;
    [self layoutHudOverlay];
    [self streamSettingsChanged:sender];
    [self.window makeFirstResponder:_metalView];
}

- (void)applyCustomResolution:(id)sender {
    int cwRaw = std::max(0, _customWField ? _customWField.intValue : 1920);
    int chRaw = std::max(0, _customHField ? _customHField.intValue : 1200);
    uint16_t w = (cwRaw > 0 && chRaw > 0) ? static_cast<uint16_t>(std::clamp(cwRaw, 1, 65535)) : 1920;
    uint16_t h = (cwRaw > 0 && chRaw > 0) ? static_cast<uint16_t>(std::clamp(chRaw, 1, 65535)) : 1200;
    novadesk::sanitize_stream_resolution(w, h);
    _customWField.stringValue = [NSString stringWithFormat:@"%u", w];
    _customHField.stringValue = [NSString stringWithFormat:@"%u", h];

    NSUserDefaults* ud = [NSUserDefaults standardUserDefaults];
    [ud setInteger:w forKey:@"pref_custom_w"];
    [ud setInteger:h forKey:@"pref_custom_h"];

    [self streamSettingsChanged:sender];
    [self.window makeFirstResponder:_metalView];
}

- (void)streamSettingsChanged:(id)sender {
    (void)sender;
    static const uint32_t kBitrates[4] = {10000, 20000, 45000, 100000};
    static const uint16_t kFps[4] = {30, 60, 75, 120};
    static const uint16_t kPresetRes[12][2] = {
        {1280, 800}, {1440, 900}, {1600, 1000}, {1680, 1050},
        {1920, 1080}, {1920, 1200}, {2048, 1280}, {2560, 1440},
        {2560, 1600}, {2880, 1800}, {3440, 1440}, {3840, 2160},
    };
    NSInteger bIdx = std::clamp<NSInteger>(_qualitySeg.selectedSegment, 0, 3);
    NSInteger fIdx = std::clamp<NSInteger>(_fpsSeg.selectedSegment, 0, 3);
    NSInteger cIdx = std::clamp<NSInteger>(_codecSeg.selectedSegment, 0, 2);
    NSInteger dPos = _displayPopup.indexOfSelectedItem;
    uint16_t dispIdx = (dPos >= 0 && static_cast<size_t>(dPos) < _displays.size())
                           ? _displays[static_cast<size_t>(dPos)].index
                           : static_cast<uint16_t>(std::max<NSInteger>(0, dPos));

    novadesk::StreamConfig cfg = _opts.stream;
    cfg.display_index = dispIdx;
    cfg.target_fps = kFps[fIdx];
    cfg.bitrate_kbps = kBitrates[bIdx];
    if (cIdx == 2) cfg.video_codec = novadesk::VideoCodec::AV1;
    else if (cIdx == 1) cfg.video_codec = novadesk::VideoCodec::HEVC;
    else cfg.video_codec = novadesk::VideoCodec::H264;
    cfg.audio_codec = novadesk::OpusAudioEncoder::is_compiled()
                          ? novadesk::AudioCodec::OPUS
                          : novadesk::AudioCodec::IMA_ADPCM;
    cfg.audio_enabled = _audioMuted ? 0 : 1;
    cfg.mic_enabled = _micEnabled.load(std::memory_order_relaxed) ? 1 : 0;
    cfg.low_latency_mode = 1;

    NSInteger rIdx = _resPopup ? _resPopup.indexOfSelectedItem : 0;
    if (rIdx == 0) {
        NSScreen* scr = self.window.screen ?: [NSScreen mainScreen];
        if (scr) {
            CGSize sz = scr.frame.size;
            uint16_t w = static_cast<uint16_t>(std::clamp<int>(static_cast<int>(sz.width), 640, 4096));
            uint16_t h = static_cast<uint16_t>(std::clamp<int>(static_cast<int>(sz.height), 480, 2160));
            novadesk::sanitize_stream_resolution(w, h);
            cfg.desired_width = w;
            cfg.desired_height = h;
        } else {
            cfg.desired_width = _opts.stream.desired_width;
            cfg.desired_height = _opts.stream.desired_height;
        }
    } else if (rIdx == 1) {
        NSScreen* scr = self.window.screen ?: [NSScreen mainScreen];
        if (scr) {
            CGSize sz = scr.frame.size;
            CGFloat sc = std::max<CGFloat>(1.0, scr.backingScaleFactor);
            uint16_t w = static_cast<uint16_t>(std::clamp<int>(static_cast<int>(sz.width * sc), 640, 4096));
            uint16_t h = static_cast<uint16_t>(std::clamp<int>(static_cast<int>(sz.height * sc), 480, 2160));
            novadesk::sanitize_stream_resolution(w, h);
            cfg.desired_width = w;
            cfg.desired_height = h;
        } else {
            cfg.desired_width = 2816;
            cfg.desired_height = 1760;
        }
    } else if (rIdx >= 2 && rIdx <= 13) {
        cfg.desired_width = kPresetRes[rIdx - 2][0];
        cfg.desired_height = kPresetRes[rIdx - 2][1];
    } else if (rIdx == 15) {
        int cwRaw = std::max(0, _customWField ? _customWField.intValue : 1920);
        int chRaw = std::max(0, _customHField ? _customHField.intValue : 1200);
        uint16_t w = (cwRaw > 0 && chRaw > 0) ? static_cast<uint16_t>(std::clamp(cwRaw, 1, 65535)) : 1920;
        uint16_t h = (cwRaw > 0 && chRaw > 0) ? static_cast<uint16_t>(std::clamp(chRaw, 1, 65535)) : 1200;
        novadesk::sanitize_stream_resolution(w, h);
        cfg.desired_width = w;
        cfg.desired_height = h;
    } else {
        cfg.desired_width = 0;
        cfg.desired_height = 0;
    }
    cfg.virtual_display_mode = _opts.stream.virtual_display_mode;

    novadesk::ByteWriter w;
    w.write_u16(cfg.display_index);
    w.write_u16(cfg.target_fps);
    w.write_u32(cfg.bitrate_kbps);
    w.write_u8(static_cast<uint8_t>(cfg.video_codec));
    w.write_u8(static_cast<uint8_t>(cfg.audio_codec));
    w.write_u8(cfg.audio_enabled);
    w.write_u8(cfg.low_latency_mode);
    w.write_u16(cfg.desired_width);
    w.write_u16(cfg.desired_height);
    w.write_u8(cfg.virtual_display_mode);
    novadesk::write_stream_config_v2_ext(w, cfg);
    [self enqueueTcpHigh:novadesk::TcpMsgType::STREAM_CONFIG payload:w.data()];
    if (_metalView && (!_customResRow || _customResRow.hidden)) {
        [self.window makeFirstResponder:_metalView];
    }
}

- (void)sendLocalFile:(NSString*)localPath {
    [self uploadLocalFile:localPath toRemoteDir:@""];
}

- (void)uploadLocalFile:(NSString*)localPath toRemoteDir:(NSString*)remoteDir {
    if (!_running || !localPath) return;
    uint32_t tid = _fileTid.fetch_add(1);
    std::string lp = localPath.UTF8String;
    std::string rd = remoteDir ? remoteDir.UTF8String : "";
    std::string fname = std::filesystem::path(lp).filename().string();
    std::error_code ec;
    uint64_t sz = std::filesystem::file_size(lp, ec);
    if (ec) sz = 0;
    {
        std::lock_guard<std::mutex> lk(_txFileMu);
        _txFiles[tid] = std::make_tuple(fname, lp, sz);
    }
    __weak NDStreamWindowController* weakSelf = self;
    dispatch_async(dispatch_get_main_queue(), ^{
        NDStreamWindowController* s = weakSelf;
        if (s && s.onTransferProgress) {
            s.onTransferProgress(tid, safeNSString(fname), safeNSString(lp),
                                 NO, 0, sz, NO, NO);
        }
    });
    std::thread([self, weakSelf, tid, lp, rd, fname, sz]() {
        @autoreleasepool {
            bool ok = novadesk::send_file_over_channel(
                self->_tcpCh, tid, lp, rd,
                [weakSelf, fname, lp](uint32_t cbTid, uint64_t done, uint64_t tot) {
                    @autoreleasepool {
                        dispatch_async(dispatch_get_main_queue(), ^{
                            NDStreamWindowController* s = weakSelf;
                            if (!s) return;
                            [s->_fileManager updateTransferProgressBytes:done total:tot label:@"Uploading..."];
                            if (s.onTransferProgress) {
                                s.onTransferProgress(cbTid, safeNSString(fname), safeNSString(lp),
                                                     NO, done, tot, NO, NO);
                            }
                        });
                    }
                },
                &self->_cancelTransfers);
            if (!ok && self->_running) {
                {
                    std::lock_guard<std::mutex> lk(self->_txFileMu);
                    self->_txFiles.erase(tid);
                }
                dispatch_async(dispatch_get_main_queue(), ^{
                    NDStreamWindowController* s = weakSelf;
                    if (!s) return;
                    [s->_fileManager handleTransferFinishedOk:NO message:@"Upload failed"];
                    if (s.onTransferProgress) {
                        s.onTransferProgress(tid, safeNSString(fname), safeNSString(lp),
                                             NO, 0, sz, NO, YES);
                    }
                });
            }
        }
    }).detach();
}

- (void)openFileManager:(id)sender {
    (void)sender;
    if (!_fileManager) {
        _fileManager = [[NDFileManagerWindowController alloc]
            initWithRemoteHostName:safeNSString(_opts.host)];
        __weak NDStreamWindowController* weakSelf = self;
        _fileManager.onRequestList = ^(NSString* path) {
            NDStreamWindowController* s = weakSelf;
            if (!s || !s->_running) return;
            novadesk::ByteWriter w;
            w.write_str16(path ? path.UTF8String : "");
            [s enqueueTcpHigh:novadesk::TcpMsgType::FS_LIST_REQ payload:w.data()];
        };
        _fileManager.onRequestMkdir = ^(NSString* path) {
            NDStreamWindowController* s = weakSelf;
            if (!s || !s->_running || !path) return;
            novadesk::ByteWriter w;
            w.write_str16(path.UTF8String);
            [s enqueueTcpHigh:novadesk::TcpMsgType::FS_MKDIR_REQ payload:w.data()];
        };
        _fileManager.onRequestDelete = ^(NSString* path) {
            NDStreamWindowController* s = weakSelf;
            if (!s || !s->_running || !path) return;
            novadesk::ByteWriter w;
            w.write_str16(path.UTF8String);
            [s enqueueTcpHigh:novadesk::TcpMsgType::FS_DELETE_REQ payload:w.data()];
        };
        _fileManager.onRequestUpload = ^(NSString* localPath, NSString* remoteDir) {
            NDStreamWindowController* s = weakSelf;
            if (s) [s uploadLocalFile:localPath toRemoteDir:remoteDir];
        };
        _fileManager.onRequestDownload = ^(NSString* remotePath, NSString* localDestDir) {
            NDStreamWindowController* s = weakSelf;
            if (!s || !s->_running || !remotePath) return;
            if (localDestDir) {
                std::lock_guard<std::mutex> lk(s->_dlDirMu);
                s->_activeDownloadDir = localDestDir.UTF8String;
            }
            uint32_t tid = s->_fileTid.fetch_add(1);
            novadesk::ByteWriter w;
            w.write_u32(tid);
            w.write_str16(remotePath.UTF8String);
            [s enqueueTcpHigh:novadesk::TcpMsgType::FS_DOWNLOAD_REQ payload:w.data()];
        };
    }
    _panelExpanded = NO;
    _controlPanel.hidden = YES;
    [_fileManager openAndRefresh];
}

- (void)toggleControlPanel:(id)sender {
    (void)sender;
    if (_hudCollapsed) {
        [self setHudCollapsed:NO];
        return;
    }
    _panelExpanded = !_panelExpanded;
    _controlPanel.hidden = !_panelExpanded;
    [self layoutHudOverlay];
    if (!_panelExpanded) {
        [self.window makeFirstResponder:_metalView];
    }
    [self updateHudTimer];
}

- (void)micLoop {
    novadesk::MacMicCapture micCap;
    novadesk::OpusAudioEncoder micEnc;
    bool capOpen = false;
    bool encOpen = false;
    constexpr size_t kMicFrames = 480;
    std::vector<int16_t> mpcm(kMicFrames);
    std::vector<uint8_t> mpkt;

    while (_running) {
        if (!_micEnabled.load(std::memory_order_relaxed)) {
            if (capOpen) {
                micCap.close();
                capOpen = false;
            }
            if (encOpen) {
                micEnc.close();
                encOpen = false;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
            continue;
        }
        if (!capOpen) {
            capOpen = micCap.init(48000, 1);
            if (!capOpen) {
                std::this_thread::sleep_for(std::chrono::milliseconds(200));
                continue;
            }
            encOpen = micEnc.init(48000, 1, 48, true);
        }
        if (!micCap.read_frames(mpcm.data(), kMicFrames)) {
            continue;
        }
        novadesk::AudioCodec mcodec = novadesk::AudioCodec::PCM16;
        bool encoded = (encOpen && micEnc.encode(mpcm.data(), kMicFrames, mpkt) && !mpkt.empty());
        if (encoded) mcodec = novadesk::AudioCodec::OPUS;

        novadesk::ByteWriter mw(24 + (encoded ? mpkt.size() : mpcm.size() * sizeof(int16_t)));
        mw.write_u8(static_cast<uint8_t>(novadesk::UdpMsgType::UDP_MIC_AUDIO));
        mw.write_u32(_micSeq.fetch_add(1, std::memory_order_relaxed));
        mw.write_u8(static_cast<uint8_t>(mcodec));
        mw.write_u16(static_cast<uint16_t>(kMicFrames));
        mw.write_u64(novadesk::steady_now_us());
        if (encoded) {
            mw.write_bytes(mpkt.data(), mpkt.size());
        } else {
            mw.write_bytes(mpcm.data(), mpcm.size() * sizeof(int16_t));
        }
        [self sendUdpPayload:mw.data()];
    }
    if (encOpen) micEnc.close();
    if (capOpen) micCap.close();
}

- (void)toggleAudio:(id)sender {
    (void)sender;
    _audioMuted = !_audioMuted;
    _btnAudio.title = _audioMuted ? @"Muted" : @"Audio On";
    [self streamSettingsChanged:nil];
    [self.window makeFirstResponder:_metalView];
}

- (void)toggleMic:(id)sender {
    (void)sender;
    bool nextMic = !_micEnabled.load(std::memory_order_relaxed);
    _micEnabled.store(nextMic, std::memory_order_relaxed);
    _btnMic.title = nextMic ? @"Mic On" : @"Mic Off";
    [self streamSettingsChanged:nil];
    [self.window makeFirstResponder:_metalView];
}

- (void)toggleCmdMap:(id)sender {
    (void)sender;
    _metalView.mapCmdToCtrl = !_metalView.mapCmdToCtrl;
    _btnCmdCtrl.title = _metalView.mapCmdToCtrl ? @"Cmd→Ctrl" : @"Cmd=Super";
    [self.window makeFirstResponder:_metalView];
}

- (void)toggleMouseLock:(id)sender {
    (void)sender;
    BOOL nextLock = !_metalView.relativeMouseMode;
    if (nextLock) {
        _panelExpanded = NO;
        _controlPanel.hidden = YES;
        _manualMouseLock = YES;
        _autoLockedByHost = NO;
    } else {
        _manualMouseLock = NO;
        _autoLockedByHost = NO;
    }
    _metalView.relativeMouseMode = nextLock;
    _btnLock.title = nextLock ? @"Exit Game" : @"Game Mode";
    [self.window makeFirstResponder:_metalView];
    [self updateHudTimer];
}

- (void)togglePrivacy:(id)sender {
    (void)sender;
    _privacyOn = !_privacyOn;
    _btnPrivacy.title = _privacyOn ? @"Privacy On" : @"Privacy";
    novadesk::ByteWriter w;
    w.write_u8(_privacyOn ? 1 : 0);
    [self enqueueTcpHigh:novadesk::TcpMsgType::PRIVACY_MODE payload:w.data()];
    [self.window makeFirstResponder:_metalView];
}

- (void)toggleHud {
    [self setHudCollapsed:!_hudCollapsed];
}

- (void)toggleFull:(id)sender {
    (void)sender;
    [self.window toggleFullScreen:nil];
    [self.window makeFirstResponder:_metalView];
}

- (void)disconnectClicked:(id)sender {
    (void)sender;
    [self.window close];
}

- (void)windowDidBecomeKey:(NSNotification*)notification {
    (void)notification;
    if (_metalView && (!_customResRow || _customResRow.hidden)) {
        [self.window makeFirstResponder:_metalView];
    }
}

- (void)windowDidResize:(NSNotification*)notification {
    (void)notification;
    [self layoutHudOverlay];
}

- (void)windowDidEnterFullScreen:(NSNotification*)notification {
    (void)notification;
    [self layoutHudOverlay];
    if (_metalView && (!_customResRow || _customResRow.hidden)) {
        [self.window makeFirstResponder:_metalView];
    }
}

- (void)windowDidExitFullScreen:(NSNotification*)notification {
    (void)notification;
    [self layoutHudOverlay];
    if (_metalView && (!_customResRow || _customResRow.hidden)) {
        [self.window makeFirstResponder:_metalView];
    }
}

- (void)windowDidResignKey:(NSNotification*)notification {
    (void)notification;
    _hudDragging = NO;
    _hudHovered = NO;
    [self refreshHudBorder];
    _manualMouseLock = NO;
    _autoLockedByHost = NO;
    if (_metalView.relativeMouseMode) {
        _metalView.relativeMouseMode = NO;
        _btnLock.title = @"Game Mode";
        [self updateHudTimer];
    }
    [_metalView releaseAllPressedKeys];
}

- (void)windowWillClose:(NSNotification*)notification {
    (void)notification;
    _closed = true;
    if (_keyMonitor) {
        [NSEvent removeMonitor:_keyMonitor];
        _keyMonitor = nil;
    }
    [_hudTimer invalidate];
    _hudTimer = nil;
    [_clipTimer invalidate];
    _clipTimer = nil;
    if (_fileManager) {
        [_fileManager close];
        _fileManager = nil;
    }
    [_metalView releaseAllPressedKeys];
    [_metalView shutdown];
    if (_running.exchange(false)) {
        _cancelTransfers = true;
        if (!_remoteClosed.load()) {
            _tcpCh.send_msg(novadesk::TcpMsgType::DISCONNECT);
        }
        _txCv.notify_all();
        _decCv.notify_all();
        _tcpCh.close();
        _udpSock.close();
        if (_txThread.joinable()) _txThread.join();
        if (_decodeThread.joinable()) _decodeThread.join();
        if (_udpThread.joinable()) _udpThread.join();
        if (_tcpThread.joinable()) _tcpThread.join();
        if (_micThread.joinable()) _micThread.join();
        _audioPlayer.close();
    }
    _gamepadClient.stop();
    if (_onClosed) {
        auto cb = _onClosed;
        _onClosed = nil;
        cb(nil);
    }
}

- (void)dealloc {
    _gamepadClient.stop();
}

@end
