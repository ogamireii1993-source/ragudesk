#import "mac_file_manager.hpp"
#import <QuartzCore/QuartzCore.h>

#include "../../core/net_socket.hpp"
#include "../../core/session.hpp"
#include "../../core/trust_store.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <mutex>
#include <thread>

namespace {
NSColor* fmColor(double r, double g, double b, double a = 1.0) {
    return [NSColor colorWithSRGBRed:r green:g blue:b alpha:a];
}

NSString* formatByteSize(uint64_t bytes) {
    if (bytes < 1024ULL) return [NSString stringWithFormat:@"%llu B", bytes];
    if (bytes < 1024ULL * 1024ULL) return [NSString stringWithFormat:@"%.1f KB", bytes / 1024.0];
    if (bytes < 1024ULL * 1024ULL * 1024ULL) return [NSString stringWithFormat:@"%.1f MB", bytes / (1024.0 * 1024.0)];
    return [NSString stringWithFormat:@"%.2f GB", bytes / (1024.0 * 1024.0 * 1024.0)];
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

@interface NDFMProgressBar : NSView
@property(nonatomic, assign) double doubleValue;
@end

@implementation NDFMProgressBar {
    NSView* _fill;
    NSLayoutConstraint* _fillW;
}

- (instancetype)initWithFrame:(NSRect)frame {
    self = [super initWithFrame:frame];
    if (self) {
        self.wantsLayer = YES;
        self.layer.backgroundColor = fmColor(0x1F / 255.0, 0x29 / 255.0, 0x37 / 255.0).CGColor;
        self.layer.cornerRadius = 2.5;
        self.layer.masksToBounds = YES;

        _fill = [[NSView alloc] init];
        _fill.wantsLayer = YES;
        _fill.layer.backgroundColor = fmColor(0x22 / 255.0, 0xC5 / 255.0, 0x94 / 255.0).CGColor;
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

- (void)setDoubleValue:(double)doubleValue {
    _doubleValue = std::clamp(doubleValue, 0.0, 100.0);
    [self updateFillWidth];
}

- (void)layout {
    [super layout];
    [self updateFillWidth];
}

- (void)updateFillWidth {
    CGFloat w = self.bounds.size.width;
    _fillW.constant = (w > 0.0) ? (w * (_doubleValue / 100.0)) : 0.0;
}

@end

@interface NDFMButton : NSButton
@property(nonatomic, assign) BOOL primaryCoral;
@end

@implementation NDFMButton {
    CAGradientLayer* _grad;
    NSTrackingArea* _track;
    BOOL _hovered;
}

+ (instancetype)buttonWithTitle:(NSString*)title
                         symbol:(NSString*)sym
                   primaryCoral:(BOOL)coral
                         target:(id)target
                         action:(SEL)action {
    NDFMButton* b = [[NDFMButton alloc] initWithFrame:NSZeroRect];
    b.primaryCoral = coral;
    b.bordered = NO;
    b.bezelStyle = NSBezelStyleRegularSquare;
    b.target = target;
    b.action = action;
    b.title = title ?: @"";
    if (sym.length > 0) {
        if (@available(macOS 11.0, *)) {
            NSImage* img = [NSImage imageWithSystemSymbolName:sym accessibilityDescription:title];
            b.image = img;
            b.imagePosition = NSImageLeading;
        }
    }
    b.font = [NSFont systemFontOfSize:(coral ? 12 : 11) weight:NSFontWeightSemibold];
    b.wantsLayer = YES;
    b.layer.cornerRadius = 8.0;
    [b refreshStyle];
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
    [self refreshStyle];
}

- (void)mouseExited:(NSEvent*)event {
    [super mouseExited:event];
    _hovered = NO;
    [self refreshStyle];
}

- (void)layout {
    [super layout];
    if (_grad) _grad.frame = self.bounds;
}

- (void)refreshStyle {
    self.wantsLayer = YES;
    if (_primaryCoral) {
        if (!_grad) {
            _grad = [CAGradientLayer layer];
            _grad.startPoint = CGPointMake(0.0, 0.5);
            _grad.endPoint = CGPointMake(1.0, 0.5);
            _grad.cornerRadius = 8.0;
            [self.layer insertSublayer:_grad atIndex:0];
        }
        _grad.colors = @[
            (id)fmColor(0xE9 / 255.0, 0x53 / 255.0, 0x4F / 255.0).CGColor,
            (id)fmColor(0xF4 / 255.0, 0x7A / 255.0, 0x60 / 255.0).CGColor
        ];
        _grad.opacity = _hovered ? 0.90f : 1.0f;
        _grad.frame = self.bounds;
        self.layer.borderWidth = 0.0;
        self.contentTintColor = [NSColor whiteColor];
        self.attributedTitle = [[NSAttributedString alloc]
            initWithString:(self.title ?: @"")
                attributes:@{
                    NSFontAttributeName: self.font,
                    NSForegroundColorAttributeName: [NSColor whiteColor]
                }];
    } else {
        if (_grad) {
            [_grad removeFromSuperlayer];
            _grad = nil;
        }
        NSColor* bg = _hovered ? fmColor(0x29 / 255.0, 0x33 / 255.0, 0x47 / 255.0)
                               : fmColor(0x20 / 255.0, 0x28 / 255.0, 0x38 / 255.0);
        self.layer.backgroundColor = bg.CGColor;
        self.layer.borderWidth = 1.0;
        self.layer.borderColor = fmColor(1.0, 1.0, 1.0, _hovered ? 0.18 : 0.10).CGColor;
        NSColor* fg = fmColor(0xE2 / 255.0, 0xE8 / 255.0, 0xF0 / 255.0);
        self.contentTintColor = fg;
        self.attributedTitle = [[NSAttributedString alloc]
            initWithString:(self.title ?: @"")
                attributes:@{
                    NSFontAttributeName: self.font,
                    NSForegroundColorAttributeName: fg
                }];
    }
}

@end

@implementation NDFileManagerWindowController {
    NSString* _hostName;
    NSTextField* _localPathLabel;
    NSTextField* _remotePathLabel;
    NSTableView* _localTable;
    NSTableView* _remoteTable;
    NDFMProgressBar* _progressBar;
    NSTextField* _statusLabel;

    std::mutex _localDirMu;
    std::string _localDir;
    std::vector<novadesk::FsEntry> _localEntries;

    std::string _remoteDir;
    std::vector<novadesk::FsEntry> _remoteEntries;

    // Standalone connection state (when opened directly from Launcher without video stream)
    bool _standalone;
    novadesk::SecureTcpChannel _standaloneCh;
    dispatch_queue_t _standaloneTxQueue;
    std::atomic<bool> _standaloneRunning;
    std::atomic<bool> _standaloneCancel;
    std::atomic<bool> _standaloneClosed;
    std::thread _standaloneRxThread;
    std::atomic<uint32_t> _standaloneTid;
}

- (instancetype)initWithRemoteHostName:(NSString*)hostName {
    NSRect frame = NSMakeRect(160, 140, 980, 620);
    NSWindow* win = [[NSWindow alloc]
        initWithContentRect:frame
                  styleMask:(NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                             NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable)
                    backing:NSBackingStoreBuffered
                      defer:NO];
    win.appearance = [NSAppearance appearanceNamed:NSAppearanceNameDarkAqua];
    win.backgroundColor = fmColor(0x0E / 255.0, 0x13 / 255.0, 0x1D / 255.0);
    win.title = [NSString stringWithFormat:@"RaguDesk File Manager — %@", hostName ?: @"Remote"];

    self = [super initWithWindow:win];
    if (self) {
        _hostName = [hostName copy] ?: @"Remote";
        _standalone = false;
        _standaloneRunning = false;
        _standaloneCancel = false;
        _standaloneClosed = false;
        _standaloneTid = 500;
        _standaloneTxQueue = dispatch_queue_create("com.novadesk.fm.tx", DISPATCH_QUEUE_SERIAL);
        const char* home = std::getenv("HOME");
        std::string initDir = home ? std::string(home) + "/Downloads" : "/tmp";
        std::error_code ec;
        if (!std::filesystem::is_directory(initDir, ec)) {
            initDir = home ? std::string(home) : "/";
        }
        {
            std::lock_guard<std::mutex> lk(_localDirMu);
            _localDir = initDir;
        }
        win.delegate = self;
        [self buildUI];
        [self reloadLocalDirectory:initDir];
    }
    return self;
}

- (void)buildUI {
    NSView* root = self.window.contentView;

    // Header
    NSTextField* hdr = [NSTextField labelWithString:@"Bidirectional File Manager"];
    hdr.font = [NSFont systemFontOfSize:17 weight:NSFontWeightBold];
    hdr.textColor = fmColor(0xF8 / 255.0, 0xFA / 255.0, 0xFC / 255.0);
    hdr.translatesAutoresizingMaskIntoConstraints = NO;
    [root addSubview:hdr];

    NSTextField* sub = [NSTextField labelWithString:@"Drag & drop or select files to transfer in either direction (E2EE ChaCha20-Poly1305)"];
    sub.font = [NSFont systemFontOfSize:11];
    sub.textColor = fmColor(0x7D / 255.0, 0x8B / 255.0, 0x9D / 255.0);
    sub.translatesAutoresizingMaskIntoConstraints = NO;
    [root addSubview:sub];

    // Left Pane (Local MacBook)
    NSBox* localBox = [self makePaneBox];
    // Right Pane (Remote Linux/Mac)
    NSBox* remoteBox = [self makePaneBox];
    [root addSubview:localBox];
    [root addSubview:remoteBox];

    // Center Action Column
    NSStackView* midStack = [[NSStackView alloc] init];
    midStack.orientation = NSUserInterfaceLayoutOrientationVertical;
    midStack.spacing = 12;
    midStack.translatesAutoresizingMaskIntoConstraints = NO;
    [root addSubview:midStack];

    NSButton* btnUpload = [self makeAccentButton:@"Upload →" symbol:@"arrow.right.circle.fill" primary:YES action:@selector(uploadSelected:)];
    NSButton* btnDownload = [self makeAccentButton:@"← Download" symbol:@"arrow.left.circle.fill" primary:NO action:@selector(downloadSelected:)];
    [midStack addArrangedSubview:btnUpload];
    [midStack addArrangedSubview:btnDownload];

    // Bottom Progress Strip
    _progressBar = [[NDFMProgressBar alloc] initWithFrame:NSMakeRect(0, 0, 400, 5)];
    _progressBar.translatesAutoresizingMaskIntoConstraints = NO;
    [root addSubview:_progressBar];
    [_progressBar.heightAnchor constraintEqualToConstant:5].active = YES;

    _statusLabel = [NSTextField labelWithString:@"Ready for transfers."];
    _statusLabel.font = [NSFont systemFontOfSize:12];
    _statusLabel.textColor = fmColor(0x94 / 255.0, 0xA3 / 255.0, 0xB8 / 255.0);
    _statusLabel.translatesAutoresizingMaskIntoConstraints = NO;
    [root addSubview:_statusLabel];

    // Populate Local & Remote Panes
    [self populateLocalPane:localBox.contentView title:@"This MacBook (Local)"];
    [self populateRemotePane:remoteBox.contentView
                       title:[NSString stringWithFormat:@"%@ (Remote)", _hostName]];

    [NSLayoutConstraint activateConstraints:@[
        [hdr.topAnchor constraintEqualToAnchor:root.topAnchor constant:14],
        [hdr.leadingAnchor constraintEqualToAnchor:root.leadingAnchor constant:18],

        [sub.topAnchor constraintEqualToAnchor:hdr.bottomAnchor constant:2],
        [sub.leadingAnchor constraintEqualToAnchor:root.leadingAnchor constant:18],

        [localBox.topAnchor constraintEqualToAnchor:sub.bottomAnchor constant:12],
        [localBox.leadingAnchor constraintEqualToAnchor:root.leadingAnchor constant:16],
        [localBox.bottomAnchor constraintEqualToAnchor:_progressBar.topAnchor constant:-12],

        [midStack.centerXAnchor constraintEqualToAnchor:root.centerXAnchor],
        [midStack.centerYAnchor constraintEqualToAnchor:localBox.centerYAnchor],
        [midStack.leadingAnchor constraintEqualToAnchor:localBox.trailingAnchor constant:10],
        [midStack.widthAnchor constraintEqualToConstant:124],

        [remoteBox.topAnchor constraintEqualToAnchor:localBox.topAnchor],
        [remoteBox.leadingAnchor constraintEqualToAnchor:midStack.trailingAnchor constant:10],
        [remoteBox.trailingAnchor constraintEqualToAnchor:root.trailingAnchor constant:-16],
        [remoteBox.bottomAnchor constraintEqualToAnchor:localBox.bottomAnchor],
        [remoteBox.widthAnchor constraintEqualToAnchor:localBox.widthAnchor],

        [_progressBar.leadingAnchor constraintEqualToAnchor:root.leadingAnchor constant:18],
        [_progressBar.trailingAnchor constraintEqualToAnchor:root.trailingAnchor constant:-18],
        [_progressBar.bottomAnchor constraintEqualToAnchor:_statusLabel.topAnchor constant:-6],

        [_statusLabel.leadingAnchor constraintEqualToAnchor:root.leadingAnchor constant:18],
        [_statusLabel.trailingAnchor constraintEqualToAnchor:root.trailingAnchor constant:-18],
        [_statusLabel.bottomAnchor constraintEqualToAnchor:root.bottomAnchor constant:-12]
    ]];
}

- (NSBox*)makePaneBox {
    NSBox* box = [[NSBox alloc] init];
    box.titlePosition = NSNoTitle;
    box.boxType = NSBoxCustom;
    box.cornerRadius = 13.0;
    box.fillColor = fmColor(0x16 / 255.0, 0x1E / 255.0, 0x2B / 255.0);
    box.borderColor = fmColor(1.0, 1.0, 1.0, 0.08);
    box.borderWidth = 1.0;
    box.contentViewMargins = NSZeroSize;
    box.translatesAutoresizingMaskIntoConstraints = NO;
    return box;
}

- (NSButton*)makeAccentButton:(NSString*)title symbol:(NSString*)sym primary:(BOOL)primary action:(SEL)act {
    NDFMButton* b = [NDFMButton buttonWithTitle:title symbol:sym primaryCoral:primary target:self action:act];
    b.translatesAutoresizingMaskIntoConstraints = NO;
    [b.widthAnchor constraintEqualToConstant:124].active = YES;
    [b.heightAnchor constraintEqualToConstant:34].active = YES;
    return b;
}

- (NSTableView*)makeFileTableWithDoubleAction:(SEL)dblAct {
    NSTableView* tv = [[NSTableView alloc] init];
    tv.allowsMultipleSelection = YES;
    tv.rowHeight = 25.0;
    tv.usesAlternatingRowBackgroundColors = NO;
    tv.backgroundColor = fmColor(0x11 / 255.0, 0x17 / 255.0, 0x22 / 255.0);
    tv.gridColor = fmColor(1.0, 1.0, 1.0, 0.05);
    tv.gridStyleMask = NSTableViewSolidHorizontalGridLineMask;
    tv.columnAutoresizingStyle = NSTableViewFirstColumnOnlyAutoresizingStyle;

    NSTableColumn* nameCol = [[NSTableColumn alloc] initWithIdentifier:@"name"];
    nameCol.title = @"Name";
    nameCol.width = 270;
    nameCol.minWidth = 120;
    nameCol.resizingMask = NSTableColumnAutoresizingMask | NSTableColumnUserResizingMask;
    [tv addTableColumn:nameCol];

    NSTableColumn* sizeCol = [[NSTableColumn alloc] initWithIdentifier:@"size"];
    sizeCol.title = @"Size";
    sizeCol.width = 90;
    sizeCol.minWidth = 65;
    sizeCol.resizingMask = NSTableColumnUserResizingMask;
    [tv addTableColumn:sizeCol];

    tv.dataSource = self;
    tv.delegate = self;
    tv.target = self;
    tv.doubleAction = dblAct;
    return tv;
}

- (void)populateLocalPane:(NSView*)cv title:(NSString*)title {
    NSTextField* titleLbl = [NSTextField labelWithString:title];
    titleLbl.font = [NSFont systemFontOfSize:12 weight:NSFontWeightBold];
    titleLbl.textColor = [NSColor whiteColor];
    titleLbl.translatesAutoresizingMaskIntoConstraints = NO;
    [cv addSubview:titleLbl];

    NDFMButton* bHome = [NDFMButton buttonWithTitle:@"Home" symbol:nil primaryCoral:NO target:self action:@selector(localHome:)];
    NDFMButton* bDesk = [NDFMButton buttonWithTitle:@"Desktop" symbol:nil primaryCoral:NO target:self action:@selector(localDesktop:)];
    NDFMButton* bDl = [NDFMButton buttonWithTitle:@"Downloads" symbol:nil primaryCoral:NO target:self action:@selector(localDownloads:)];
    NDFMButton* bUp = [NDFMButton buttonWithTitle:@"Up" symbol:nil primaryCoral:NO target:self action:@selector(localUp:)];
    for (NSButton* b in @[bHome, bDesk, bDl, bUp]) {
        [b.heightAnchor constraintEqualToConstant:24].active = YES;
        [b.widthAnchor constraintGreaterThanOrEqualToConstant:52].active = YES;
    }

    NSStackView* bar = [NSStackView stackViewWithViews:@[bHome, bDesk, bDl, bUp]];
    bar.spacing = 6;
    bar.translatesAutoresizingMaskIntoConstraints = NO;
    [cv addSubview:bar];

    _localPathLabel = [NSTextField labelWithString:@""];
    _localPathLabel.font = [NSFont monospacedSystemFontOfSize:11 weight:NSFontWeightRegular];
    _localPathLabel.textColor = fmColor(0x94 / 255.0, 0xA3 / 255.0, 0xB8 / 255.0);
    _localPathLabel.lineBreakMode = NSLineBreakByTruncatingMiddle;
    _localPathLabel.translatesAutoresizingMaskIntoConstraints = NO;
    [cv addSubview:_localPathLabel];

    NSScrollView* scroll = [[NSScrollView alloc] init];
    scroll.hasVerticalScroller = YES;
    scroll.drawsBackground = NO;
    scroll.wantsLayer = YES;
    scroll.layer.cornerRadius = 8.0;
    scroll.layer.borderWidth = 1.0;
    scroll.layer.borderColor = fmColor(1.0, 1.0, 1.0, 0.06).CGColor;
    scroll.translatesAutoresizingMaskIntoConstraints = NO;
    _localTable = [self makeFileTableWithDoubleAction:@selector(localDoubleClicked:)];
    scroll.documentView = _localTable;
    [cv addSubview:scroll];

    [NSLayoutConstraint activateConstraints:@[
        [titleLbl.topAnchor constraintEqualToAnchor:cv.topAnchor constant:10],
        [titleLbl.leadingAnchor constraintEqualToAnchor:cv.leadingAnchor constant:10],
        [titleLbl.trailingAnchor constraintEqualToAnchor:cv.trailingAnchor constant:-10],

        [bar.topAnchor constraintEqualToAnchor:titleLbl.bottomAnchor constant:6],
        [bar.leadingAnchor constraintEqualToAnchor:cv.leadingAnchor constant:8],

        [_localPathLabel.topAnchor constraintEqualToAnchor:bar.bottomAnchor constant:6],
        [_localPathLabel.leadingAnchor constraintEqualToAnchor:cv.leadingAnchor constant:10],
        [_localPathLabel.trailingAnchor constraintEqualToAnchor:cv.trailingAnchor constant:-10],

        [scroll.topAnchor constraintEqualToAnchor:_localPathLabel.bottomAnchor constant:6],
        [scroll.leadingAnchor constraintEqualToAnchor:cv.leadingAnchor constant:8],
        [scroll.trailingAnchor constraintEqualToAnchor:cv.trailingAnchor constant:-8],
        [scroll.bottomAnchor constraintEqualToAnchor:cv.bottomAnchor constant:-8]
    ]];
}

- (void)populateRemotePane:(NSView*)cv title:(NSString*)title {
    NSTextField* titleLbl = [NSTextField labelWithString:title];
    titleLbl.font = [NSFont systemFontOfSize:12 weight:NSFontWeightBold];
    titleLbl.textColor = [NSColor whiteColor];
    titleLbl.translatesAutoresizingMaskIntoConstraints = NO;
    [cv addSubview:titleLbl];

    NDFMButton* bHome = [NDFMButton buttonWithTitle:@"Home" symbol:nil primaryCoral:NO target:self action:@selector(remoteHome:)];
    NDFMButton* bUp = [NDFMButton buttonWithTitle:@"Up" symbol:nil primaryCoral:NO target:self action:@selector(remoteUp:)];
    NDFMButton* bMkdir = [NDFMButton buttonWithTitle:@"New Folder" symbol:nil primaryCoral:NO target:self action:@selector(remoteMkdir:)];
    NDFMButton* bDel = [NDFMButton buttonWithTitle:@"Delete" symbol:nil primaryCoral:NO target:self action:@selector(remoteDelete:)];
    NDFMButton* bRef = [NDFMButton buttonWithTitle:@"Refresh" symbol:nil primaryCoral:NO target:self action:@selector(remoteRefresh:)];
    for (NSButton* b in @[bHome, bUp, bMkdir, bDel, bRef]) {
        [b.heightAnchor constraintEqualToConstant:24].active = YES;
        [b.widthAnchor constraintGreaterThanOrEqualToConstant:46].active = YES;
    }

    NSStackView* bar = [NSStackView stackViewWithViews:@[bHome, bUp, bMkdir, bDel, bRef]];
    bar.spacing = 6;
    bar.translatesAutoresizingMaskIntoConstraints = NO;
    [cv addSubview:bar];

    _remotePathLabel = [NSTextField labelWithString:@"Loading..."];
    _remotePathLabel.font = [NSFont monospacedSystemFontOfSize:11 weight:NSFontWeightRegular];
    _remotePathLabel.textColor = fmColor(0x94 / 255.0, 0xA3 / 255.0, 0xB8 / 255.0);
    _remotePathLabel.lineBreakMode = NSLineBreakByTruncatingMiddle;
    _remotePathLabel.translatesAutoresizingMaskIntoConstraints = NO;
    [cv addSubview:_remotePathLabel];

    NSScrollView* scroll = [[NSScrollView alloc] init];
    scroll.hasVerticalScroller = YES;
    scroll.drawsBackground = NO;
    scroll.wantsLayer = YES;
    scroll.layer.cornerRadius = 8.0;
    scroll.layer.borderWidth = 1.0;
    scroll.layer.borderColor = fmColor(1.0, 1.0, 1.0, 0.06).CGColor;
    scroll.translatesAutoresizingMaskIntoConstraints = NO;
    _remoteTable = [self makeFileTableWithDoubleAction:@selector(remoteDoubleClicked:)];
    scroll.documentView = _remoteTable;
    [cv addSubview:scroll];

    [NSLayoutConstraint activateConstraints:@[
        [titleLbl.topAnchor constraintEqualToAnchor:cv.topAnchor constant:10],
        [titleLbl.leadingAnchor constraintEqualToAnchor:cv.leadingAnchor constant:10],
        [titleLbl.trailingAnchor constraintEqualToAnchor:cv.trailingAnchor constant:-10],

        [bar.topAnchor constraintEqualToAnchor:titleLbl.bottomAnchor constant:6],
        [bar.leadingAnchor constraintEqualToAnchor:cv.leadingAnchor constant:8],

        [_remotePathLabel.topAnchor constraintEqualToAnchor:bar.bottomAnchor constant:6],
        [_remotePathLabel.leadingAnchor constraintEqualToAnchor:cv.leadingAnchor constant:10],
        [_remotePathLabel.trailingAnchor constraintEqualToAnchor:cv.trailingAnchor constant:-10],

        [scroll.topAnchor constraintEqualToAnchor:_remotePathLabel.bottomAnchor constant:6],
        [scroll.leadingAnchor constraintEqualToAnchor:cv.leadingAnchor constant:8],
        [scroll.trailingAnchor constraintEqualToAnchor:cv.trailingAnchor constant:-8],
        [scroll.bottomAnchor constraintEqualToAnchor:cv.bottomAnchor constant:-8]
    ]];
}

// ============================================================================
// Standalone Mode (direct from Launcher)
// ============================================================================
- (void)connectStandaloneHost:(const std::string&)host
                         port:(uint16_t)port
                          pin:(const std::string&)pin
                   completion:(void (^)(BOOL ok, NSString* errorMsg))completion {
    [self connectStandaloneHost:host
                           port:port
                            pin:pin
                       clientId:novadesk::load_or_create_client_id()
                   trustedToken:""
                     completion:completion];
}

- (void)connectStandaloneHost:(const std::string&)host
                         port:(uint16_t)port
                          pin:(const std::string&)pin
                     clientId:(const std::string&)clientId
                 trustedToken:(const std::string&)trustedToken
                   completion:(void (^)(BOOL ok, NSString* errorMsg))completion {
    std::thread([self, host, port, pin, clientId, trustedToken, completion]() {
        @autoreleasepool {
            novadesk::TcpSocket sock = novadesk::TcpSocket::connect_to(host, port, 5000);
            if (!sock.valid()) {
                dispatch_async(dispatch_get_main_queue(), ^{
                    if (completion) completion(NO, @"Unable to connect to remote host.");
                });
                return;
            }
            if (self->_standaloneClosed.load()) {
                sock.close();
                dispatch_async(dispatch_get_main_queue(), ^{
                    if (completion) completion(NO, @"Cancelled.");
                });
                return;
            }

            novadesk::StreamConfig cfg{};
            cfg.audio_enabled = 0;
            novadesk::SessionCipher cipher;
            std::string cid = clientId.empty() ? novadesk::load_or_create_client_id() : clientId;
            auto hs = novadesk::perform_client_handshake(
                sock, pin, cfg, novadesk::get_local_hostname(), cipher, true,
                cid, trustedToken, true);
            if (!hs.ok) {
                NSString* err = safeNSString(hs.error);
                dispatch_async(dispatch_get_main_queue(), ^{
                    if (completion) completion(NO, err.length ? err : @"Authentication failed.");
                });
                return;
            }
            if (self->_standaloneClosed.load()) {
                sock.close();
                dispatch_async(dispatch_get_main_queue(), ^{
                    if (completion) completion(NO, @"Cancelled.");
                });
                return;
            }

            self->_standalone = true;
            self->_standaloneCancel = false;
            self->_standaloneCh.attach(std::move(sock), cipher, true);
            self->_standaloneRunning = true;

            dispatch_async(dispatch_get_main_queue(), ^{
                if (self->_standaloneClosed.load()) {
                    self->_standaloneRunning = false;
                    self->_standaloneCh.close();
                    if (completion) completion(NO, @"Cancelled.");
                    return;
                }

                __weak NDFileManagerWindowController* weakSelf = self;
                self.onRequestList = ^(NSString* path) {
                    NDFileManagerWindowController* s = weakSelf;
                    if (!s || !s->_standaloneRunning) return;
                    std::string p = path ? path.UTF8String : "";
                    dispatch_async(s->_standaloneTxQueue, ^{
                        if (!s->_standaloneRunning) return;
                        novadesk::ByteWriter w;
                        w.write_str16(p);
                        s->_standaloneCh.send_msg(novadesk::TcpMsgType::FS_LIST_REQ, w.data());
                    });
                };
                self.onRequestMkdir = ^(NSString* path) {
                    NDFileManagerWindowController* s = weakSelf;
                    if (!s || !s->_standaloneRunning || !path) return;
                    std::string p = path.UTF8String;
                    dispatch_async(s->_standaloneTxQueue, ^{
                        if (!s->_standaloneRunning) return;
                        novadesk::ByteWriter w;
                        w.write_str16(p);
                        s->_standaloneCh.send_msg(novadesk::TcpMsgType::FS_MKDIR_REQ, w.data());
                    });
                };
                self.onRequestDelete = ^(NSString* path) {
                    NDFileManagerWindowController* s = weakSelf;
                    if (!s || !s->_standaloneRunning || !path) return;
                    std::string p = path.UTF8String;
                    dispatch_async(s->_standaloneTxQueue, ^{
                        if (!s->_standaloneRunning) return;
                        novadesk::ByteWriter w;
                        w.write_str16(p);
                        s->_standaloneCh.send_msg(novadesk::TcpMsgType::FS_DELETE_REQ, w.data());
                    });
                };
                self.onRequestUpload = ^(NSString* localPath, NSString* remoteDir) {
                    NDFileManagerWindowController* s = weakSelf;
                    if (!s || !s->_standaloneRunning || !localPath) return;
                    uint32_t tid = s->_standaloneTid.fetch_add(1);
                    std::string lp = localPath.UTF8String;
                    std::string rd = remoteDir ? remoteDir.UTF8String : "";
                    std::thread([s, tid, lp, rd]() {
                        @autoreleasepool {
                            bool ok = novadesk::send_file_over_channel(
                                s->_standaloneCh, tid, lp, rd,
                                [s](uint32_t, uint64_t done, uint64_t tot) {
                                    dispatch_async(dispatch_get_main_queue(), ^{
                                        [s updateTransferProgressBytes:done total:tot label:@"Uploading..."];
                                    });
                                },
                                &s->_standaloneCancel);
                            if (!ok && s->_standaloneRunning) {
                                dispatch_async(dispatch_get_main_queue(), ^{
                                    [s handleTransferFinishedOk:NO message:@"Upload failed"];
                                });
                            }
                        }
                    }).detach();
                };
                self.onRequestDownload = ^(NSString* remotePath, NSString*) {
                    NDFileManagerWindowController* s = weakSelf;
                    if (!s || !s->_standaloneRunning || !remotePath) return;
                    uint32_t tid = s->_standaloneTid.fetch_add(1);
                    std::string rp = remotePath.UTF8String;
                    dispatch_async(s->_standaloneTxQueue, ^{
                        if (!s->_standaloneRunning) return;
                        novadesk::ByteWriter w;
                        w.write_u32(tid);
                        w.write_str16(rp);
                        s->_standaloneCh.send_msg(novadesk::TcpMsgType::FS_DOWNLOAD_REQ, w.data());
                    });
                };

                self->_standaloneRxThread = std::thread([self, host, port]() {
                    novadesk::FileReceiver fileRx;
                    while (self->_standaloneRunning) {
                        @autoreleasepool {
                            if (!self->_standaloneCh.poll_readable(50)) continue;
                            novadesk::TcpMsgType type{};
                            uint8_t flags = 0;
                            std::vector<uint8_t> payload;
                            if (!self->_standaloneCh.recv_msg(type, payload, flags, 2000)) {
                                self->_standaloneRunning = false;
                                dispatch_async(dispatch_get_main_queue(), ^{
                                    if (!self->_standaloneClosed.load()) {
                                        self->_statusLabel.stringValue = @"Remote connection closed.";
                                    }
                                });
                                break;
                            }
                            novadesk::ByteReader r(payload);
                            switch (type) {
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
                                            [self handleRemoteListResponseOk:ok path:ps entries:entries];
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
                                            [self handleRemoteOpResultOk:ok message:ms];
                                        });
                                    }
                                    break;
                                }
                                case novadesk::TcpMsgType::FILE_OFFER: {
                                    uint32_t tid = r.read_u32();
                                    uint64_t sz = r.read_u64();
                                    std::string fname = r.read_str16();
                                    (void)(r.remaining() >= 2 ? r.read_str16() : "");
                                    if (r.ok()) {
                                        std::string localDir;
                                        {
                                            std::lock_guard<std::mutex> lk(self->_localDirMu);
                                            localDir = self->_localDir;
                                        }
                                        fileRx.on_offer(tid, fname, sz, localDir, [self](uint32_t, uint64_t done, uint64_t tot) {
                                            dispatch_async(dispatch_get_main_queue(), ^{
                                                [self updateTransferProgressBytes:done total:tot label:@"Downloading..."];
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
                                        if (fileRx.on_done(tid, digest, saved)) {
                                            NSString* msg = [NSString stringWithFormat:@"Downloaded -> %@", safeNSString(saved)];
                                            dispatch_async(dispatch_get_main_queue(), ^{
                                                [self handleTransferFinishedOk:YES message:msg];
                                            });
                                        } else {
                                            dispatch_async(dispatch_get_main_queue(), ^{
                                                [self handleTransferFinishedOk:NO
                                                                     message:@"Download failed (checksum mismatch)"];
                                            });
                                        }
                                    }
                                    break;
                                }
                                case novadesk::TcpMsgType::FILE_ACK: {
                                    (void)r.read_u32();
                                    BOOL ok = r.read_u8() != 0;
                                    std::string p = r.read_str16();
                                    if (r.ok()) {
                                        NSString* msg = ok
                                            ? [NSString stringWithFormat:@"Uploaded -> %@", safeNSString(p)]
                                            : safeNSString(p);
                                        dispatch_async(dispatch_get_main_queue(), ^{
                                            [self handleTransferFinishedOk:ok message:msg];
                                        });
                                    }
                                    break;
                                }
                                case novadesk::TcpMsgType::DISCONNECT: {
                                    self->_standaloneRunning = false;
                                    break;
                                }
                                case novadesk::TcpMsgType::PAIR_GRANT: {
                                    std::string hid = r.read_str16();
                                    std::string hname = r.read_str16();
                                    std::string hos = r.read_str16();
                                    std::string tok = r.read_str16();
                                    if (r.ok() && !hid.empty() && !tok.empty()) {
                                        novadesk::SavedDevice dev;
                                        dev.host_id = hid;
                                        dev.hostname = hname;
                                        dev.os_name = hos;
                                        dev.ip = host;
                                        dev.port = port;
                                        dev.token = tok;
                                        novadesk::upsert_saved_device(dev);
                                        dispatch_async(dispatch_get_main_queue(), ^{
                                            if (self.onDevicePaired) self.onDevicePaired();
                                        });
                                    }
                                    break;
                                }
                                default:
                                    break;
                            }
                        }
                    }
                });

                [self openAndRefresh];
                if (completion) completion(YES, nil);
            });
        }
    }).detach();
}

// ============================================================================
// Navigation & Actions
// ============================================================================
- (void)openAndRefresh {
    [self showWindow:nil];
    [self.window makeKeyAndOrderFront:nil];
    if (_onRequestList) _onRequestList(@"");
}

- (NSString*)currentLocalDirectory {
    std::lock_guard<std::mutex> lk(_localDirMu);
    return safeNSString(_localDir);
}

- (void)reloadLocalDirectory:(const std::string&)path {
    std::string resolved, err;
    std::vector<novadesk::FsEntry> entries;
    if (novadesk::list_directory_entries(path, resolved, entries, err)) {
        {
            std::lock_guard<std::mutex> lk(_localDirMu);
            _localDir = resolved;
        }
        _localEntries = std::move(entries);
        _localPathLabel.stringValue = safeNSString(resolved);
        [_localTable reloadData];
    }
}

- (void)localHome:(id)sender { (void)sender; [self reloadLocalDirectory:""]; }
- (void)localDesktop:(id)sender {
    (void)sender;
    const char* home = std::getenv("HOME");
    [self reloadLocalDirectory:home ? std::string(home) + "/Desktop" : "/tmp"];
}
- (void)localDownloads:(id)sender {
    (void)sender;
    const char* home = std::getenv("HOME");
    [self reloadLocalDirectory:home ? std::string(home) + "/Downloads" : "/tmp"];
}
- (void)localUp:(id)sender {
    (void)sender;
    std::string cur;
    {
        std::lock_guard<std::mutex> lk(_localDirMu);
        cur = _localDir;
    }
    std::filesystem::path p(cur);
    if (p.has_parent_path()) [self reloadLocalDirectory:p.parent_path().string()];
}

- (void)localDoubleClicked:(id)sender {
    (void)sender;
    NSInteger row = _localTable.clickedRow;
    if (row < 0 || static_cast<size_t>(row) >= _localEntries.size()) return;
    const auto& e = _localEntries[static_cast<size_t>(row)];
    if (e.is_dir) {
        std::string cur;
        {
            std::lock_guard<std::mutex> lk(_localDirMu);
            cur = _localDir;
        }
        std::filesystem::path next = std::filesystem::path(cur) / e.name;
        [self reloadLocalDirectory:next.string()];
    }
}

- (void)remoteHome:(id)sender { (void)sender; if (_onRequestList) _onRequestList(@""); }
- (void)remoteRefresh:(id)sender {
    (void)sender;
    if (_onRequestList) _onRequestList(safeNSString(_remoteDir));
}
- (void)remoteUp:(id)sender {
    if (_remoteDir.empty()) return;
    std::filesystem::path p(_remoteDir);
    if (p.has_parent_path() && _onRequestList) {
        _onRequestList(safeNSString(p.parent_path().string()));
    }
}
- (void)remoteDoubleClicked:(id)sender {
    (void)sender;
    NSInteger row = _remoteTable.clickedRow;
    if (row < 0 || static_cast<size_t>(row) >= _remoteEntries.size()) return;
    const auto& e = _remoteEntries[static_cast<size_t>(row)];
    if (e.is_dir && _onRequestList) {
        std::filesystem::path next = std::filesystem::path(_remoteDir) / e.name;
        _onRequestList(safeNSString(next.string()));
    }
}

- (void)remoteMkdir:(id)sender {
    (void)sender;
    NSAlert* alert = [[NSAlert alloc] init];
    alert.messageText = @"Create Remote Folder";
    alert.informativeText = @"Enter new folder name:";
    [alert addButtonWithTitle:@"Create"];
    [alert addButtonWithTitle:@"Cancel"];
    NSTextField* tf = [[NSTextField alloc] initWithFrame:NSMakeRect(0, 0, 260, 24)];
    tf.stringValue = @"NewFolder";
    alert.accessoryView = tf;
    [alert beginSheetModalForWindow:self.window completionHandler:^(NSModalResponse resp) {
        if (resp == NSAlertFirstButtonReturn && tf.stringValue.length > 0 && self->_onRequestMkdir) {
            std::filesystem::path target = std::filesystem::path(self->_remoteDir) / tf.stringValue.UTF8String;
            self->_onRequestMkdir(safeNSString(target.string()));
        }
    }];
}

- (void)remoteDelete:(id)sender {
    (void)sender;
    NSInteger row = _remoteTable.selectedRow;
    if (row < 0 || static_cast<size_t>(row) >= _remoteEntries.size() || !_onRequestDelete) return;
    const auto& e = _remoteEntries[static_cast<size_t>(row)];
    std::filesystem::path target = std::filesystem::path(_remoteDir) / e.name;
    NSAlert* alert = [[NSAlert alloc] init];
    alert.messageText = @"Delete Remote Item?";
    alert.informativeText = [NSString stringWithFormat:@"Permanently delete '%@'?", safeNSString(e.name)];
    [alert addButtonWithTitle:@"Delete"];
    [alert addButtonWithTitle:@"Cancel"];
    [alert beginSheetModalForWindow:self.window completionHandler:^(NSModalResponse resp) {
        if (resp == NSAlertFirstButtonReturn) {
            self->_onRequestDelete(safeNSString(target.string()));
        }
    }];
}

- (void)uploadSelected:(id)sender {
    (void)sender;
    if (!_onRequestUpload) return;
    NSIndexSet* idxs = _localTable.selectedRowIndexes;
    std::string cur;
    {
        std::lock_guard<std::mutex> lk(_localDirMu);
        cur = _localDir;
    }
    [idxs enumerateIndexesUsingBlock:^(NSUInteger idx, BOOL*) {
        if (idx < self->_localEntries.size() && !self->_localEntries[idx].is_dir) {
            std::filesystem::path full = std::filesystem::path(cur) / self->_localEntries[idx].name;
            self->_onRequestUpload(safeNSString(full.string()), safeNSString(self->_remoteDir));
        }
    }];
}

- (void)downloadSelected:(id)sender {
    (void)sender;
    if (!_onRequestDownload) return;
    NSIndexSet* idxs = _remoteTable.selectedRowIndexes;
    NSString* localDest = [self currentLocalDirectory];
    [idxs enumerateIndexesUsingBlock:^(NSUInteger idx, BOOL*) {
        if (idx < self->_remoteEntries.size() && !self->_remoteEntries[idx].is_dir) {
            std::filesystem::path full = std::filesystem::path(self->_remoteDir) / self->_remoteEntries[idx].name;
            self->_onRequestDownload(safeNSString(full.string()), localDest);
        }
    }];
}

// ============================================================================
// Callbacks from Network Thread (called on Main Thread)
// ============================================================================
- (void)handleRemoteListResponseOk:(BOOL)ok
                              path:(NSString*)resolvedPath
                           entries:(const std::vector<novadesk::FsEntry>&)entries {
    if (!ok) {
        _statusLabel.stringValue = [NSString stringWithFormat:@"Remote error: %@", resolvedPath ?: @"failed"];
        return;
    }
    _remoteDir = resolvedPath ? resolvedPath.UTF8String : "";
    _remoteEntries = entries;
    _remotePathLabel.stringValue = resolvedPath ?: @"";
    [_remoteTable reloadData];
}

- (void)handleRemoteOpResultOk:(BOOL)ok message:(NSString*)msg {
    _statusLabel.stringValue = msg ?: (ok ? @"Done" : @"Operation failed");
    if (ok) [self remoteRefresh:nil];
}

- (void)updateTransferProgressBytes:(uint64_t)done total:(uint64_t)total label:(NSString*)label {
    double pct = (total > 0) ? (100.0 * static_cast<double>(done) / static_cast<double>(total)) : 100.0;
    _progressBar.doubleValue = pct;
    _statusLabel.stringValue = [NSString stringWithFormat:@"%@ %.0f%% (%@ / %@)",
                                label ?: @"Transferring", pct, formatByteSize(done), formatByteSize(total)];
}

- (void)handleTransferFinishedOk:(BOOL)ok message:(NSString*)msg {
    _progressBar.doubleValue = ok ? 100.0 : 0.0;
    _statusLabel.stringValue = msg ?: (ok ? @"Transfer complete" : @"Transfer failed");
    if (ok) {
        std::string cur;
        {
            std::lock_guard<std::mutex> lk(_localDirMu);
            cur = _localDir;
        }
        [self reloadLocalDirectory:cur];
        [self remoteRefresh:nil];
    }
}

// ============================================================================
// NSTableViewDataSource / Delegate
// ============================================================================
- (NSInteger)numberOfRowsInTableView:(NSTableView*)tableView {
    if (tableView == _localTable) return static_cast<NSInteger>(_localEntries.size());
    return static_cast<NSInteger>(_remoteEntries.size());
}

- (id)tableView:(NSTableView*)tableView objectValueForTableColumn:(NSTableColumn*)col row:(NSInteger)row {
    const auto& list = (tableView == _localTable) ? _localEntries : _remoteEntries;
    if (row < 0 || static_cast<size_t>(row) >= list.size()) return @"";
    const auto& e = list[static_cast<size_t>(row)];
    if ([col.identifier isEqualToString:@"name"]) {
        return [NSString stringWithFormat:@"%@%@", e.is_dir ? @"[DIR]  " : @"       ", safeNSString(e.name)];
    }
    return e.is_dir ? @"Folder" : formatByteSize(e.size);
}

- (void)tableView:(NSTableView*)tableView
  willDisplayCell:(id)cell
   forTableColumn:(NSTableColumn*)col
              row:(NSInteger)row {
    (void)tableView;
    (void)row;
    if ([cell isKindOfClass:[NSTextFieldCell class]]) {
        NSTextFieldCell* tc = (NSTextFieldCell*)cell;
        tc.textColor = [col.identifier isEqualToString:@"name"]
            ? fmColor(0xF1 / 255.0, 0xF5 / 255.0, 0xF9 / 255.0)
            : fmColor(0x94 / 255.0, 0xA3 / 255.0, 0xB8 / 255.0);
    }
}

- (void)windowWillClose:(NSNotification*)notification {
    (void)notification;
    _standaloneClosed = true;
    _standaloneCancel = true;
    if (_standalone && _standaloneRunning.exchange(false)) {
        _standaloneCh.send_msg(novadesk::TcpMsgType::DISCONNECT);
        _standaloneCh.close();
        if (_standaloneRxThread.joinable()) _standaloneRxThread.join();
    }
    if (_onClosed) {
        auto cb = _onClosed;
        _onClosed = nil;
        cb();
    }
}

@end
