#import <ApplicationServices/ApplicationServices.h>
#import <Cocoa/Cocoa.h>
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
#include <memory>
#include <mutex>
#include <signal.h>
#include <vector>

namespace {
NSColor* ndColor(double r, double g, double b, double a = 1.0) {
    return [NSColor colorWithSRGBRed:r green:g blue:b alpha:a];
}

// RaguOS Obsidian Precision Palette (#0B0D11 / #0E1117 / #13161D / #1B202A / #EF4444)
NSColor* kBgCanvas()     { return ndColor(0x0B / 255.0, 0x0D / 255.0, 0x11 / 255.0); }
NSColor* kBgSidebar()    { return ndColor(0x0E / 255.0, 0x11 / 255.0, 0x17 / 255.0); }
NSColor* kBgSurface()    { return ndColor(0x13 / 255.0, 0x16 / 255.0, 0x1D / 255.0); }
NSColor* kBgElevated()   { return ndColor(0x1B / 255.0, 0x20 / 255.0, 0x2A / 255.0); }
NSColor* kBorderHair()   { return ndColor(1.0, 1.0, 1.0, 0.10); }
NSColor* kTextPrimary()  { return ndColor(0xF3 / 255.0, 0xF4 / 255.0, 0xF6 / 255.0); }
NSColor* kTextSec()      { return ndColor(0x9C / 255.0, 0xA3 / 255.0, 0xAF / 255.0); }
NSColor* kTextMuted()    { return ndColor(0x6B / 255.0, 0x72 / 255.0, 0x80 / 255.0); }
NSColor* kCrimson()      { return ndColor(0xEF / 255.0, 0x44 / 255.0, 0x44 / 255.0); }
NSColor* kEmerald()      { return ndColor(0x22 / 255.0, 0xC5 / 255.0, 0x5E / 255.0); }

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

@interface NDFlippedView : NSView
@end

@implementation NDFlippedView
- (BOOL)isFlipped {
    return YES;
}
@end

@interface NDAppDelegate : NSObject <NSApplicationDelegate>
@end

@implementation NDAppDelegate {
    NSWindow* _mainWindow;
    NSView* _pageDevices;
    NSView* _pageHost;
    NSView* _pageSettings;
    NSButton* _navDevices;
    NSButton* _navHost;
    NSButton* _navSettings;
    NSView* _navInd0;
    NSView* _navInd1;
    NSView* _navInd2;

    // Devices page
    NSTextField* _ipField;
    NSTextField* _portField;
    NSTextField* _pinField;
    NSButton* _connectBtn;
    NSButton* _filesBtn;
    NSProgressIndicator* _spinner;
    NSTextField* _statusLabel;
    NSStackView* _savedDevicesStack;
    NSStackView* _deviceCardsStack;

    // Settings page
    NSPopUpButton* _codecPopup;
    NSPopUpButton* _fpsPopup;
    NSSlider* _bitrateSlider;
    NSTextField* _bitrateLabel;
    NSButton* _audioCheck;
    NSButton* _cmdCtrlCheck;
    NSButton* _matchResCheck;
    NSPopUpButton* _resScalePopup;
    NSView* _customResRow;
    NSTextField* _customWField;
    NSTextField* _customHField;
    NSPopUpButton* _vdispModePopup;

    // Host page
    NSTextField* _hostPinLabel;
    NSTextField* _hostStatusLabel;
    NSButton* _hostToggleBtn;
    NSButton* _hostNewPinBtn;
    NSButton* _hostRevokeBtn;
    NSTimer* _hostStatusTimer;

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

    [self setupMenus];
    [self buildMainWindow];
    [self loadSavedPrefs];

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

    // App Menu
    NSMenuItem* appItem = [[NSMenuItem alloc] init];
    [menubar addItem:appItem];
    NSMenu* appMenu = [[NSMenu alloc] init];
    [appMenu addItemWithTitle:@"Quit RaguDesk" action:@selector(terminate:) keyEquivalent:@"q"];
    [appItem setSubmenu:appMenu];

    // Edit Menu (enables Cmd+C/V/X/A/Z in text fields)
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

    // Window Menu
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

- (void)buildMainWindow {
    NSRect frame = NSMakeRect(180, 180, 940, 620);
    _mainWindow = [[NSWindow alloc]
        initWithContentRect:frame
                  styleMask:(NSWindowStyleMaskTitled | NSWindowStyleMaskClosable |
                             NSWindowStyleMaskMiniaturizable | NSWindowStyleMaskResizable |
                             NSWindowStyleMaskFullSizeContentView)
                    backing:NSBackingStoreBuffered
                      defer:NO];
    _mainWindow.titlebarAppearsTransparent = YES;
    _mainWindow.titleVisibility = NSWindowTitleHidden;
    _mainWindow.backgroundColor = kBgCanvas();
    _mainWindow.minSize = NSMakeSize(820, 540);

    NSView* root = _mainWindow.contentView;

    // Solid Obsidian Left Sidebar (#0E1117 + 1px hairline)
    NSView* sidebar = [[NSView alloc] init];
    sidebar.wantsLayer = YES;
    sidebar.layer.backgroundColor = kBgSidebar().CGColor;
    sidebar.translatesAutoresizingMaskIntoConstraints = NO;
    [root addSubview:sidebar];

    NSView* sideBorder = [[NSView alloc] init];
    sideBorder.wantsLayer = YES;
    sideBorder.layer.backgroundColor = kBorderHair().CGColor;
    sideBorder.translatesAutoresizingMaskIntoConstraints = NO;
    [sidebar addSubview:sideBorder];

    NSView* badge = [[NSView alloc] init];
    badge.wantsLayer = YES;
    badge.layer.backgroundColor = kCrimson().CGColor;
    badge.layer.cornerRadius = 6.5;
    badge.translatesAutoresizingMaskIntoConstraints = NO;
    [sidebar addSubview:badge];

    NSTextField* badgeLbl = [NSTextField labelWithString:@"RD"];
    badgeLbl.font = [NSFont monospacedSystemFontOfSize:11 weight:NSFontWeightHeavy];
    badgeLbl.textColor = [NSColor whiteColor];
    badgeLbl.alignment = NSTextAlignmentCenter;
    badgeLbl.translatesAutoresizingMaskIntoConstraints = NO;
    [badge addSubview:badgeLbl];

    NSTextField* brand = [NSTextField labelWithString:@"RaguDesk"];
    brand.font = [NSFont systemFontOfSize:16 weight:NSFontWeightBold];
    brand.textColor = kTextPrimary();
    brand.translatesAutoresizingMaskIntoConstraints = NO;
    [sidebar addSubview:brand];

    NSBox* verPill = [[NSBox alloc] init];
    verPill.boxType = NSBoxCustom;
    verPill.titlePosition = NSNoTitle;
    verPill.cornerRadius = 4.0;
    verPill.fillColor = kBgElevated();
    verPill.borderColor = kBorderHair();
    verPill.borderWidth = 1.0;
    verPill.contentViewMargins = NSZeroSize;
    verPill.translatesAutoresizingMaskIntoConstraints = NO;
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

    auto makeNavRow = ^NSView*(NSString* title, NSString* sym, NSInteger tagVal,
                               NSButton* __strong* outBtn, NSView* __strong* outInd) {
        NSView* row = [[NSView alloc] init];
        row.translatesAutoresizingMaskIntoConstraints = NO;

        NSView* ind = [[NSView alloc] init];
        ind.wantsLayer = YES;
        ind.layer.backgroundColor = kCrimson().CGColor;
        ind.layer.cornerRadius = 1.5;
        ind.translatesAutoresizingMaskIntoConstraints = NO;
        [row addSubview:ind];

        NSButton* b = [NSButton buttonWithTitle:title target:self action:@selector(navClicked:)];
        b.tag = tagVal;
        b.bordered = NO;
        b.wantsLayer = YES;
        b.layer.cornerRadius = 8.0;
        if (@available(macOS 11.0, *)) {
            b.image = [NSImage imageWithSystemSymbolName:sym accessibilityDescription:title];
            b.imagePosition = NSImageLeading;
        }
        b.alignment = NSTextAlignmentLeft;
        b.font = [NSFont systemFontOfSize:13 weight:NSFontWeightSemibold];
        b.translatesAutoresizingMaskIntoConstraints = NO;
        [row addSubview:b];

        [NSLayoutConstraint activateConstraints:@[
            [row.heightAnchor constraintEqualToConstant:34],
            [ind.leadingAnchor constraintEqualToAnchor:row.leadingAnchor],
            [ind.centerYAnchor constraintEqualToAnchor:row.centerYAnchor],
            [ind.widthAnchor constraintEqualToConstant:3],
            [ind.heightAnchor constraintEqualToConstant:18],
            [b.leadingAnchor constraintEqualToAnchor:ind.trailingAnchor constant:6],
            [b.trailingAnchor constraintEqualToAnchor:row.trailingAnchor],
            [b.topAnchor constraintEqualToAnchor:row.topAnchor],
            [b.bottomAnchor constraintEqualToAnchor:row.bottomAnchor]
        ]];

        if (outBtn) *outBtn = b;
        if (outInd) *outInd = ind;
        return row;
    };

    NSView* navRow0 = makeNavRow(@"Devices", @"desktopcomputer", 0, &_navDevices, &_navInd0);
    NSView* navRow1 = makeNavRow(@"Share This Mac", @"display", 1, &_navHost, &_navInd1);
    NSView* navRow2 = makeNavRow(@"Settings", @"slider.horizontal.3", 2, &_navSettings, &_navInd2);

    NSStackView* navStack = [NSStackView stackViewWithViews:@[navRow0, navRow1, navRow2]];
    navStack.orientation = NSUserInterfaceLayoutOrientationVertical;
    navStack.alignment = NSLayoutAttributeWidth;
    navStack.spacing = 6;
    navStack.translatesAutoresizingMaskIntoConstraints = NO;
    [sidebar addSubview:navStack];

    NSTextField* ver = [NSTextField labelWithString:@"ChaCha20 · VideoToolbox · Metal"];
    ver.font = [NSFont monospacedSystemFontOfSize:10 weight:NSFontWeightRegular];
    ver.textColor = kTextMuted();
    ver.lineBreakMode = NSLineBreakByTruncatingTail;
    ver.translatesAutoresizingMaskIntoConstraints = NO;
    [sidebar addSubview:ver];

    // Right Content Container
    NSView* container = [[NSView alloc] init];
    container.translatesAutoresizingMaskIntoConstraints = NO;
    [root addSubview:container];

    _pageDevices = [self buildDevicesPage];
    _pageHost = [self buildHostPage];
    _pageSettings = [self buildSettingsPage];
    for (NSView* p in @[_pageDevices, _pageHost, _pageSettings]) {
        p.translatesAutoresizingMaskIntoConstraints = NO;
        [container addSubview:p];
        [NSLayoutConstraint activateConstraints:@[
            [p.topAnchor constraintEqualToAnchor:container.topAnchor],
            [p.bottomAnchor constraintEqualToAnchor:container.bottomAnchor],
            [p.leadingAnchor constraintEqualToAnchor:container.leadingAnchor],
            [p.trailingAnchor constraintEqualToAnchor:container.trailingAnchor]
        ]];
    }

    [NSLayoutConstraint activateConstraints:@[
        [sidebar.topAnchor constraintEqualToAnchor:root.topAnchor],
        [sidebar.bottomAnchor constraintEqualToAnchor:root.bottomAnchor],
        [sidebar.leadingAnchor constraintEqualToAnchor:root.leadingAnchor],
        [sidebar.widthAnchor constraintEqualToConstant:210],

        [sideBorder.topAnchor constraintEqualToAnchor:sidebar.topAnchor],
        [sideBorder.bottomAnchor constraintEqualToAnchor:sidebar.bottomAnchor],
        [sideBorder.trailingAnchor constraintEqualToAnchor:sidebar.trailingAnchor],
        [sideBorder.widthAnchor constraintEqualToConstant:1],

        [badge.topAnchor constraintEqualToAnchor:sidebar.topAnchor constant:42],
        [badge.leadingAnchor constraintEqualToAnchor:sidebar.leadingAnchor constant:16],
        [badge.widthAnchor constraintEqualToConstant:26],
        [badge.heightAnchor constraintEqualToConstant:26],
        [badgeLbl.centerXAnchor constraintEqualToAnchor:badge.centerXAnchor],
        [badgeLbl.centerYAnchor constraintEqualToAnchor:badge.centerYAnchor],

        [brand.centerYAnchor constraintEqualToAnchor:badge.centerYAnchor],
        [brand.leadingAnchor constraintEqualToAnchor:badge.trailingAnchor constant:9],

        [verPill.centerYAnchor constraintEqualToAnchor:brand.centerYAnchor],
        [verPill.leadingAnchor constraintEqualToAnchor:brand.trailingAnchor constant:7],
        [verPill.widthAnchor constraintEqualToConstant:30],
        [verPill.heightAnchor constraintEqualToConstant:18],
        [verPillTxt.centerXAnchor constraintEqualToAnchor:verPill.contentView.centerXAnchor],
        [verPillTxt.centerYAnchor constraintEqualToAnchor:verPill.contentView.centerYAnchor],

        [tag.topAnchor constraintEqualToAnchor:badge.bottomAnchor constant:6],
        [tag.leadingAnchor constraintEqualToAnchor:sidebar.leadingAnchor constant:16],

        [navStack.topAnchor constraintEqualToAnchor:tag.bottomAnchor constant:22],
        [navStack.leadingAnchor constraintEqualToAnchor:sidebar.leadingAnchor constant:12],
        [navStack.trailingAnchor constraintEqualToAnchor:sidebar.trailingAnchor constant:-12],

        [ver.bottomAnchor constraintEqualToAnchor:sidebar.bottomAnchor constant:-16],
        [ver.leadingAnchor constraintEqualToAnchor:sidebar.leadingAnchor constant:16],
        [ver.trailingAnchor constraintLessThanOrEqualToAnchor:sidebar.trailingAnchor constant:-12],

        [container.topAnchor constraintEqualToAnchor:root.topAnchor],
        [container.bottomAnchor constraintEqualToAnchor:root.bottomAnchor],
        [container.leadingAnchor constraintEqualToAnchor:sidebar.trailingAnchor],
        [container.trailingAnchor constraintEqualToAnchor:root.trailingAnchor]
    ]];

    [self selectPage:0];
    [_mainWindow center];
    [_mainWindow makeKeyAndOrderFront:nil];
}

- (NSBox*)makeCardBox:(NSString*)title {
    NSBox* box = [[NSBox alloc] init];
    box.title = title ?: @"";
    box.titlePosition = title ? NSAtTop : NSNoTitle;
    box.boxType = NSBoxCustom;
    box.cornerRadius = 10.0;
    box.fillColor = kBgSurface();
    box.borderColor = kBorderHair();
    box.borderWidth = 1.0;
    box.translatesAutoresizingMaskIntoConstraints = NO;
    return box;
}

- (NSView*)buildDevicesPage {
    NSView* page = [[NSView alloc] init];

    NSTextField* hdr = [NSTextField labelWithString:@"Remote Devices"];
    hdr.font = [NSFont systemFontOfSize:22 weight:NSFontWeightBold];
    hdr.textColor = [NSColor whiteColor];
    hdr.translatesAutoresizingMaskIntoConstraints = NO;
    [page addSubview:hdr];

    // Quick Connect Card
    NSBox* qc = [self makeCardBox:nil];
    [page addSubview:qc];
    NSView* qcv = qc.contentView;

    _ipField = [[NSTextField alloc] init];
    _ipField.placeholderString = @"Host IP (e.g. 192.168.1.x)";
    _ipField.font = [NSFont monospacedSystemFontOfSize:13 weight:NSFontWeightMedium];
    _ipField.translatesAutoresizingMaskIntoConstraints = NO;

    _portField = [[NSTextField alloc] init];
    _portField.stringValue = @"47989";
    _portField.font = [NSFont monospacedSystemFontOfSize:13 weight:NSFontWeightMedium];
    _portField.translatesAutoresizingMaskIntoConstraints = NO;

    _pinField = [[NSTextField alloc] init];
    _pinField.placeholderString = @"6-digit PIN";
    _pinField.font = [NSFont monospacedSystemFontOfSize:13 weight:NSFontWeightBold];
    _pinField.translatesAutoresizingMaskIntoConstraints = NO;

    _connectBtn = [NSButton buttonWithTitle:@"Connect Desktop" target:self action:@selector(connectClicked:)];
    _connectBtn.bezelStyle = NSBezelStyleRounded;
    _connectBtn.keyEquivalent = @"\r";
    if (@available(macOS 10.14, *)) {
        _connectBtn.bezelColor = kCrimson();
    }
    _connectBtn.translatesAutoresizingMaskIntoConstraints = NO;

    _filesBtn = [NSButton buttonWithTitle:@"Files" target:self action:@selector(openStandaloneFiles:)];
    _filesBtn.bezelStyle = NSBezelStyleRounded;
    if (@available(macOS 11.0, *)) {
        _filesBtn.image = [NSImage imageWithSystemSymbolName:@"folder.fill" accessibilityDescription:@"Files"];
        _filesBtn.imagePosition = NSImageLeading;
    }
    _filesBtn.translatesAutoresizingMaskIntoConstraints = NO;

    _spinner = [[NSProgressIndicator alloc] init];
    _spinner.style = NSProgressIndicatorStyleSpinning;
    _spinner.controlSize = NSControlSizeSmall;
    _spinner.displayedWhenStopped = NO;
    _spinner.translatesAutoresizingMaskIntoConstraints = NO;

    _statusLabel = [NSTextField labelWithString:@"Select a discovered LAN computer below or enter IP + PIN."];
    _statusLabel.font = [NSFont systemFontOfSize:12];
    _statusLabel.textColor = [NSColor secondaryLabelColor];
    _statusLabel.translatesAutoresizingMaskIntoConstraints = NO;

    [qcv addSubview:_ipField];
    [qcv addSubview:_portField];
    [qcv addSubview:_pinField];
    [qcv addSubview:_connectBtn];
    [qcv addSubview:_filesBtn];
    [qcv addSubview:_spinner];
    [qcv addSubview:_statusLabel];

    [NSLayoutConstraint activateConstraints:@[
        [_ipField.topAnchor constraintEqualToAnchor:qcv.topAnchor constant:16],
        [_ipField.leadingAnchor constraintEqualToAnchor:qcv.leadingAnchor constant:16],
        [_ipField.heightAnchor constraintEqualToConstant:28],

        [_portField.topAnchor constraintEqualToAnchor:qcv.topAnchor constant:16],
        [_portField.leadingAnchor constraintEqualToAnchor:_ipField.trailingAnchor constant:8],
        [_portField.widthAnchor constraintEqualToConstant:74],
        [_portField.heightAnchor constraintEqualToConstant:28],

        [_pinField.topAnchor constraintEqualToAnchor:qcv.topAnchor constant:16],
        [_pinField.leadingAnchor constraintEqualToAnchor:_portField.trailingAnchor constant:8],
        [_pinField.widthAnchor constraintEqualToConstant:110],
        [_pinField.heightAnchor constraintEqualToConstant:28],

        [_connectBtn.topAnchor constraintEqualToAnchor:qcv.topAnchor constant:14],
        [_connectBtn.leadingAnchor constraintEqualToAnchor:_pinField.trailingAnchor constant:10],
        [_connectBtn.widthAnchor constraintEqualToConstant:136],
        [_connectBtn.heightAnchor constraintEqualToConstant:32],

        [_filesBtn.topAnchor constraintEqualToAnchor:qcv.topAnchor constant:14],
        [_filesBtn.leadingAnchor constraintEqualToAnchor:_connectBtn.trailingAnchor constant:6],
        [_filesBtn.trailingAnchor constraintEqualToAnchor:qcv.trailingAnchor constant:-16],
        [_filesBtn.widthAnchor constraintEqualToConstant:76],
        [_filesBtn.heightAnchor constraintEqualToConstant:32],

        [_spinner.topAnchor constraintEqualToAnchor:_ipField.bottomAnchor constant:12],
        [_spinner.leadingAnchor constraintEqualToAnchor:qcv.leadingAnchor constant:16],

        [_statusLabel.centerYAnchor constraintEqualToAnchor:_spinner.centerYAnchor],
        [_statusLabel.leadingAnchor constraintEqualToAnchor:_spinner.trailingAnchor constant:8],
        [_statusLabel.trailingAnchor constraintEqualToAnchor:qcv.trailingAnchor constant:-16],
        [_statusLabel.bottomAnchor constraintEqualToAnchor:qcv.bottomAnchor constant:-14]
    ]];

    // LAN Devices Header + Scan button
    NSTextField* lanHdr = [NSTextField labelWithString:@"Saved & LAN Devices"];
    lanHdr.font = [NSFont systemFontOfSize:14 weight:NSFontWeightBold];
    lanHdr.textColor = [NSColor whiteColor];
    lanHdr.translatesAutoresizingMaskIntoConstraints = NO;
    [page addSubview:lanHdr];

    NSButton* scanBtn = [NSButton buttonWithTitle:@"Scan LAN" target:self action:@selector(scanClicked:)];
    scanBtn.bezelStyle = NSBezelStyleRounded;
    scanBtn.translatesAutoresizingMaskIntoConstraints = NO;
    [page addSubview:scanBtn];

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

        [qc.topAnchor constraintEqualToAnchor:hdr.bottomAnchor constant:14],
        [qc.leadingAnchor constraintEqualToAnchor:page.leadingAnchor constant:24],
        [qc.trailingAnchor constraintEqualToAnchor:page.trailingAnchor constant:-24],

        [lanHdr.topAnchor constraintEqualToAnchor:qc.bottomAnchor constant:20],
        [lanHdr.leadingAnchor constraintEqualToAnchor:page.leadingAnchor constant:24],

        [scanBtn.centerYAnchor constraintEqualToAnchor:lanHdr.centerYAnchor],
        [scanBtn.trailingAnchor constraintEqualToAnchor:page.trailingAnchor constant:-24],

        [scroll.topAnchor constraintEqualToAnchor:lanHdr.bottomAnchor constant:10],
        [scroll.leadingAnchor constraintEqualToAnchor:page.leadingAnchor constant:24],
        [scroll.trailingAnchor constraintEqualToAnchor:page.trailingAnchor constant:-24],
        [scroll.bottomAnchor constraintEqualToAnchor:page.bottomAnchor constant:-20],

        [docView.widthAnchor constraintEqualToAnchor:scroll.contentView.widthAnchor],
        [_savedDevicesStack.topAnchor constraintEqualToAnchor:docView.topAnchor],
        [_savedDevicesStack.leadingAnchor constraintEqualToAnchor:docView.leadingAnchor],
        [_savedDevicesStack.trailingAnchor constraintEqualToAnchor:docView.trailingAnchor],

        [_deviceCardsStack.topAnchor constraintEqualToAnchor:_savedDevicesStack.bottomAnchor constant:12],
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
        NSTextField* regHdr = [NSTextField labelWithString:@"REGISTERED DEVICES · 1-CLICK"];
        regHdr.font = [NSFont systemFontOfSize:10 weight:NSFontWeightBold];
        regHdr.textColor = kTextMuted();
        [_savedDevicesStack addArrangedSubview:regHdr];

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

            NSBox* card = [self makeCardBox:nil];
            NSView* cv = card.contentView;

            NSTextField* dot = [NSTextField labelWithString:@"●"];
            dot.textColor = online ? kEmerald() : kTextMuted();
            dot.font = [NSFont systemFontOfSize:11];
            dot.translatesAutoresizingMaskIntoConstraints = NO;

            NSTextField* name = [NSTextField labelWithString:[NSString stringWithFormat:@"%@  (%@)",
                                                              safeNSString(d.hostname), safeNSString(d.os_name)]];
            name.font = [NSFont systemFontOfSize:14 weight:NSFontWeightBold];
            name.textColor = kTextPrimary();
            name.lineBreakMode = NSLineBreakByTruncatingTail;
            name.translatesAutoresizingMaskIntoConstraints = NO;

            NSTextField* meta = [NSTextField labelWithString:[NSString stringWithFormat:@"%@:%u  ·  Paired (No PIN)%s",
                                                              safeNSString(d.ip), d.port,
                                                              online ? "  ·  Online" : ""]];
            meta.font = [NSFont monospacedSystemFontOfSize:11 weight:NSFontWeightRegular];
            meta.textColor = kTextSec();
            meta.lineBreakMode = NSLineBreakByTruncatingTail;
            meta.translatesAutoresizingMaskIntoConstraints = NO;

            NSButton* connBtn = [NSButton buttonWithTitle:@"Connect" target:self action:@selector(savedConnectClicked:)];
            connBtn.tag = static_cast<NSInteger>(i);
            connBtn.bezelStyle = NSBezelStyleRounded;
            if (@available(macOS 10.14, *)) connBtn.bezelColor = kCrimson();
            connBtn.translatesAutoresizingMaskIntoConstraints = NO;

            NSButton* filesBtn = [NSButton buttonWithTitle:@"Files" target:self action:@selector(savedFilesClicked:)];
            filesBtn.tag = static_cast<NSInteger>(i);
            filesBtn.bezelStyle = NSBezelStyleRounded;
            filesBtn.translatesAutoresizingMaskIntoConstraints = NO;

            NSButton* unpairBtn = [NSButton buttonWithTitle:@"×" target:self action:@selector(savedUnpairClicked:)];
            unpairBtn.tag = static_cast<NSInteger>(i);
            unpairBtn.bezelStyle = NSBezelStyleRounded;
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
                [dot.topAnchor constraintEqualToAnchor:cv.topAnchor constant:16],

                [name.leadingAnchor constraintEqualToAnchor:dot.trailingAnchor constant:8],
                [name.trailingAnchor constraintLessThanOrEqualToAnchor:connBtn.leadingAnchor constant:-8],
                [name.centerYAnchor constraintEqualToAnchor:dot.centerYAnchor],

                [meta.topAnchor constraintEqualToAnchor:name.bottomAnchor constant:4],
                [meta.leadingAnchor constraintEqualToAnchor:name.leadingAnchor],
                [meta.trailingAnchor constraintLessThanOrEqualToAnchor:connBtn.leadingAnchor constant:-8],
                [meta.bottomAnchor constraintEqualToAnchor:cv.bottomAnchor constant:-14],

                [unpairBtn.centerYAnchor constraintEqualToAnchor:cv.centerYAnchor],
                [unpairBtn.trailingAnchor constraintEqualToAnchor:cv.trailingAnchor constant:-14],
                [unpairBtn.widthAnchor constraintEqualToConstant:32],

                [filesBtn.centerYAnchor constraintEqualToAnchor:cv.centerYAnchor],
                [filesBtn.trailingAnchor constraintEqualToAnchor:unpairBtn.leadingAnchor constant:-6],
                [filesBtn.widthAnchor constraintEqualToConstant:66],

                [connBtn.centerYAnchor constraintEqualToAnchor:cv.centerYAnchor],
                [connBtn.trailingAnchor constraintEqualToAnchor:filesBtn.leadingAnchor constant:-6],
                [connBtn.widthAnchor constraintEqualToConstant:88]
            ]];
            [_savedDevicesStack addArrangedSubview:card];
        }
    }

    // 2. Discovered LAN Hosts
    NSTextField* discHdr = [NSTextField labelWithString:@"DISCOVERED ON LOCAL NETWORK"];
    discHdr.font = [NSFont systemFontOfSize:10 weight:NSFontWeightBold];
    discHdr.textColor = kTextMuted();
    [_deviceCardsStack addArrangedSubview:discHdr];

    if (copy.empty()) {
        NSTextField* empty = [NSTextField labelWithString:@"Scanning LAN for RaguDesk hosts (UDP 47988)... Make sure RaguDesk Host is running."];
        empty.textColor = [NSColor secondaryLabelColor];
        empty.font = [NSFont systemFontOfSize:12];
        [_deviceCardsStack addArrangedSubview:empty];
        return;
    }

    for (size_t i = 0; i < copy.size(); ++i) {
        const auto& h = copy[i];
        novadesk::SavedDevice pairedDev;
        bool isPaired = novadesk::find_saved_device(h.host_id.empty() ? h.ip : h.host_id, pairedDev) ||
                        novadesk::find_saved_device(h.ip, pairedDev);

        NSBox* card = [self makeCardBox:nil];
        NSView* cv = card.contentView;

        NSTextField* dot = [NSTextField labelWithString:@"●"];
        dot.textColor = [NSColor systemGreenColor];
        dot.font = [NSFont systemFontOfSize:12];
        dot.translatesAutoresizingMaskIntoConstraints = NO;

        NSTextField* name = [NSTextField labelWithString:[NSString stringWithFormat:@"%@  (%@)",
                                                          safeNSString(h.hostname), safeNSString(h.os_name)]];
        name.font = [NSFont systemFontOfSize:14 weight:NSFontWeightBold];
        name.textColor = [NSColor whiteColor];
        name.lineBreakMode = NSLineBreakByTruncatingTail;
        name.translatesAutoresizingMaskIntoConstraints = NO;

        NSTextField* meta = [NSTextField labelWithString:[NSString stringWithFormat:@"%@:%u  •  %ux%u  •  %@%s",
                                                          safeNSString(h.ip), h.tcp_port, h.width, h.height,
                                                          safeNSString(h.encoder),
                                                          isPaired ? "  •  Paired ✓" : ""]];
        meta.font = [NSFont monospacedSystemFontOfSize:11 weight:NSFontWeightRegular];
        meta.textColor = [NSColor secondaryLabelColor];
        meta.lineBreakMode = NSLineBreakByTruncatingTail;
        meta.translatesAutoresizingMaskIntoConstraints = NO;

        NSButton* useBtn = [NSButton buttonWithTitle:(isPaired ? @"Connect" : @"Select")
                                              target:self
                                              action:@selector(deviceCardClicked:)];
        useBtn.tag = static_cast<NSInteger>(i);
        useBtn.bezelStyle = NSBezelStyleRounded;
        if (isPaired) {
            if (@available(macOS 10.14, *)) useBtn.bezelColor = kCrimson();
        }
        useBtn.translatesAutoresizingMaskIntoConstraints = NO;

        [cv addSubview:dot];
        [cv addSubview:name];
        [cv addSubview:meta];
        [cv addSubview:useBtn];

        [NSLayoutConstraint activateConstraints:@[
            [dot.leadingAnchor constraintEqualToAnchor:cv.leadingAnchor constant:16],
            [dot.topAnchor constraintEqualToAnchor:cv.topAnchor constant:16],

            [name.leadingAnchor constraintEqualToAnchor:dot.trailingAnchor constant:8],
            [name.trailingAnchor constraintLessThanOrEqualToAnchor:useBtn.leadingAnchor constant:-8],
            [name.centerYAnchor constraintEqualToAnchor:dot.centerYAnchor],

            [meta.topAnchor constraintEqualToAnchor:name.bottomAnchor constant:4],
            [meta.leadingAnchor constraintEqualToAnchor:name.leadingAnchor],
            [meta.trailingAnchor constraintLessThanOrEqualToAnchor:useBtn.leadingAnchor constant:-8],
            [meta.bottomAnchor constraintEqualToAnchor:cv.bottomAnchor constant:-14],

            [useBtn.centerYAnchor constraintEqualToAnchor:cv.centerYAnchor],
            [useBtn.trailingAnchor constraintEqualToAnchor:cv.trailingAnchor constant:-16],
            [useBtn.widthAnchor constraintEqualToConstant:90]
        ]];
        [_deviceCardsStack addArrangedSubview:card];
    }
}

