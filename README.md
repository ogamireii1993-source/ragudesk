<div align="center">

<img src="docs/images/banner.png" alt="RaguDesk v1.2.1 — Ultra-Low-Latency Native Remote Desktop" width="100%" />

<br/><br/>

**English** · [Español](README.es.md)

<br/>

[![Release](https://img.shields.io/github/v/release/ogamireii1993-source/ragudesk?style=flat-square&color=EF4444&label=Release)](https://github.com/ogamireii1993-source/ragudesk/releases/latest)
[![macOS Universal DMG](https://img.shields.io/badge/macOS-Universal%20.dmg-22C55E?style=flat-square&logo=apple&logoColor=white)](https://github.com/ogamireii1993-source/ragudesk/releases/latest)
[![Linux x86_64](https://img.shields.io/badge/Linux-x86__64%20.tar.gz-22C55E?style=flat-square&logo=linux&logoColor=white)](https://github.com/ogamireii1993-source/ragudesk/releases/latest)
[![Windows Coming Soon](https://img.shields.io/badge/Windows-Coming%20Soon-F59E0B?style=flat-square&logo=windows&logoColor=white)](#roadmap)
[![Support on Ko-fi](https://img.shields.io/badge/Support-Ko--fi-EF4444?style=flat-square&logo=ko-fi&logoColor=white)](https://ko-fi.com/ragudesk)
[![License: MIT](https://img.shields.io/badge/License-MIT-1B202A?style=flat-square)](LICENSE)

**Native remote desktop written 100% from scratch in C++20 and Objective-C++ — zero Electron, zero WebView, zero CPU copies on GPU render — engineered to control Linux from macOS (and vice versa) at 60–120 FPS over LAN.**

[Download macOS `.dmg`](https://github.com/ogamireii1993-source/ragudesk/releases/latest) · [Download Linux `.tar.gz`](https://github.com/ogamireii1993-source/ragudesk/releases/latest) · [Support on Ko-fi](https://ko-fi.com/ragudesk) · [Architecture](#architecture)

</div>

---

## Downloads (Releases)

<img src="docs/images/platforms.png" alt="RaguDesk Platform Availability" width="100%" />

| Platform | Package | Status | Notes |
|---|---|---|---|
| **macOS 12+** (Apple Silicon & Intel) | `RaguDesk-1.2.1-macOS-universal.dmg` | **Available** | Drag `RaguDesk.app` to `Applications`. If macOS flags the ad-hoc local signature on first launch, run `xattr -cr /Applications/RaguDesk.app`. |
| **Linux** (`x86_64`) | `RaguDesk-1.2.1-linux-x86_64.tar.gz` | **Available** | Includes `ragudesk` (GTK4), `ragudesk-host` (CLI), `ragudesk-client` (SDL3), and `./install.sh`. |
| **Windows 10 / 11** (`x64`) | — | **Coming Soon** | In development for `v1.3`: DXGI Desktop Duplication, D3D11 NV12, NVENC / AMF / QSV, WASAPI loopback, and IDD virtual display driver. |

> Always grab the latest verified build from **[GitHub Releases](https://github.com/ogamireii1993-source/ragudesk/releases/latest)**.

---

## RaguOS Coral-Obsidian Interface

<div align="center">
<img src="docs/images/macos-ui.png" alt="RaguDesk macOS Cocoa & Metal 3-Pane UI" width="92%" />
<br/>
<sub><b>RaguDesk Client on macOS (Cocoa + Metal + VideoToolbox — 3-pane layout):</b> 1-click paired devices without re-entering PIN, automatic LAN discovery, integrated <i>File Transfers</i> drawer with encrypted Drag &amp; Drop, and zero-copy GPU NV12 rendering.</sub>
<br/><br/>
<img src="docs/images/macos-stream-ui.png" alt="RaguDesk Live Metal Stream HUD and Control Center" width="92%" />
<br/>
<sub><b>Live Session HUD &amp; Control Center (macOS → Linux):</b> Floating telemetry pill (<code>60 FPS · 2.3 ms · 1636×1024</code>), live bitrate/FPS/codec controls (<code>H.264 HW</code> / <code>HEVC HW</code>), dedicated <code>Virtual-1-1</code> display selector, audio/privacy toggles, and 1-click file transfer access.</sub>
<br/><br/>
<img src="docs/images/game-mode-overwatch.jpg" alt="RaguDesk Game Mode streaming Overwatch at 60 FPS and 2.9 ms from Linux Wayland to macOS" width="92%" />
<br/>
<sub><b>Game Mode in Action (<code>60 FPS · 2.9 ms · 1636×1024</code> — Overwatch via Steam Proton on Linux Wayland/PipeWire + VAAPI → macOS Metal):</b> Pre-warmed kernel USB keyboard &amp; mouse passthrough with automatic <code>WM_TAKE_FOCUS</code> handling and raw relative aim lock.</sub>
<br/><br/>
<img src="docs/images/linux-host-ui.png" alt="RaguDesk Linux Host GTK4 3-Pane UI" width="92%" />
<br/>
<sub><b>RaguDesk Host on Linux (GTK4 — 3-pane layout):</b> Coral-Obsidian sidebar navigation, individual PIN keycaps, live telemetry with sparklines (exact CVT-RBv2 virtual resolution, FPS, encode latency, bitrate), integrated <i>File Transfers</i> drawer, and clean minimize-to-background.</sub>
</div>

### Key Features

- **Real 60–120 FPS with ultra-low latency**: Direct **Metal** rendering from `CVPixelBuffer` NV12 (BT.709 GPU shader, **zero CPU copies**) on macOS and hardware **VAAPI** (`h264_vaapi` / `hevc_vaapi`) + **X11 MIT-SHM** or native **Wayland (PipeWire + xdg-desktop-portal)** on Linux.
- **Low-Latency Game Mode (`Ctrl+Opt+G` / `Ctrl+Alt+G`)**: Pre-warmed kernel USB keyboard &amp; relative gaming mouse passthrough, zero phantom `/dev/input/js0`, XWayland Wine/Proton `WM_TAKE_FOCUS` support, and Auto Game Lock when games hide the cursor.
- **Native Wayland & X11 Auto-Detection**:
  - Automatically detects Wayland (`XDG_SESSION_TYPE=wayland` / `WAYLAND_DISPLAY`, or force via `--backend auto|x11|wayland` / `RAGUDESK_BACKEND`).
  - Uses `xdg-desktop-portal` (**RemoteDesktop + ScreenCast**) with **PipeWire** low-latency frame capture (`BGRx`/`BGRA`/`RGBx`/`RGBA` + DMA-BUF) and persistent `restore_token` on **GNOME** and **KDE Plasma**, plus automatic `/dev/uinput` + `wl-clipboard` fallback on **Hyprland, Sway, and wlroots**.
  - Read-only `wl_output` enumeration keeps startup silent with zero portal popups until a remote client connects.
- **Dedicated Linux Virtual Monitor (Solo / Extend on X11)**:
  - Automatically provisions a virtual display (**VKMS** or **AMDGPU synthetic EDID** fallback).
  - Pure C++20 **VESA CVT-RBv2** modeline generator with exact even-pixel granularity (supports `1636×1024`, `1470×956`, `1512×982`, `2880×1800`, `3840×2160`, or any custom `W × H` without `cvt` 8px rounding or `--fb` mismatches).
  - Automatic compositor (**picom GLX**) and shell resync (`SIGUSR1`) on every display mode transition.
- **1-Click Persistent Pairing**: Initial 6-digit PIN authentication followed by per-device token exchange so trusted devices reconnect in one click without re-typing the PIN.
- **End-to-End Encryption (E2EE)**: Ephemeral **X25519** key exchange + HMAC PIN verification + authenticated **ChaCha20-Poly1305** across both TCP and UDP with replay protection.
- **Bidirectional File Manager**: Dual-pane local/remote browser, drag-and-drop upload from the main window or active stream, live MB/s progress, and automatic **SHA-256** verification.
- **Stereo Audio & Clipboard Sync**: Zero-algorithmic-delay 48 kHz **IMA-ADPCM** audio (10 ms packets), UTF-8 clipboard sync, and Privacy Mode (blanks physical host monitors).
- **Smart Background Keepalive**: Closing the Linux host window minimizes cleanly to the background without tearing down active remote sessions, with an explicit `Stop Server & Exit` confirmation guard.

---

## Architecture

<img src="docs/images/architecture.png" alt="RaguDesk Zero-Copy Pipeline Architecture" width="100%" />

```text
ragudesk/
├── core/                    # Portable C++20 engine (zero external dependencies)
│   ├── crypto.*             # X25519, ChaCha20-Poly1305, SHA-256, HMAC-SHA256
│   ├── session.*            # Handshake, encrypted TCP channel, file transfers + SHA-256
│   ├── video_transport.*    # UDP MTU<=1280 packetization, <3ms NACK & instant PLI
│   ├── audio_codec.*        # Stereo 48kHz IMA-ADPCM (zero algorithmic delay)
│   ├── trust_store.*        # Persistent PIN + trusted device tokens (with legacy migration)
│   ├── discovery.*          # LAN auto-discovery UDP beacon (port 47988)
│   └── host_engine.*        # Capture->Encode->UDP loop, remote input & file events
├── docs/
│   ├── images/              # Architecture diagrams, banners & UI/Game Mode screenshots
│   └── posts/               # Release notes & launch announcements (EN / ES)
├── platform/
│   ├── linux/               # X11 MIT-SHM, Wayland PipeWire/Portal + uinput, VAAPI, GTK4, SDL3
│   └── macos/               # Metal NV12 shader, VideoToolbox, AudioToolbox, Cocoa 3-pane UI
├── scripts/
│   ├── build_macos.sh       # Builds universal RaguDesk.app (--universal --dmg --install)
│   ├── package_linux.sh     # Packages dist/RaguDesk-<ver>-linux-x86_64.tar.gz
│   ├── setup_virtual_display.sh
│   ├── setup_wayland_uinput.sh
│   └── install_linux_service.sh
└── tests/                   # Crypto RFC vectors, transport NACK/CVT tests & VAAPI benchmark
```

---

## Quick Install

### macOS (`RaguDesk.app` from `.dmg`)
1. Download `RaguDesk-1.2.1-macOS-universal.dmg` from [GitHub Releases](https://github.com/ogamireii1993-source/ragudesk/releases/latest).
2. Open the `.dmg` and drag **RaguDesk** into `Applications`.
3. If macOS Gatekeeper warns about the ad-hoc local signature on first launch:
   ```bash
   xattr -cr /Applications/RaguDesk.app
   ```
4. Grant **Local Network** permission (and **Screen Recording / Accessibility** if using *Share This Mac*).

### Linux (`x86_64` from `.tar.gz`)
```bash
tar -xzf RaguDesk-1.2.1-linux-x86_64.tar.gz
cd RaguDesk-1.2.1-linux-x86_64
./install.sh
```
Runtime dependencies (Arch / RaguOS): `gtk4 sdl3 ffmpeg libpulse libpipewire wayland wl-clipboard libx11 libxext libxtst libxfixes libxrandr`.

To enable the dedicated **Linux Virtual Monitor (X11 VKMS Solo / Extend)** or **`/dev/uinput` injection on wlroots/Hyprland/Sway** without `sudo` prompts:
```bash
sudo bash scripts/setup_virtual_display.sh     # X11 VKMS
sudo bash scripts/setup_wayland_uinput.sh      # Wayland wlroots / Hyprland / Sway
```

---

## Build from Source

### Linux
```bash
make -j"$(nproc)" tests all
./build/ragudesk
```
- `./build/ragudesk` — 3-pane Host & Connect GUI (GTK4).
- `./build/ragudesk-host` — Headless CLI Host (`--pin`, `--fps`, `--bitrate`, `--codec`, `--res WxH`).
- `./build/ragudesk-client <host_ip>` — Native Linux Viewer (SDL3 + FFmpeg).
- `bash scripts/package_linux.sh` — Builds the distributable `.tar.gz` archive in `dist/`.

### macOS (requires Apple Xcode Command Line Tools only)
```bash
xcode-select --install
bash scripts/build_macos.sh --universal --dmg
# Or build & install directly to ~/Applications:
bash scripts/build_macos.sh --install && open ~/Applications/RaguDesk.app
```

---

## Keyboard Shortcuts

| Action | Linux (SDL3) | macOS (Metal) |
|---|---|---|
| Toggle Fullscreen | `F11` / `Ctrl+Alt+F` | `Ctrl+Opt+F` |
| Game Mode (FPS / 3D) | `Ctrl+Alt+G` | `Ctrl+Opt+G` (`Ctrl+Opt+Esc` to unlock) |
| Toggle HUD Pill | `Ctrl+Alt+H` | `Ctrl+Opt+H` |
| Mute / Unmute Audio | `Ctrl+Alt+M` | `Ctrl+Opt+M` |
| Switch Remote Monitor | `Ctrl+Alt+D` | HUD Display picker |
| Disconnect Session | `Ctrl+Alt+Q` | `Ctrl+Opt+Q` |
| Send Files | Drag & drop onto window | Drag & drop or **Files** drawer |

---

## Changelog & Bugs Fixed (v1.2.1)

- **Fixed Wayland PipeWire crash on client connect**: Passed a tracked `spa_hook` to `pw_stream_add_listener` (with safe `spa_hook_remove` teardown) instead of `nullptr`, eliminating the `SIGSEGV` inside `libpipewire-0.3` on connection.
- **Fixed Wayland resolution switching & `buffer constraint mismatch`**: Preserved real `wl_output` connector names (`HDMI-A-1`, etc.), declared explicit `SPA_PARAM_BUFFERS_size`/`stride`/`align` constraints so PipeWire reallocates `MemFd` buffers cleanly, added `wlr-randr --custom-mode` (`@60Hz`/`@50Hz`/`@30Hz`) + `--preferred` restore, and added automatic PipeWire/portal resync on resolution transitions.
- **Fixed Wayland 30–45 FPS oscillation**: Removed the blocking `24 ms` steady-state wait in `WaylandScreenCapture::capture_frame()`, advertised `SPA_FORMAT_VIDEO_maxFramerate = 120/1`, moved 32-bit `RGBx/BGRx -> BGRA` conversion outside mutexes with `O(1)` triple-buffer swaps, and replaced relative `sleep_for` pacing in `HostEngine` with drift-free `steady_clock::sleep_until`.
- **Fixed cursor hidden/trapped behind macOS HUD & Control Center**: Preferred `cursor_mode = 1` (`HIDDEN`) on Wayland portals so the client renders a responsive hardware cursor cleanly above overlays with zero double cursor, plus `NDMetalView` hit-testing so hovering `_orbPill` / `_controlPanel` always restores `[NSCursor arrowCursor]`.
- **Fixed X11 virtual monitor 8 px `cvt` rounding & `picom` viewport desync**: Pure C++20 VESA **CVT-RBv2** exact even-pixel modelines plus `SIGUSR1` compositor resync.
- **Fixed keyboard focus inside Steam Proton/Wine games on Wayland (`labwc` / `wlroots`)**: Detected XWayland Wine/Proton windows advertising `WM_TAKE_FOCUS` with `WM_HINTS.input=False` (such as Overwatch) and promoted `WM_HINTS.input=True` (plus safe click-focus fallback), letting the compositor route keyboard events directly without altering Wine prefixes.
- **Fixed incremental header ABI skew**: Added `-MMD -MP` dependency tracking to [Makefile](Makefile).

📖 [Full v1.2.1 Release Notes (EN)](docs/posts/v1.2.1-launch-en.md) · [Notas de lanzamiento v1.2.1 (ES)](docs/posts/v1.2.1-launch-es.md)

---

## Support RaguDesk

If **RaguDesk** saves you time or powers your Linux + Mac setup, consider buying a coffee to keep the project **100% free, ad-free, and open-source**, and help fund the upcoming **Windows (DXGI / D3D11)** release:

<div align="center">

[![Support RaguDesk on Ko-fi](https://img.shields.io/badge/Buy%20me%20a%20coffee%20on-Ko--fi%20(ragudesk)-EF4444?style=for-the-badge&logo=ko-fi&logoColor=white)](https://ko-fi.com/ragudesk)

**[https://ko-fi.com/ragudesk](https://ko-fi.com/ragudesk)**

</div>

---

## Roadmap

- [x] Portable E2EE C++20 engine (X25519 + ChaCha20-Poly1305) & NACK/PLI UDP transport
- [x] Native macOS Metal NV12 zero-copy client + VideoToolbox + AudioToolbox + 3-pane Cocoa UI
- [x] Dedicated Linux VKMS virtual monitor with exact CVT-RBv2 timings & `picom` sync
- [x] Native Linux Wayland host support (PipeWire + `xdg-desktop-portal` + `/dev/uinput` + `wl-clipboard`)
- [x] 1-Click persistent pairing & SHA-256 encrypted bidirectional File Transfers
- [ ] **Windows 10/11 (Coming Soon — v1.3)**: DXGI Desktop Duplication capture, D3D11 zero-copy rendering, NVENC / AMF / QuickSync, WASAPI loopback audio, and IDD virtual monitor driver.

---

<div align="center">
<sub>Crafted in C++20, Metal &amp; GTK4 · <a href="LICENSE">MIT License</a> · <a href="README.es.md">Leer en Español</a></sub>
</div>
