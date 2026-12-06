<div align="center">

<img src="docs/images/banner.png" alt="RaguDesk v1.3.0 — Ultra-Low-Latency Native Remote Desktop" width="100%" />

<br/><br/>

**English** · [Español](README.es.md)

<br/>

[![Release](https://img.shields.io/github/v/release/ogamireii1993-source/ragudesk?style=flat-square&color=EF4444&label=Release)](https://github.com/ogamireii1993-source/ragudesk/releases/latest)
[![macOS Universal DMG](https://img.shields.io/badge/macOS-Universal%20.dmg-22C55E?style=flat-square&logo=apple&logoColor=white)](https://github.com/ogamireii1993-source/ragudesk/releases/latest)
[![Linux Packages](https://img.shields.io/badge/Linux-.AppImage%20%7C%20.deb%20%7C%20.rpm%20%7C%20Arch-22C55E?style=flat-square&logo=linux&logoColor=white)](https://github.com/ogamireii1993-source/ragudesk/releases/latest)
[![Windows x64 Beta](https://img.shields.io/badge/Windows-x64%20Beta%20(Known%20Bugs)-F59E0B?style=flat-square&logo=windows&logoColor=white)](#windows-beta-known-issues)
[![Support on Ko-fi](https://img.shields.io/badge/Support-Ko--fi-EF4444?style=flat-square&logo=ko-fi&logoColor=white)](https://ko-fi.com/ragudesk)
[![License: MIT](https://img.shields.io/badge/License-MIT-1B202A?style=flat-square)](LICENSE)

**Native remote desktop & game streaming written 100% from scratch in C++20 and Objective-C++ — zero Electron, zero WebView, zero CPU copies on GPU render — engineered for macOS, Linux, and Windows x64 (Beta) at 60–120 FPS.**

[Download macOS `.dmg`](https://github.com/ogamireii1993-source/ragudesk/releases/latest) · [Download Linux (`.AppImage` / `.deb` / `.rpm` / Arch)](https://github.com/ogamireii1993-source/ragudesk/releases/latest) · [Download Windows `.exe` (Beta)](https://github.com/ogamireii1993-source/ragudesk/releases/latest) · [Support on Ko-fi](https://ko-fi.com/ragudesk) · [Architecture](#architecture)

</div>

---

## Demo (1080p 60 FPS)

https://github.com/user-attachments/assets/8c942fa4-8246-41ee-bed3-626ddd5a6052

<div align="center">
<sub><b>Live LAN Demo (macOS Metal → Linux Wayland PipeWire + VAAPI):</b> Launcher, 60 FPS host streaming, live <code>4K UHD</code> virtual display switching, Overwatch Game Mode with real audio, collapsible <code>42×42</code> Favicon HUD bubble, E2EE File Manager, and DualSense <code>/dev/uhid</code> settings. <a href="https://github.com/ogamireii1993-source/ragudesk/releases/download/v1.3.0/RaguDesk-v1.3.0-Promo.mp4">Download full-bitrate 1080p60 MP4 (24.2 MB)</a>.</sub>
</div>

---

## Downloads (Releases)

<img src="docs/images/platforms.png" alt="RaguDesk v1.3.0 Platform Availability" width="100%" />

| Platform | Package | Status | Notes |
|---|---|---|---|
| **macOS 12+** (Apple Silicon & Intel) | `RaguDesk-1.3.0-macOS-universal.dmg` | **Available** | Drag `RaguDesk.app` to `Applications`. If macOS flags the ad-hoc local signature on first launch, run `xattr -cr /Applications/RaguDesk.app`. |
| **Linux — Universal `.AppImage`** (`x86_64`) | `RaguDesk-1.3.0-linux-x86_64.AppImage` | **Available** | Portable across **any modern distro** (bundles `ragudesk` GTK4, `ragudesk-host`, `ragudesk-client` with static SDL3, and FFmpeg; zero SONAME mismatch). |
| **Linux — Ubuntu / Debian / Mint** | `RaguDesk-1.3.0-{ubuntu24.04,ubuntu26.04,ubuntu26.10,debian13}-amd64.deb` | **Available** | Match your release (or use `.AppImage` on other versions): `sudo apt install ./RaguDesk-1.3.0-ubuntu26.04-amd64.deb` (includes `udev` rules + `ragudesk`, `ragudesk-host` & `ragudesk-client`). |
| **Linux — Fedora 43 / 44 / 45** | `RaguDesk-1.3.0-fc{43,44,45}-x86_64.rpm` | **Available** | `sudo dnf install ./RaguDesk-1.3.0-fc44-x86_64.rpm` (includes `ragudesk`, `ragudesk-host` & `ragudesk-client` SDL3, matched per Fedora `libavcodec` SONAME). |
| **Linux — Arch / CachyOS / RaguOS** | `RaguDesk-1.3.0-arch-x86_64.pkg.tar.zst` | **Available** | `sudo pacman -U ./RaguDesk-1.3.0-arch-x86_64.pkg.tar.zst` (includes `ragudesk`, `ragudesk-host` & `ragudesk-client` SDL3). |
| **Linux — Portable Archive** (`x86_64`) | `RaguDesk-1.3.0-linux-x86_64.tar.gz` | **Available** | Extract and run `./install.sh` (includes `ragudesk`, `ragudesk-host` & `ragudesk-client`). |
| **Windows 10 / 11** (`x64`) | `RaguDesk-1.3.0-Windows-x64-Setup.exe` | **Beta · Known Bugs** | Native Win32 + Direct2D / DXGI / D3D11 / Media Foundation installer bundling `usbip-win2` & `ViGEmBus`. **Still under active testing with known bugs (see warning below).** |

> [!WARNING]
> **Windows x64 Beta Status — Known Bugs:** The Windows build (`RaguDesk-1.3.0-Windows-x64-Setup.exe`) is published for early testing and **still has known bugs**. Fresh fixes for DualSense Adaptive Triggers / 4-channel WASAPI HD Haptics, COM MTA initialization, and Parsec-style Immersive Mode (`Ctrl+Alt+I`) are included in this release but **have not yet been verified on physical Windows hardware**, alongside remaining Windows stability/driver edge cases under active investigation.

> Always grab the latest verified build from **[GitHub Releases](https://github.com/ogamireii1993-source/ragudesk/releases/latest)**.

---

## RaguOS Coral-Obsidian Interface (v1.3.0)

<div align="center">
<img src="docs/images/macos-ui.png" alt="RaguDesk v1.3.0 macOS Cocoa & Metal 3-Pane UI" width="92%" />
<br/>
<sub><b>RaguDesk v1.3.0 on macOS (Cocoa + Metal + VideoToolbox):</b> 3-pane workspace with live device thumbnail previews, Remote ID (<code>RD-XXXX-XXXX</code>), Wake-on-LAN (<code>Wake PC</code>) for offline machines, Quick Connect bar, 1-click LAN Direct connect, and integrated SHA-256 <i>File Transfers</i> drawer.</sub>
<br/><br/>
<img src="docs/images/macos-stream-ui.png" alt="RaguDesk v1.3.0 Live Metal Stream HUD & Control Center" width="92%" />
<br/>
<sub><b>Live Session HUD &amp; Control Center (macOS → Linux):</b> Floating telemetry pill (<code>60 FPS · 2.6 ms · 1636×1024</code>), live bitrate/FPS/codec controls (<code>H.264 HW</code> / <code>HEVC HW</code>), dedicated <code>HDMI-A-1 (1636×1024)</code> display picker, Game Mode, Cmd↔Ctrl swap, Privacy blackout, and 1-click file transfers.</sub>
<br/><br/>
<img src="docs/images/windows-ui.png" alt="RaguDesk v1.3.0 Windows x64 Direct2D UI (Beta)" width="92%" />
<br/>
<sub><b>RaguDesk v1.3.0 on Windows x64 (Beta — Win32 + Direct2D + DXGI + D3D11 + Media Foundation):</b> Zero-WebView Coral-Obsidian interface matching macOS/Linux, native Direct2D PIN/text inputs, movable/collapsible floating favicon HUD (<code>Ctrl+Alt+H</code>), and Parsec-style Immersive Mode (<code>Ctrl+Alt+I</code>). <i>Note: Windows port is still in Beta with known issues.</i></sub>
<br/><br/>
<img src="docs/images/linux-host-ui.png" alt="RaguDesk v1.3.0 Linux Host GTK4 3-Pane UI" width="92%" />
<br/>
<sub><b>RaguDesk v1.3.0 Host on Linux (GTK4 — Wayland PipeWire + VAAPI):</b> Individual PIN keycaps, live connected client telemetry with sparklines (<code>1636×1024 · 60 FPS · 4.5 ms · 2.7 Mbps</code>), virtual display / bitrate / codec controls, Remote ID, and E2EE File Transfers drawer.</sub>
<br/><br/>
<img src="docs/images/game-mode-overwatch.jpg" alt="RaguDesk Game Mode streaming Overwatch at 60 FPS and 2.9 ms from Linux Wayland to macOS" width="92%" />
<br/>
<sub><b>Game Mode in Action (<code>60 FPS · 2.9 ms · 1636×1024</code> — Overwatch via Steam Proton on Linux Wayland/PipeWire + VAAPI → macOS Metal):</b> Pre-warmed kernel USB keyboard &amp; mouse passthrough with automatic <code>WM_TAKE_FOCUS</code> handling and raw relative aim lock.</sub>
</div>

### Key Features

- **Real 60–120 FPS with ultra-low latency**:
  - **macOS**: Direct **Metal** rendering from `CVPixelBuffer` NV12 (BT.709 GPU shader, **zero CPU copies**) + Apple **VideoToolbox** (`H.264` / `HEVC`).
  - **Linux**: Automatic GPU/SW encoder cascade — **NVIDIA `NVENC`** (`h264_nvenc` / `hevc_nvenc`, validated on Tesla T4) → **AMD/Intel `VAAPI`** (scans all `/dev/dri/renderD*` nodes) → **`libx264` / `libopenh264`** fallback + `ragudesk-host --probe` diagnostics, over **X11 MIT-SHM** or native **Wayland (`PipeWire` + `xdg-desktop-portal`)** with 125%/150% fractional scaling, multi-monitor mapping, **GTK4** & **SDL3**.
  - **Windows x64 (Beta — Known Bugs)**: Zero-WebView **Win32 + Direct2D** launcher, **DXGI Desktop Duplication** capture, **D3D11** NV12 GPU viewer shader, hardware **Media Foundation** H.264/HEVC (`NVENC` / `AMD AMF` / `Intel QSV`), and **WASAPI** audio/haptics.
- **Full DualSense & Gamepad Passthrough (USB & Bluetooth)**:
  - Preserves native **Sony DualSense & DualSense Edge** features end-to-end: **Adaptive Triggers**, **4-channel 48 kHz HD Voice-Coil Haptics** (`IMA-ADPCM 4ch`), 6-axis **Gyroscope/IMU**, capacitive **Touchpad**, player/mute LEDs, and RGB lightbar — alongside **DualShock 4** and **Xbox 360** (`ViGEmBus` / `uinput`).
  - Uses **`IOHIDManager` + CoreAudio AUHAL** (macOS), **`/dev/uhid` + 4ch PipeWire/PulseAudio virtual sink** (Linux), and **Raw HID + 4ch WASAPI + XInput + `usbip-win2`/`ViGEmBus`** (Windows).
  - > **Tip for Steam games (e.g. Overwatch 2 / Devil May Cry 5):** If Steam maps the gyro to the left stick or emulates an Xbox 360 pad (hiding native triggers/haptics), open **Steam → Game Properties → Controller → Disable Steam Input** (or set **Gyro → None** in the game's Steam layout).
- **Floating Favicon HUD (`Ctrl+Alt+H`) Across macOS, Linux & Windows + Parsec-Style Immersive Mode (`Ctrl+Alt+I`, Windows)**:
  - **Floating Favicon HUD (macOS, Linux SDL3 & Windows)**: Drag the telemetry pill anywhere on screen, click the favicon or `—` (`Ctrl+Alt+H`) to collapse it into a compact **42×42 floating favicon bubble** (ideal while gaming), and toggle fullscreen with `F11` / `Ctrl+Alt+F` / `Ctrl+Alt+Enter`.
  - **Immersive Mode on Windows (`Ctrl+Alt+I` or HUD button / Settings)**: Low-level `WH_KEYBOARD_LL` capture forwards `Alt+Tab`, `Alt+Shift+Tab`, `Win` / `Win+*` (`Win+Tab`, `Win+D`, `Win+E`, `Win+R`, `Win+1..9`), `Alt+F4`, `Alt+Esc`, `Ctrl+Esc`, `Alt+Space`, and `PrintScreen` directly to the remote desktop while keeping RaguDesk escape shortcuts (`Ctrl+Alt+*`, `F11`) and `Ctrl+Shift+Esc` local.
- **Unified v1.3 Workspace**: Remote ID (`RD-XXXX-XXXX`), live device thumbnail previews, **Wake-on-LAN (`Wake PC`)**, **Remote Relay & USB/IP Tunnel** page, Quick Connect bar, and 1-click persistent pairing.
- **Native Wayland & X11 Auto-Detection (`--backend auto|x11|wayland`)**:
  - **PipeWire + `xdg-desktop-portal`** (`RemoteDesktop + ScreenCast`) with persistent `restore_token` on GNOME & KDE Plasma, plus automatic `/dev/uinput` + `wl-clipboard` fallback on Hyprland, Sway, and `labwc`/wlroots.
  - Dedicated X11 **Virtual Monitor (VKMS Solo / Extend)** with pure C++20 exact even-pixel **VESA CVT-RBv2** modelines (`1636×1024`, `1470×956`, `1512×982`, `2880×1800`, `3840×2160`, custom `W × H`) and automatic `picom` GLX resync.
- **End-to-End Encryption & Bidirectional File Transfers**: Ephemeral **X25519** key exchange + HMAC PIN pairing + **ChaCha20-Poly1305** across TCP & UDP (`MTU ≤ 1280`, `< 3 ms` NACK recovery), drag-and-drop File Transfers with automatic **SHA-256** verification, 48 kHz **IMA-ADPCM** audio, and UTF-8 clipboard sync.

---

## Architecture

<img src="docs/images/architecture.png" alt="RaguDesk v1.3.0 Zero-Copy Pipeline Architecture" width="100%" />

```text
ragudesk/
├── core/                      # Portable C++20 engine (zero external dependencies)
│   ├── crypto.*               # X25519, ChaCha20-Poly1305, SHA-256, HMAC-SHA256
│   ├── session.*              # Handshake, encrypted TCP channel, file transfers + SHA-256
│   ├── video_transport.*      # UDP MTU<=1280 packetization, <3ms NACK & instant PLI
│   ├── audio_codec.*          # Stereo & 4-channel 48kHz IMA-ADPCM codecs
│   ├── gamepad_protocol.hpp   # DualSense/DS4/Xbox HID state, feedback & 4ch haptics wire format
│   ├── dualsense_hid.hpp      # Authentic 273B DualSense USB descriptor, BT<->USB & CRC-32
│   ├── usbip_tunnel.*         # Multiplexed TCP USB/IP tunnel & virtual DualSense server
│   ├── trust_store.*          # Persistent PIN, trusted device tokens, Remote ID & BMP thumbs
│   ├── discovery.*            # LAN auto-discovery UDP beacon (port 47988) & Wake-on-LAN
│   └── host_engine.*          # Capture->Encode->UDP loop, remote input & gamepad routing
├── docs/
│   ├── images/                # v1.3.0 banners, architecture diagrams & live screenshots
│   └── posts/                 # Release announcements & changelogs (EN / ES)
├── platform/
│   ├── linux/                 # X11 MIT-SHM, Wayland PipeWire/Portal + uinput, UHID/4ch sink, GTK4, SDL3
│   ├── macos/                 # Metal NV12 shader, VideoToolbox, AudioToolbox, IOHID DualSense, Cocoa UI
│   └── windows/               # Win32 + Direct2D UI, DXGI, D3D11 NV12, MF HW, WASAPI 4ch, Raw HID/ViGEm
├── scripts/
│   ├── build_macos.sh         # Builds universal RaguDesk.app (--universal --dmg --install)
│   ├── build_windows.ps1      # CMake MSVC build, CTest & Inno Setup x64 installer
│   ├── windows/ragudesk.iss   # Inno Setup script (bundles WHQL usbip-win2 & ViGEmBus)
│   ├── package_linux.sh       # Packages dist/RaguDesk-<ver>-linux-x86_64.tar.gz
│   ├── setup_virtual_display.sh
│   ├── setup_wayland_uinput.sh
│   └── install_linux_service.sh
└── tests/                     # Crypto RFC, transport/CVT, DualSense/USB-IP & Wayland test suites
```

---

## Quick Install

### macOS (`RaguDesk.app` from `.dmg`)
1. Download `RaguDesk-1.3.0-macOS-universal.dmg` from [GitHub Releases](https://github.com/ogamireii1993-source/ragudesk/releases/latest).
2. Open the `.dmg` and drag **RaguDesk** into `Applications`.
3. If macOS Gatekeeper warns about the ad-hoc local signature on first launch:
   ```bash
   xattr -cr /Applications/RaguDesk.app
   ```
4. Grant **Local Network** permission (and **Screen Recording / Accessibility** if using *Share This Mac*).

### Linux (Universal `.AppImage` & Native `.deb`, `.rpm`, `.pkg.tar.zst`, `.tar.gz`)

- **Universal (any Linux distro — zero FFmpeg SONAME conflicts)**:
  ```bash
  chmod +x RaguDesk-1.3.0-linux-x86_64.AppImage
  ./RaguDesk-1.3.0-linux-x86_64.AppImage           # Launch GUI
  ./RaguDesk-1.3.0-linux-x86_64.AppImage --probe   # Diagnostics
  ```
- **Ubuntu / Debian / Pop!_OS / Mint** *(pick the `.deb` matching your release: `ubuntu24.04`, `ubuntu26.04`, `ubuntu26.10`, or `debian13`)*:
  ```bash
  sudo apt install ./RaguDesk-1.3.0-ubuntu26.04-amd64.deb   # or ubuntu24.04 / ubuntu26.10 / debian13
  ```
- **Fedora 43 / 44 / 45** *(pick the `.rpm` matching your Fedora version, e.g. `fc43`, `fc44`, or `fc45`)*:
  ```bash
  sudo dnf install ./RaguDesk-1.3.0-fc"$(rpm -E %fedora)"-x86_64.rpm
  ```
- **Arch Linux / CachyOS / Manjaro / RaguOS**:
  ```bash
  sudo pacman -U ./RaguDesk-1.3.0-arch-x86_64.pkg.tar.zst
  ```
- **Portable `.tar.gz` (any distro)**:
  ```bash
  tar -xzf RaguDesk-1.3.0-linux-x86_64.tar.gz
  cd RaguDesk-1.3.0-linux-x86_64
  ./install.sh
  ```

All native Linux packages automatically install `/usr/lib/udev/rules.d/65-ragudesk-input.rules` for `/dev/uinput`, `/dev/uhid`, and Sony DualSense raw HID access. Runtime dependencies from source on **Ubuntu, Debian, Fedora, Arch/RaguOS, or openSUSE**:
```bash
sudo bash scripts/install_linux_deps.sh
make -j"$(nproc)" tests all
./build/ragudesk-host --probe   # Verify GPU encoders, portals, displays & permissions
```

To enable the dedicated **Linux Virtual Monitor (X11 VKMS)** or **`/dev/uinput` + `/dev/uhid` (Wayland + DualSense)** permissions cleanly:
```bash
sudo bash scripts/setup_wayland_uinput.sh      # Wayland uinput + DualSense /dev/uhid
sudo bash scripts/setup_virtual_display.sh     # X11 VKMS virtual monitor
```

### Windows 10 / 11 `x64` (Beta · Known Bugs)
1. Download [`RaguDesk-1.3.0-Windows-x64-Setup.exe`](https://github.com/ogamireii1993-source/ragudesk/releases/latest).
2. Run the Inno Setup installer — it includes official WHQL **ViGEmBus** (`v1.22.0`), **usbip-win2** (`v0.9.8.1`), and `ViGEmClient.dll` (you can also re-launch driver installers offline from the **Host** tab).
3. Remember this build is **Beta**: please report Windows-specific bugs on GitHub Issues.

---

## Build from Source

### Linux
```bash
sudo bash scripts/install_linux_deps.sh
make -j"$(nproc)" tests all
./build/ragudesk
```
- `./build/ragudesk` — 3-pane Host & Connect GUI (GTK4).
- `./build/ragudesk-host` — Headless CLI Host (`--probe`, `--pin`, `--fps`, `--bitrate`, `--codec`, `--res WxH`).
- `./build/ragudesk-client <host_ip>` — Native Linux Viewer (SDL3 + FFmpeg, built automatically when `sdl3` is installed).
- `./build/test_encoder_cascade --bench` — Headless 1080p60 NVENC / VAAPI / CPU encoder stress benchmark.
- `bash scripts/package_linux.sh` — Builds the distributable `.tar.gz` archive in `dist/`.

#### Linux Support Matrix

| Area | Status | Notes |
|---|---|---|
| **AMD / Intel GPUs (`VAAPI`)** | **Validated** | Auto-scans all `/dev/dri/renderD*` nodes (plus `RAGUDESK_VAAPI_DEVICE`). Tested 60–120 FPS H.264/HEVC. |
| **NVIDIA GPUs on Linux (`NVENC`)** | **Validated on Tesla T4 (Ubuntu 24.04)** | Automatic cascade (`h264_nvenc` / `hevc_nvenc` via system-memory NV12 → `VAAPI` → `libx264` → `libopenh264`). Verified 120/120 H.264 & HEVC frames on NVIDIA Tesla T4 (`580.82.07`, CUDA 13.0). Consumer RTX + Wayland field reports welcome via `ragudesk-host --probe`. |
| **Windows NVIDIA / AMD / Intel** | **Supported** | Media Foundation enumerates all vendor-agnostic hardware MFTs (`NVENC`, `AMF`, `QSV`). |
| **Wayland Fractional Scaling (125% / 150%) & Multi-Monitor** | **Supported (in field testing)** | Resolves logical layout via `zxdg_output_manager_v1`, targets active portal stream `node_id`, maps mixed-resolution monitors accurately. |
| **GNOME Mutter & KDE Plasma Portals** | **Implemented · Seeking testers** | Queries `RemoteDesktop`/`ScreenCast` capability versions, negotiates aligned PipeWire buffers, and embeds cursor on pure Wayland desktops. |
| **Ubuntu / Fedora / Arch / openSUSE** | **Validated (Arch, Ubuntu 24.04 & Fedora)** | Native `.deb`, `.rpm` (`fc43`/`fc44`/`fc45`), `.pkg.tar.zst`, and universal `.AppImage`, plus `scripts/install_linux_deps.sh` & Fedora `libopenh264` fallback. |

### macOS (requires Xcode Command Line Tools only)
```bash
xcode-select --install
bash scripts/build_macos.sh --universal --dmg
# Or build & install directly to ~/Applications:
bash scripts/build_macos.sh --install && open ~/Applications/RaguDesk.app
```

### Windows x64 (MSVC / Visual Studio Build Tools + CMake)
```powershell
pwsh -File scripts/build_windows.ps1 -Version 1.3.0 -Installer
```

---

## Keyboard Shortcuts

| Action | Linux (SDL3) | macOS (Metal) | Windows (D3D11) |
|---|---|---|---|
| Toggle Fullscreen | `F11` / `Ctrl+Alt+F` | `Ctrl+Opt+F` | `F11` / `Ctrl+Alt+F` / `Ctrl+Alt+Enter` |
| Immersive Mode (`Alt+Tab` & `Win` → Remote) | — | — | `Ctrl+Alt+I` or HUD **Immersive** button |
| Collapse / Expand HUD Pill (Favicon Bubble) | `Ctrl+Alt+H` or click favicon / `—` | `Ctrl+Opt+H` or click favicon / `—` | `Ctrl+Alt+H` or click favicon / `—` |
| Move HUD Overlay | Drag HUD pill or favicon bubble | Drag HUD pill or favicon bubble | Drag HUD pill or favicon bubble |
| Game Mode (Raw Relative Mouse) | `Ctrl+Alt+G` | `Ctrl+Opt+G` (`Ctrl+Opt+Esc` to unlock) | `Ctrl+Alt+G` |
| Mute / Unmute Audio | `Ctrl+Alt+M` | `Ctrl+Opt+M` | `Ctrl+Alt+M` |
| Switch Remote Monitor | `Ctrl+Alt+D` | HUD Display picker | `Ctrl+Alt+D` |
| Disconnect Session | `Ctrl+Alt+Q` | `Ctrl+Opt+Q` | `Ctrl+Alt+Q` |
| Send Files | Drag & drop onto window | Drag & drop or **Files** drawer | Drag & drop or HUD **Send File** |

> On Windows, RaguDesk shortcuts require **Left Alt** so `AltGr` (`LCtrl+RAlt`) on Spanish/LatAm and European keyboards works normally, and **`Ctrl+Shift+Esc`** always stays local as an emergency escape.

---

<a id="windows-beta-known-issues"></a>

## Changelog & Known Issues (v1.3.0)

### What's New in v1.3.0
- **Native Windows x64 Port (Beta)**: Pure Win32 + Direct2D Coral-Obsidian launcher, DXGI Desktop Duplication capture, D3D11 NV12 viewer shader, Media Foundation hardware encoding/decoding (`NVENC`/`AMF`/`QSV`), WASAPI audio, native Direct2D PIN/text fields (fixing unusable GDI edit inputs), high-FPS `timeBeginPeriod(1)` pacing, non-blocking input-first event loop, and standalone Inno Setup x64 installer with bundled **ViGEmBus** (`v1.22.0`), **usbip-win2** (`v0.9.8.1`), and static-CRT `ViGEmClient.dll`.
- **Movable & Collapsible Favicon HUD (`Ctrl+Alt+H` / `Ctrl+Opt+H`) + Windows Immersive Mode (`Ctrl+Alt+I`)**: Drag the floating HUD pill anywhere across **Linux (SDL3)**, **macOS (Metal)**, and **Windows (D3D11)**, and collapse/expand it into a floating RaguDesk favicon bubble.
- **Full DualSense, DualShock 4 & Xbox Gamepad Passthrough**:
  - Complete USB/BT HID descriptor replication (`RGF1` Feature Reports `0x05`/`0x09`/`0x20`), 4-channel 48 kHz IMA-ADPCM voice-coil haptics, Adaptive Triggers, gyro/accel IMU, touchpad, lightbar/LEDs across macOS, Linux, and Windows.
  - Linux `/dev/uhid` virtual DualSense + PulseAudio/PipeWire 4ch haptic sink, plus XWayland Steam Proton focus fixes (`WM_TAKE_FOCUS` + `WM_HINTS.input=True`).
- **v1.3 Unified Interface**: Remote ID (`RD-XXXX-XXXX`), device thumbnail previews, Wake-on-LAN (`Wake PC`), Remote Relay / USB-IP tunnel tab, and synchronized 1.3 badges/assets across macOS, Linux, and Windows.

### Windows Beta — Known Issues (Not Yet Production-Ready)
- **Pending real-hardware validation on latest Windows patches**: Commit `01343b2` fixed WASAPI native 4ch mix selection & `ISimpleAudioVolume` unmute, moved HID/WASAPI scan onto an MTA COM thread, added non-blocking HID writes with `HidD_SetOutputReport` fallback & firmware rumble flag compatibility, fixed 10-byte BT padding (`hidbth.sys`), and added Parsec-style Immersive Mode (`Ctrl+Alt+I`). These fixes compiled and passed Wine startup smoke tests, **but have not yet been verified on physical Windows hardware**.
- **Active bugs still expected on Windows**: Host-side DXGI/MF/driver interactions (`usbip-win2`, `ViGEmBus`), virtual display IDD support (not implemented yet on Windows), and physical DualSense USB/Bluetooth feedback edge cases on Windows are still being debugged.
- **Workaround for Gyro → Left Stick or missing triggers in Steam**: Disable **Steam Input** per game on the Linux host (`Properties → Controller → Disable Steam Input`) so Steam does not convert the virtual DualSense into Xbox 360 (`xinput`).

📖 [Full v1.3.0 Release Notes (EN)](docs/posts/v1.3.0-launch-en.md) · [Notas de lanzamiento v1.3.0 (ES)](docs/posts/v1.3.0-launch-es.md) · [Previous v1.2.1 Notes](docs/posts/v1.2.1-launch-en.md)

---

## Support RaguDesk

If **RaguDesk** helps your workflow across macOS, Linux, or Windows, consider buying a coffee on **Ko-fi** to keep the project **100% free, ad-free, and open-source**:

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
- [x] Full Sony DualSense passthrough (Adaptive Triggers, 4ch HD Haptics, IMU & Touchpad) + `ViGEmBus` / `USB/IP`
- [x] Windows 10/11 `x64` Initial Port (Direct2D UI, DXGI, D3D11, MF HW, Immersive Mode, Bundled Drivers Installer — **Beta**)
- [ ] Stabilize Windows x64 client & host (verify triggers/haptics, Immersive Mode & driver UX on real hardware)
- [ ] Windows Virtual Monitor Driver (IDD) for headless & aspect-matched Windows host sessions

---

<div align="center">
<sub>Crafted in C++20, Metal, Direct3D 11 &amp; GTK4 · <a href="LICENSE">MIT License</a> · <a href="README.es.md">Leer en Español</a></sub>
</div>