- (NSView*)buildHostPage {
    NSView* page = [[NSView alloc] init];

    NSTextField* hdr = [NSTextField labelWithString:@"Share This Mac"];
    hdr.font = [NSFont systemFontOfSize:22 weight:NSFontWeightBold];
    hdr.textColor = [NSColor whiteColor];
    hdr.translatesAutoresizingMaskIntoConstraints = NO;
    [page addSubview:hdr];

    NSBox* box = [self makeCardBox:@"ScreenCaptureKit + VideoToolbox Hardware Host"];
    [page addSubview:box];
    NSView* cv = box.contentView;

    auto ips = novadesk::get_local_lan_ips();
    NSString* ipStr = [NSString stringWithFormat:@"LAN IP: %s   •   Port: 47989",
                       ips.empty() ? "127.0.0.1" : ips[0].c_str()];
    NSTextField* macIp = [NSTextField labelWithString:ipStr];
    macIp.font = [NSFont monospacedSystemFontOfSize:13 weight:NSFontWeightMedium];
    macIp.translatesAutoresizingMaskIntoConstraints = NO;

    NSString* initPin = [NSString stringWithUTF8String:novadesk::load_or_create_host_pin().c_str()];
    _hostPinLabel = [NSTextField labelWithString:initPin];
    _hostPinLabel.font = [NSFont monospacedDigitSystemFontOfSize:30 weight:NSFontWeightBold];
    _hostPinLabel.textColor = kTextPrimary();
    _hostPinLabel.translatesAutoresizingMaskIntoConstraints = NO;

    _hostNewPinBtn = [NSButton buttonWithTitle:@"New PIN" target:self action:@selector(regenerateHostPin:)];
    _hostNewPinBtn.bezelStyle = NSBezelStyleRounded;
    _hostNewPinBtn.translatesAutoresizingMaskIntoConstraints = NO;

    _hostToggleBtn = [NSButton buttonWithTitle:@"Start Mac Host" target:self action:@selector(toggleHostClicked:)];
    _hostToggleBtn.bezelStyle = NSBezelStyleRounded;
    if (@available(macOS 10.14, *)) {
        _hostToggleBtn.bezelColor = kCrimson();
    }
    _hostToggleBtn.translatesAutoresizingMaskIntoConstraints = NO;

    _hostStatusLabel = [NSTextField labelWithString:@"Host Offline. Start to allow remote desktop & file access to this MacBook."];
    _hostStatusLabel.textColor = [NSColor secondaryLabelColor];
    _hostStatusLabel.lineBreakMode = NSLineBreakByWordWrapping;
    _hostStatusLabel.maximumNumberOfLines = 3;
    _hostStatusLabel.translatesAutoresizingMaskIntoConstraints = NO;

    _hostRevokeBtn = [NSButton buttonWithTitle:@"Revoke Paired Devices" target:self action:@selector(revokeHostPaired:)];
    _hostRevokeBtn.bezelStyle = NSBezelStyleRounded;
    _hostRevokeBtn.translatesAutoresizingMaskIntoConstraints = NO;

    [cv addSubview:macIp];
    [cv addSubview:_hostPinLabel];
    [cv addSubview:_hostNewPinBtn];
    [cv addSubview:_hostToggleBtn];
    [cv addSubview:_hostStatusLabel];
    [cv addSubview:_hostRevokeBtn];

    [NSLayoutConstraint activateConstraints:@[
        [hdr.topAnchor constraintEqualToAnchor:page.topAnchor constant:26],
        [hdr.leadingAnchor constraintEqualToAnchor:page.leadingAnchor constant:24],

        [box.topAnchor constraintEqualToAnchor:hdr.bottomAnchor constant:16],
        [box.leadingAnchor constraintEqualToAnchor:page.leadingAnchor constant:24],
        [box.trailingAnchor constraintEqualToAnchor:page.trailingAnchor constant:-24],

        [macIp.topAnchor constraintEqualToAnchor:cv.topAnchor constant:18],
        [macIp.leadingAnchor constraintEqualToAnchor:cv.leadingAnchor constant:18],

        [_hostPinLabel.topAnchor constraintEqualToAnchor:macIp.bottomAnchor constant:14],
        [_hostPinLabel.leadingAnchor constraintEqualToAnchor:cv.leadingAnchor constant:18],

        [_hostToggleBtn.centerYAnchor constraintEqualToAnchor:_hostPinLabel.centerYAnchor],
        [_hostToggleBtn.trailingAnchor constraintEqualToAnchor:cv.trailingAnchor constant:-18],
        [_hostToggleBtn.widthAnchor constraintEqualToConstant:150],
        [_hostToggleBtn.heightAnchor constraintEqualToConstant:34],

        [_hostNewPinBtn.centerYAnchor constraintEqualToAnchor:_hostPinLabel.centerYAnchor],
        [_hostNewPinBtn.trailingAnchor constraintEqualToAnchor:_hostToggleBtn.leadingAnchor constant:-10],
        [_hostNewPinBtn.widthAnchor constraintEqualToConstant:92],
        [_hostNewPinBtn.heightAnchor constraintEqualToConstant:34],

        [_hostStatusLabel.topAnchor constraintEqualToAnchor:_hostPinLabel.bottomAnchor constant:14],
        [_hostStatusLabel.leadingAnchor constraintEqualToAnchor:cv.leadingAnchor constant:18],
        [_hostStatusLabel.trailingAnchor constraintEqualToAnchor:cv.trailingAnchor constant:-18],

        [_hostRevokeBtn.topAnchor constraintEqualToAnchor:_hostStatusLabel.bottomAnchor constant:12],
        [_hostRevokeBtn.leadingAnchor constraintEqualToAnchor:cv.leadingAnchor constant:18],
        [_hostRevokeBtn.bottomAnchor constraintEqualToAnchor:cv.bottomAnchor constant:-16]
    ]];
    return page;
}

- (NSView*)buildSettingsPage {
    NSView* page = [[NSView alloc] init];

    NSTextField* hdr = [NSTextField labelWithString:@"Default Stream Preferences"];
    hdr.font = [NSFont systemFontOfSize:22 weight:NSFontWeightBold];
    hdr.textColor = [NSColor whiteColor];
    hdr.translatesAutoresizingMaskIntoConstraints = NO;
    [page addSubview:hdr];

    NSBox* box = [self makeCardBox:@"Video, Audio & Input"];
    [page addSubview:box];
    NSView* cv = box.contentView;

    _codecPopup = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(0, 0, 220, 26) pullsDown:NO];
    [_codecPopup addItemsWithTitles:@[@"H.264 Hardware", @"HEVC (H.265) Hardware"]];
    _codecPopup.target = self;
    _codecPopup.action = @selector(streamPrefChanged:);

    _fpsPopup = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(0, 0, 220, 26) pullsDown:NO];
    [_fpsPopup addItemsWithTitles:@[@"30 FPS", @"60 FPS", @"75 FPS", @"120 FPS"]];
    [_fpsPopup selectItemAtIndex:1];
    _fpsPopup.target = self;
    _fpsPopup.action = @selector(streamPrefChanged:);

    _bitrateLabel = [NSTextField labelWithString:@"Default Bitrate: 15 Mbps"];
    _bitrateSlider = [NSSlider sliderWithValue:15 minValue:5 maxValue:60 target:self action:@selector(bitrateChanged:)];

    _audioCheck = [NSButton checkboxWithTitle:@"Stream System Audio (48 kHz Stereo)"
                                       target:self
                                       action:@selector(streamPrefChanged:)];
    _audioCheck.state = NSControlStateValueOn;

    _cmdCtrlCheck = [NSButton checkboxWithTitle:@"Map macOS Cmd -> Linux Ctrl (Cmd+C/V/W)"
                                         target:self
                                         action:@selector(streamPrefChanged:)];
    _cmdCtrlCheck.state = NSControlStateValueOn;

    _matchResCheck = [NSButton checkboxWithTitle:@"Match Linux display resolution to MacBook on connect"
                                          target:self
                                          action:@selector(streamPrefChanged:)];
    _matchResCheck.state = NSControlStateValueOn;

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

    _customWField = [[NSTextField alloc] initWithFrame:NSMakeRect(0, 0, 74, 24)];
    _customWField.stringValue = @"1920";
    _customWField.target = self;
    _customWField.action = @selector(streamPrefChanged:);
    [_customWField.widthAnchor constraintEqualToConstant:74].active = YES;

    _customHField = [[NSTextField alloc] initWithFrame:NSMakeRect(0, 0, 74, 24)];
    _customHField.stringValue = @"1200";
    _customHField.target = self;
    _customHField.action = @selector(streamPrefChanged:);
    [_customHField.widthAnchor constraintEqualToConstant:74].active = YES;

    NSTextField* customLbl = [NSTextField labelWithString:@"Custom Size"];
    [customLbl.widthAnchor constraintEqualToConstant:160].active = YES;
    NSTextField* xLbl = [NSTextField labelWithString:@"×"];
    NSTextField* hintLbl = [NSTextField labelWithString:@"(640–4096 × 480–2160)"];
    hintLbl.font = [NSFont systemFontOfSize:11];
    hintLbl.textColor = [NSColor secondaryLabelColor];
    NSStackView* customRowStack = [NSStackView stackViewWithViews:@[customLbl, _customWField, xLbl, _customHField, hintLbl]];
    customRowStack.spacing = 8;
    _customResRow = customRowStack;
    _customResRow.hidden = YES;

    _vdispModePopup = [[NSPopUpButton alloc] initWithFrame:NSMakeRect(0, 0, 240, 26) pullsDown:NO];
    [_vdispModePopup addItemsWithTitles:@[
        @"Virtual Monitor (Solo — Recommended)",
        @"Virtual Monitor (Extend — Keep Physical)",
        @"Physical Monitor Only"
    ]];
    _vdispModePopup.target = self;
    _vdispModePopup.action = @selector(streamPrefChanged:);

    NSStackView* stack = [[NSStackView alloc] init];
    stack.orientation = NSUserInterfaceLayoutOrientationVertical;
    stack.alignment = NSLayoutAttributeLeading;
    stack.spacing = 14;
    stack.translatesAutoresizingMaskIntoConstraints = NO;
    [cv addSubview:stack];

    auto addPair = ^(NSString* l, NSView* v) {
        NSTextField* tf = [NSTextField labelWithString:l];
        [tf.widthAnchor constraintEqualToConstant:160].active = YES;
        [v.widthAnchor constraintEqualToConstant:240].active = YES;
        NSStackView* r = [NSStackView stackViewWithViews:@[tf, v]];
        r.spacing = 12;
        [stack addArrangedSubview:r];
    };
    addPair(@"Video Codec", _codecPopup);
    addPair(@"Target Refresh Rate", _fpsPopup);

    [_bitrateSlider.widthAnchor constraintEqualToConstant:240].active = YES;
    [_bitrateLabel.widthAnchor constraintEqualToConstant:160].active = YES;
    [stack addArrangedSubview:[NSStackView stackViewWithViews:@[_bitrateLabel, _bitrateSlider]]];
    addPair(@"Linux Virtual Display", _vdispModePopup);
    addPair(@"Resolution Mode", _resScalePopup);
    [stack addArrangedSubview:_customResRow];
    [stack addArrangedSubview:_matchResCheck];
    [stack addArrangedSubview:_audioCheck];
    [stack addArrangedSubview:_cmdCtrlCheck];

    [NSLayoutConstraint activateConstraints:@[
        [hdr.topAnchor constraintEqualToAnchor:page.topAnchor constant:26],
        [hdr.leadingAnchor constraintEqualToAnchor:page.leadingAnchor constant:24],

        [box.topAnchor constraintEqualToAnchor:hdr.bottomAnchor constant:16],
        [box.leadingAnchor constraintEqualToAnchor:page.leadingAnchor constant:24],
        [box.trailingAnchor constraintEqualToAnchor:page.trailingAnchor constant:-24],

        [stack.topAnchor constraintEqualToAnchor:cv.topAnchor constant:20],
        [stack.leadingAnchor constraintEqualToAnchor:cv.leadingAnchor constant:20],
        [stack.trailingAnchor constraintEqualToAnchor:cv.trailingAnchor constant:-20],
        [stack.bottomAnchor constraintEqualToAnchor:cv.bottomAnchor constant:-20]
    ]];
    return page;
}

- (void)selectPage:(NSInteger)idx {
    _pageDevices.hidden = (idx != 0);
    _pageHost.hidden = (idx != 1);
    _pageSettings.hidden = (idx != 2);
    NSArray<NSView*>* inds = @[_navInd0, _navInd1, _navInd2];
    NSArray<NSButton*>* btns = @[_navDevices, _navHost, _navSettings];
    NSMutableParagraphStyle* ps = [[NSMutableParagraphStyle alloc] init];
    ps.alignment = NSTextAlignmentLeft;
    for (NSInteger i = 0; i < 3; ++i) {
        BOOL active = (i == idx);
        inds[i].hidden = !active;
        btns[i].layer.backgroundColor = active ? kBgElevated().CGColor : [NSColor clearColor].CGColor;
        NSColor* tint = active ? kTextPrimary() : kTextSec();
        if (@available(macOS 10.14, *)) {
            btns[i].contentTintColor = tint;
        }
        btns[i].attributedTitle = [[NSAttributedString alloc]
            initWithString:(btns[i].title ?: @"")
                attributes:@{
                    NSFontAttributeName: btns[i].font ?: [NSFont systemFontOfSize:13 weight:NSFontWeightSemibold],
                    NSForegroundColorAttributeName: tint,
                    NSParagraphStyleAttributeName: ps
                }];
    }
}

- (void)navClicked:(NSButton*)sender {
    [_mainWindow makeFirstResponder:nil];
    [self selectPage:sender.tag];
}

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

- (void)regenerateHostPin:(id)sender {
    (void)sender;
    std::string newPin = novadesk::generate_random_pin();
    novadesk::save_host_pin(newPin);
    _hostPinLabel.stringValue = safeNSString(newPin);
    if (_hostEngine && _hostEngine->is_running()) {
        _hostEngine->set_pin(newPin);
    }
}

- (void)revokeHostPaired:(id)sender {
    (void)sender;
    if (_hostEngine) _hostEngine->revoke_trusted_clients();
    else novadesk::clear_trusted_clients();
    if (!_hostEngine || !_hostEngine->is_running()) {
        _hostStatusLabel.stringValue = @"All paired devices revoked. Host Offline.";
    } else {
        [self updateHostStatusTimer];
    }
}

- (void)updateHostStatusTimer {
    if (!_hostEngine || !_hostEngine->is_running()) return;
    auto st = _hostEngine->stats();
    if (st.client_connected) {
        _hostStatusLabel.stringValue = [NSString stringWithFormat:
            @"Connected: %@  •  %u FPS  •  %.1f Mbps  •  %@",
            safeNSString(st.client_addr), st.current_fps, st.bitrate_kbps / 1000.0,
            safeNSString(st.encoder_name)];
    } else {
        auto pairedCnt = _hostEngine->trusted_clients().size();
        NSString* permHint = @"";
        if (!CGPreflightScreenCaptureAccess()) {
            permHint = @" (Needs Screen Recording permission in System Settings)";
        } else if (!AXIsProcessTrusted()) {
            permHint = @" (Needs Accessibility permission for remote input)";
        }
        _hostStatusLabel.stringValue = [NSString stringWithFormat:
            @"Online (TCP 47989)  •  %zu paired device(s)%@", pairedCnt, permHint];
    }
}

- (void)toggleHostClicked:(id)sender {
    (void)sender;
    if (_hostEngine && _hostEngine->is_running()) {
        [_hostStatusTimer invalidate];
        _hostStatusTimer = nil;
        _hostEngine->stop();
        _hostEngine.reset();
        _hostToggleBtn.title = @"Start Mac Host";
        _hostStatusLabel.stringValue = @"Host Offline.";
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

    novadesk::HostOptions opts;
    opts.os_name = "macos";
    opts.pin = _hostPinLabel.stringValue.UTF8String;
    opts.enable_audio = false;
    opts.virtual_display_mode = 0;
    if (_hostEngine->start(opts)) {
        _hostToggleBtn.title = @"Stop Mac Host";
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
