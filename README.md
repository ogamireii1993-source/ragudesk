<div align="center">

<img src="docs/images/banner.png" alt="RaguDesk v2.1.0 — Ultra-Low-Latency Native Remote Desktop" width="100%" />

<br/><br/>

**English** · [Español](README.es.md)

<br/>

[![Release](https://img.shields.io/github/v/release/ogamireii1993-source/ragudesk?style=flat-square&color=EF4444&label=Release)](https://github.com/ogamireii1993-source/ragudesk/releases/latest)
[![Version 2.1](https://img.shields.io/badge/Version-2.1.0%20Vulkan-51E4CC?style=flat-square&logo=vulkan&logoColor=white)](CHANGELOG_v2.0.md)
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

<img src="docs/images/platforms.png" alt="RaguDesk v2.1.0 Platform Availability" width="100%" />

| Platform | Package | Status | Notes |
|---|---|---|---|
| **macOS 12+** (Apple Silicon & Intel) | `RaguDesk-2.1.0-macOS-universal.dmg` | **Available** | Drag `RaguDesk.app` to `Applications`. If macOS flags the ad-hoc local signature on first launch, run `xattr -cr /Applications/RaguDesk.app`. |
| **Linux — Universal `.AppImage`** (`x86_64`) | `RaguDesk-2.1.0-linux-x86_64.AppImage` | **Available** | Portable across **any modern distro** (bundles `ragudesk` GTK4, `ragudesk-host`, `ragudesk-client` with static SDL3, `ragudesk-relay`, and FFmpeg; zero SONAME mismatch). |
| **Linux — Ubuntu / Debian / Mint** | `RaguDesk-2.1.0-{ubuntu24.04,ubuntu26.04,ubuntu26.10,debian13}-amd64.deb` | **Available** | Match your release (or use `.AppImage` on other versions): `sudo apt install ./RaguDesk-2.1.0-ubuntu26.04-amd64.deb` (includes `udev` rules + `ragudesk`, `ragudesk-host` & `ragudesk-client`). |
| **Linux — Fedora 43 / 44 / 45** | `RaguDesk-2.1.0-fc{43,44,45}-x86_64.rpm` | **Available** | `sudo dnf install ./RaguDesk-2.1.0-fc44-x86_64.rpm` (includes `ragudesk`, `ragudesk-host` & `ragudesk-client` SDL3, matched per Fedora `libavcodec` SONAME). |
| **Linux — Arch / CachyOS / RaguOS** | `RaguDesk-2.1.0-arch-x86_64.pkg.tar.zst` | **Available** | `sudo pacman -U ./RaguDesk-2.1.0-arch-x86_64.pkg.tar.zst` (includes `ragudesk`, `ragudesk-host` & `ragudesk-client` SDL3). |
| **Linux — Portable Archive** (`x86_64`) | `RaguDesk-2.1.0-linux-x86_64.tar.gz` | **Available** | Extract and run `./install.sh` (includes `ragudesk`, `ragudesk-host` & `ragudesk-client`). |
| **Windows 10 / 11** (`x64`) | `RaguDesk-2.1.0-Windows-x64-Setup.exe` | **Beta · Known Bugs** | Native Win32 + Direct2D / DXGI / D3D11 / Media Foundation installer bundling `usbip-win2` & `ViGEmBus` (`--probe`, VDD, WAN relay, `test_win_smoke`). **Still under active testing on physical Windows hardware.** |

> [!WARNING]
> **Windows x64 Beta Status — Known Bugs:** The Windows build (`RaguDesk-2.1.0-Windows-x64-Setup.exe`) is published for early testing and **still has known bugs**. v2.1 adds BT.709/P010 `win_video_pixels.hpp`, safe D3D11 uploads, and `MouseMotionOrder` focus-loss release on top of `WinMfEncoder` AV1/10-bit/rate-control stabilization, Virtual Display Driver detection, `--probe`, WAN relay, `test_win_smoke`, DualSense 4-channel WASAPI HD Haptics, and Immersive Mode (`Ctrl+Alt+I`), which **still require verification on physical Windows hardware**.

> Always grab the latest verified build from **[GitHub Releases](https://github.com/ogamireii1993-source/ragudesk/releases/latest)**.

---

## Ink-Blue / Mint / Lavender Native Interface (v2.1.0)

<div align="center">
<img src="docs/images/linux-host-ui.png" alt="RaguDesk v2.1.0 Linux GTK4 Overview Workspace" width="92%" />
<br/>
<sub><b>RaguDesk Overview Workspace (Ink-Blue · Mint · Lavender across Linux GTK4, macOS Cocoa &amp; Windows Direct2D Beta):</b> First-screen access combining <i>This computer</i> (one-click host toggle, Remote ID, PIN keycaps, Host Profiles &amp; live pipeline bar), <i>Quick connect</i>, and <i>Remote devices</i> with live latency sparklines.</sub>
<br/><br/>
<img src="docs/images/linux-host-studio.png" alt="RaguDesk v2.1.0 Linux Host Studio (PipeWire DMA-BUF &amp; Vulkan/VAAPI)" width="92%" />
<br/>
<sub><b>Host Studio (Wayland PipeWire DMA-BUF + VAAPI/Vulkan):</b> End-to-end pipeline cards (<i>Capture</i> → <i>Memory Path</i> → <i>GPU Encoder</i> → <i>Transport</i>), hardware capability chips (<code>VK H.264</code>, <code>VK HEVC</code>, <code>DMA-BUF</code>, <code>Opus 48k</code>), stream presets, and live capture/video controls.</sub>
<br/><br/>
<img src="docs/images/linux-settings-ui.png" alt="RaguDesk v2.1.0 Settings &amp; Live RBAC Permissions" width="92%" />
<br/>
<sub><b>Settings &amp; Live RBAC Controls:</b> Unattended <code>systemd --user</code> service toggle, TCP/UDP port configuration, hardware identity, per-session <i>Live RBAC</i> permissions (<i>Full Access</i> / <i>Guest Gamepad</i>), paired device revocation, and interactive <code>--probe</code> diagnostics.</sub>
<br/><br/>
<img src="docs/images/macos-stream-ui.png" alt="RaguDesk v2.1.0 Live Metal Stream HUD &amp; Control Center" width="92%" />
<br/>
<sub><b>Live Session HUD &amp; Control Center (macOS Metal ← Linux Wayland <code>h264_vaapi</code>):</b> Floating telemetry pill (<code>60 FPS · 2.1 ms · 1636×1024 · h264_vaapi</code>), live <code>3.6 ms</code> encode telemetry, bitrate/FPS/codec switches (<code>H.264 HW</code> / <code>HEVC HW</code> / <code>AV1 HW</code>), <code>HDMI-A-1 (1636×1024)</code> virtual display picker, Game Mode, Cmd↔Ctrl swap, and Privacy blackout.</sub>
<br/><br/>
<img src="docs/images/game-mode-overwatch.jpg" alt="RaguDesk Game Mode streaming Overwatch at 60 FPS and 2.9 ms from Linux Wayland to macOS" width="92%" />
<br/>
<sub><b>Game Mode in Action (<code>60 FPS · 2.9 ms · 1636×1024</code> — Overwatch via Steam Proton on Linux Wayland/PipeWire + VAAPI DMA-BUF → macOS Metal):</b> Pre-warmed kernel USB keyboard &amp; mouse passthrough with automatic <code>WM_TAKE_FOCUS</code> handling and raw relative aim lock.</sub>
</div>

### What's New in v2.1.0

- **Ink-Blue / Mint / Lavender UI & Dual-Display Brand Identity (Linux GTK4, macOS Cocoa/Metal & Windows Direct2D Beta)**: Complete native redesign surfacing *This computer*, *Quick connect*, *Remote devices*, *Host Studio*, *WAN Relay*, *Transfers*, and *Settings*, paired with a unified dual-screen SVG/icon system (`assets/ragudesk-icon.svg`) and shared theme tokens (`gtk_theme.hpp`, `mac_theme.hpp`, `win_style.hpp`).
- **PipeWire 6-Buffer DMA-BUF Zero-Copy & Instant First Frame**: Negotiates a 6-surface DMA-BUF pool from frame 1 (keeping CPU fallback readback off the PipeWire callback thread, preventing initial capture stalls on reconnect), paired with Linux `200 µs` host video pacing for low CPU overhead.
- **VAAPI DMA-BUF Zero-Copy (`AUTO` 4:2:0) + Vulkan Video Async Compute & Color Fidelity**: Native `DRM_PRIME -> VAAPI -> scale_vaapi` zero-copy prioritized in `AUTO` for 4:2:0 on AMD/Intel GPUs (bypassing 3D GFX contention during heavy gaming), async-compute **Vulkan Video** (`disable_queues=graphics` + single-push `libplacebo`), runtime self-probing `R ↔ B` channel-swap protection for bit-exact colors, and codec fallback re-init + ABR hysteresis fixes. See [CHANGELOG_v2.0.md](CHANGELOG_v2.0.md).
- **Multi-Block Reed-Solomon FEC, Ordered `DecodeQueue` & Clean Session Handover**: Multi-block `GF(2^8)` FEC protection for large keyframes (>64 fragments), bounded burst NACK recovery, 6–8 frame ordered decode queues (`core/decode_queue.hpp`), sparse-traffic ABR smoothing, authenticated display handover (rejected connection attempts never drop active streams), and ordered `MouseMotionOrder` (`core/mouse_input.hpp`) with focus-loss button release across Linux, macOS, and Windows.
- **macOS & Windows Video Pipeline Hardening**: Direct zero-copy `CVPixelBuffer` capture + per-frame Metal HDR10/SDR range tagging and non-blocking disconnect teardown on macOS; unified BT.709/P010 pixel converter (`win_video_pixels.hpp`) and safe D3D11 plane uploads on Windows (Beta).
- **Opus 48 kHz + PLC + Bidirectional Mic + Zero-Knowledge WAN Relay (`ragudesk-relay`)**: Low-delay stereo Opus audio, virtual host microphone passthrough (`Ctrl+Alt+V`), automatic host speaker muting, AV1 / YUV 4:4:4 / 10-bit Metal EDR, live RBAC guest permissions, and self-hostable `ragudesk-relay` with RFC 5389 STUN & P2P UDP hole-punching (`docker-compose.relay.yml`, [docs/RELAY_SELFHOST.md](docs/RELAY_SELFHOST.md)).

### Key Features

- **Real 60–144 FPS with ultra-low latency**:
  - **macOS**: Direct **Metal** rendering (`NV12`, `32BGRA 4:4:4`, `P010 HDR10` -> `RGBA16Float` EDR, **zero CPU copies**) + Apple **VideoToolbox** (`H.264` / `HEVC Main10` / `AV1` M3+).
  - **Linux**: Automatic GPU/SW encoder cascade — **AMD/Intel `VAAPI` DMA-BUF Zero-Copy** (`AUTO` 4:2:0 default, zero GFX contention during 3D games) & **Vulkan Video Async Compute** (`h264_vulkan` / `hevc_vulkan` / `av1_vulkan`) + **NVIDIA `NVENC`** → **`libx264`** fallback + `ragudesk-host --probe` diagnostics, over **X11 MIT-SHM** or native **Wayland (`PipeWire DMA-BUF` + `xdg-desktop-portal`)** with fractional scaling, multi-monitor (`Ctrl+Alt+1..4`), **GTK4** & **SDL3 Vulkan**.
  - **Windows x64 (Beta — Known Bugs)**: Zero-WebView **Win32 + Direct2D** launcher, **DXGI Desktop Duplication** capture, **D3D11** viewer shader + FEC, hardware **Media Foundation** H.264/HEVC/AV1 (`NVENC` / `AMD AMF` / `Intel QSV`), live `set_bitrate()`, and **WASAPI** audio/speaker-mute/4ch haptics.
- **Full DualSense & Gamepad Passthrough (USB & Bluetooth)**:
  - Preserves native **Sony DualSense & DualSense Edge** features end-to-end: **Adaptive Triggers**, **4-channel 48 kHz HD Voice-Coil Haptics** (`IMA-ADPCM 4ch`), 6-axis **Gyroscope/IMU**, capacitive **Touchpad**, player/mute LEDs, and RGB lightbar — alongside **DualShock 4** and **Xbox 360** (`ViGEmBus` / `uinput`).
  - Uses **`IOHIDManager` + CoreAudio AUHAL** (macOS), **`/dev/uhid` + 4ch PipeWire/PulseAudio virtual sink** (Linux), and **Raw HID + 4ch WASAPI + XInput + `usbip-win2`/`ViGEmBus`** (Windows).
  - > **Tip for Steam games (e.g. Overwatch 2 / Devil May Cry 5):** If Steam maps the gyro to the left stick or emulates an Xbox 360 pad (hiding native triggers/haptics), open **Steam → Game Properties → Controller → Disable Steam Input** (or set **Gyro → None** in the game's Steam layout).
- **Floating Favicon HUD (`Ctrl+Alt+H`) Across macOS, Linux & Windows + Parsec-Style Immersive Mode (`Ctrl+Alt+I`, Windows)**:
  - **Floating Favicon HUD (macOS, Linux SDL3 & Windows)**: Drag the telemetry pill anywhere on screen, click the favicon or `—` (`Ctrl+Alt+H`) to collapse it into a compact **42×42 floating favicon bubble** (ideal while gaming), and toggle fullscreen with `F11` / `Ctrl+Alt+F` / `Ctrl+Alt+Enter`.
  - **Immersive Mode on Windows (`Ctrl+Alt+I` or HUD button / Settings)**: Low-level `WH_KEYBOARD_LL` capture forwards `Alt+Tab`, `Alt+Shift+Tab`, `Win` / `Win+*` (`Win+Tab`, `Win+D`, `Win+E`, `Win+R`, `Win+1..9`), `Alt+F4`, `Alt+Esc`, `Ctrl+Esc`, `Alt+Space`, and `PrintScreen` directly to the remote desktop while keeping RaguDesk escape shortcuts (`Ctrl+Alt+*`, `F11`) and `Ctrl+Shift+Esc` local.
- **Ink-Blue / Mint / Lavender Unified Workspace**: Remote ID (`RD-XXXX-XXXX`), live device thumbnail previews, **Wake-on-LAN (`Wake PC`)**, **Host Studio**, **WAN Relay & USB/IP**, **Transfers**, and **Settings** workspaces, Quick Connect bar, 1-click persistent pairing with individual client revocation, and `systemd --user` unattended host autostart.
- **Native Wayland & X11 Auto-Detection (`--backend auto|x11|wayland`)**:
  - **PipeWire + `xdg-desktop-portal`** (`RemoteDesktop + ScreenCast`) with persistent `restore_token` on GNOME & KDE Plasma, plus automatic `/dev/uinput` + `wl-clipboard` fallback on Hyprland, Sway, and `labwc`/wlroots.
  - Dedicated X11 **Virtual Monitor (VKMS Solo / Extend)** with pure C++20 exact even-pixel **VESA CVT-RBv2** modelines (`1636×1024`, `1470×956`, `1512×982`, `2880×1800`, `3840×2160`, custom `W × H`) and automatic `picom` GLX resync.
- **End-to-End Encryption & Bidirectional File Transfers**: Ephemeral **X25519** key exchange + HMAC PIN pairing + **ChaCha20-Poly1305** across TCP & UDP (`MTU ≤ 1280`, `< 3 ms` NACK recovery), drag-and-drop File Transfers with automatic **SHA-256** verification, 48 kHz **IMA-ADPCM** audio, and UTF-8 clipboard sync.

---

## Architecture

<img src="docs/images/architecture.png" alt="RaguDesk v2.1.0 Zero-Copy Pipeline Architecture" width="100%" />

```text
ragudesk/
├── core/                      # Portable C++20 engine (zero external dependencies)
│   ├── crypto.*               # X25519, ChaCha20-Poly1305, SHA-256, HMAC-SHA256
│   ├── session.*              # Handshake, encrypted TCP channel, file transfers + SHA-256
│   ├── video_transport.*      # UDP MTU<=1280 packetization, <3ms NACK & instant PLI
│   ├── fec.*                  # Multi-block GF(2^8) Reed-Solomon forward error correction
│   ├── decode_queue.hpp       # Ordered frame reference dependency queue (macOS & Windows)
│   ├── mouse_input.hpp        # Ordered relative/absolute mouse state & focus-loss button release
│   ├── congestion.*           # Hybrid EWMA delay + loss ABR controller (2–150 Mbps)
│   ├── stun.* / relay.*       # RFC 5389 STUN probe, P2P hole-punching & zero-knowledge relay
│   ├── audio_codec.*          # Stereo & 4-channel 48kHz IMA-ADPCM + Opus codecs
│   ├── gamepad_protocol.hpp   # DualSense/DS4/Xbox HID state, feedback & 4ch haptics wire format
│   ├── dualsense_hid.hpp      # Authentic 273B DualSense USB descriptor, BT<->USB & CRC-32
│   ├── usbip_tunnel.*         # Multiplexed TCP USB/IP tunnel & virtual DualSense server
│   ├── trust_store.*          # Persistent PIN, trusted device tokens, Remote ID & BMP thumbs
│   ├── discovery.*            # LAN auto-discovery UDP beacon (port 47988) & Wake-on-LAN
│   └── host_engine.*          # Capture->Encode->UDP loop, ABR, RBAC & gamepad routing
├── docs/
│   ├── images/                # v2.1.0 banners, architecture diagrams & live screenshots
│   └── posts/                 # Release announcements & changelogs (EN / ES)
├── relay/                     # Standalone ragudesk-relay server binary & Docker/systemd configs
├── platform/
│   ├── linux/                 # PipeWire 6-buf DMA-BUF, VAAPI/Vulkan, GTK4 (gtk_theme.hpp), SDL3 Vulkan
│   ├── macos/                 # Direct CVPixelBuffer SCK, Metal EDR, VideoToolbox, Cocoa (mac_controls/theme)
│   └── windows/               # Win32 + Direct2D (win_style.hpp), DXGI, D3D11 NV12, MF HW, win_video_pixels.hpp
├── scripts/
│   ├── build_macos.sh         # Builds universal RaguDesk.app (--universal --dmg --install)
│   ├── build_windows.ps1      # CMake MSVC build, CTest & Inno Setup x64 installer
│   ├── windows/ragudesk.iss   # Inno Setup script (bundles WHQL usbip-win2 & ViGEmBus)
│   ├── package_linux.sh       # Packages dist/RaguDesk-<ver>-linux-x86_64.tar.gz
│   ├── setup_virtual_display.sh
│   ├── setup_wayland_uinput.sh
│   └── install_linux_service.sh
└── tests/                     # Crypto, transport, decode queue, PipeWire frames, motion & pixel suites
```

---

## Quick Install

### macOS (`RaguDesk.app` from `.dmg`)
1. Download `RaguDesk-2.1.0-macOS-universal.dmg` from [GitHub Releases](https://github.com/ogamireii1993-source/ragudesk/releases/latest).
2. Open the `.dmg` and drag **RaguDesk** into `Applications`.
3. If macOS Gatekeeper warns about the ad-hoc local signature on first launch:
   ```bash
   xattr -cr /Applications/RaguDesk.app
   ```
4. Grant **Local Network** permission (and **Screen Recording / Accessibility** if using *Share This Mac*).

### Linux (Universal `.AppImage` & Native `.deb`, `.rpm`, `.pkg.tar.zst`, `.tar.gz`)

- **Universal (any Linux distro — zero FFmpeg SONAME conflicts)**:
  ```bash
  chmod +x RaguDesk-2.1.0-linux-x86_64.AppImage
  ./RaguDesk-2.1.0-linux-x86_64.AppImage           # Launch GUI
  ./RaguDesk-2.1.0-linux-x86_64.AppImage --probe   # Diagnostics
  ```
- **Ubuntu / Debian / Pop!_OS / Mint** *(pick the `.deb` matching your release: `ubuntu24.04`, `ubuntu26.04`, `ubuntu26.10`, or `debian13`)*:
  ```bash
  sudo apt install ./RaguDesk-2.1.0-ubuntu26.04-amd64.deb   # or ubuntu24.04 / ubuntu26.10 / debian13
  ```
- **Fedora 43 / 44 / 45** *(pick the `.rpm` matching your Fedora version, e.g. `fc43`, `fc44`, or `fc45`)*:
  ```bash
  sudo dnf install ./RaguDesk-2.1.0-fc"$(rpm -E %fedora)"-x86_64.rpm
  ```
- **Arch Linux / CachyOS / Manjaro / RaguOS**:
  ```bash
  sudo pacman -U ./RaguDesk-2.1.0-arch-x86_64.pkg.tar.zst
  ```
- **Portable `.tar.gz` (any distro)**:
  ```bash
  tar -xzf RaguDesk-2.1.0-linux-x86_64.tar.gz
  cd RaguDesk-2.1.0-linux-x86_64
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
1. Download [`RaguDesk-2.1.0-Windows-x64-Setup.exe`](https://github.com/ogamireii1993-source/ragudesk/releases/latest).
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
- `./build/ragudesk` — Ink-Blue Native Overview, Host Studio, WAN Relay, Transfers & Settings GUI (GTK4; install to `~/.local` via `make install`).
- `./build/ragudesk-host` — Headless CLI Host (`--probe`, `--pin`, `--fps`, `--bitrate`, `--codec`, `--res WxH`).
- `./build/ragudesk-client <host_ip>` — Native Linux Viewer (SDL3 + FFmpeg, built automatically when `sdl3` is installed).
- `./build/test_encoder_cascade --bench` — Headless 1080p60 NVENC / VAAPI / CPU encoder stress benchmark.
- `bash scripts/package_linux.sh` — Builds the distributable `.tar.gz` archive in `dist/`.

#### Linux Support Matrix

| Area | Status | Notes |
|---|---|---|
| **AMD / Intel GPUs (`VAAPI DMA-BUF` & `Vulkan Video`)** | **Validated** | `AUTO` 4:2:0 uses native VAAPI DMA-BUF zero-copy (`scale_vaapi`) to avoid 3D GFX contention (`82–91 FPS` under 99% GPU load, `~2.9 ms` idle), alongside async-compute Vulkan Video (`disable_queues=graphics`) with self-probing color fidelity. |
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
pwsh -File scripts/build_windows.ps1 -Version 2.1.0 -Installer
pwsh -File scripts/windows/smoke_test_windows.ps1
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

## Changelog & Known Issues (v2.1.0)

See [CHANGELOG_v2.0.md](CHANGELOG_v2.0.md) for full v2.1.0 / v2.0.0 benchmarks and architecture notes.

### Highlights in v2.1.0 & v2.0.0
- **Ink-Blue / Mint / Lavender UI + Multi-Block FEC, PipeWire 6-Buf DMA-BUF & Video Hardening**: Unified native workspace & dual-display brand identity across Linux/macOS/Windows, 6-surface DMA-BUF PipeWire capture from frame 1, Linux 200 µs pacing, ordered `DecodeQueue` & `MouseMotionOrder`, multi-block RS-FEC (>64 frags), macOS `CVPixelBuffer` zero-copy + Metal HDR/SDR tagging, Windows `win_video_pixels.hpp`, and 4 new test suites (`test_decode_queue`, `test_pipewire_frames`, `test_video_motion`, `test_win_pixels`).
- **VAAPI DMA-BUF Gaming & Color Fidelity**: VAAPI DMA-BUF zero-copy prioritized in `AUTO` 4:2:0 to avoid 3D GFX contention during gaming, Vulkan Video async compute (`disable_queues=graphics`), runtime self-probing `R <-> B` color fix, ABR 12%/2s hysteresis, and XWayland cursor throttling.
- **Vulkan Video Hardware Pipeline + PipeWire DMA-BUF**: Native `h264_vulkan` / `hevc_vulkan` / `av1_vulkan` encoding/decoding, zero-dependency GPU probe (`--probe`), Reed-Solomon `GF(2^8)` FEC, Hybrid ABR, Opus 48 kHz + PLC + Mic Passthrough (`Ctrl+Alt+V`), AV1 / 4:4:4 / 10-bit HDR10 Metal EDR, Stream Presets, live RBAC guest co-op permissions, interactive `--probe` UI, and Zero-Knowledge WAN Relay (`ragudesk-relay`) with embedded STUN + P2P UDP hole-punching (`docker-compose.relay.yml` / `ragudesk-relay.service`).
- **Windows x64 Stabilization (Beta)**: Fixed `WinMfEncoder` bitrate/rate-control/AV1 OBU scanning/10-bit `P010` fallback, Virtual Display Driver detection, `--probe`, WAN relay + Opus + FEC parity, and automated `test_win_smoke` (`CTest`).
- **Native Windows x64 Port (Beta)**: Pure Win32 + Direct2D Coral-Obsidian launcher, DXGI Desktop Duplication capture, D3D11 NV12 viewer shader, Media Foundation hardware encoding/decoding (`NVENC`/`AMF`/`QSV`), WASAPI audio, native Direct2D PIN/text fields (fixing unusable GDI edit inputs), high-FPS `timeBeginPeriod(1)` pacing, non-blocking input-first event loop, and standalone Inno Setup x64 installer with bundled **ViGEmBus** (`v1.22.0`), **usbip-win2** (`v0.9.8.1`), and static-CRT `ViGEmClient.dll`.
- **Movable & Collapsible Favicon HUD (`Ctrl+Alt+H` / `Ctrl+Opt+H`) + Windows Immersive Mode (`Ctrl+Alt+I`)**: Drag the floating HUD pill anywhere across **Linux (SDL3)**, **macOS (Metal)**, and **Windows (D3D11)**, collapse/expand it into a floating favicon bubble, and open live latency sparklines with `Ctrl+Alt+O`.
- **Full DualSense, DualShock 4 & Xbox Gamepad Passthrough**: Complete USB/BT HID descriptor replication (`RGF1` Feature Reports `0x05`/`0x09`/`0x20`), 4-channel 48 kHz IMA-ADPCM voice-coil haptics, Adaptive Triggers, gyro/accel IMU, touchpad, and lightbar/LEDs across macOS, Linux (`/dev/uhid`), and Windows.

### Windows Beta — Known Issues (Not Yet Production-Ready)
- **Pending real-hardware validation on latest Windows patches**: v2.0 stabilization (`test_win_smoke`, VDD detection, `WinMfEncoder` fixes, `--probe`, WAN relay) plus DualSense 4-channel WASAPI HD Haptics and Immersive Mode (`Ctrl+Alt+I`) still require physical Windows hardware QA via `scripts/windows/smoke_test_windows.ps1`.
- **Workaround for Gyro → Left Stick or missing triggers in Steam**: Disable **Steam Input** per game on the Linux host (`Properties → Controller → Disable Steam Input`) so Steam does not convert the virtual DualSense into Xbox 360 (`xinput`).

📖 [v2.0.0 Changelog](CHANGELOG_v2.0.md) · [Self-Hosted Relay Guide](docs/RELAY_SELFHOST.md) · [Previous v1.3.0 Release Notes (EN)](docs/posts/v1.3.0-launch-en.md) · [Notas v1.3.0 (ES)](docs/posts/v1.3.0-launch-es.md)

---

## Support RaguDesk

If **RaguDesk** helps your workflow across macOS, Linux, or Windows, consider buying a coffee on **Ko-fi** to keep the project **100% free, ad-free, and open-source**:

<div align="center">

[![Support RaguDesk on Ko-fi](https://img.shields.io/badge/Buy%20me%20a%20coffee%20on-Ko--fi%20(ragudesk)-EF4444?style=for-the-badge&logo=ko-fi&logoColor=white)](https://ko-fi.com/ragudesk)

**[https://ko-fi.com/ragudesk](https://ko-fi.com/ragudesk)**

</div>

---

## Roadmap

- [x] Portable E2EE C++20 engine (X25519 + ChaCha20-Poly1305), ordered `DecodeQueue` & multi-block FEC UDP transport
- [x] Ink-Blue / Mint / Lavender Workspace UI across Linux (GTK4), macOS (Cocoa + Metal EDR) & Windows (Direct2D Beta)
- [x] Native VAAPI DMA-BUF Zero-Copy + Vulkan Video Async Compute & 6-buffer PipeWire DMA-BUF instant start
- [x] Opus 48 kHz + PLC + Bidir Mic, GF(2^8) Reed-Solomon FEC, Hybrid ABR & Zero-Knowledge WAN Relay (`ragudesk-relay`)
- [x] Dedicated Linux VKMS virtual monitor with exact CVT-RBv2 timings & `picom` sync
- [x] Native Linux Wayland host support (PipeWire DMA-BUF + `xdg-desktop-portal` + `/dev/uinput` + `wl-clipboard`)
- [x] Full Sony DualSense passthrough (Adaptive Triggers, 4ch HD Haptics, IMU & Touchpad) + `ViGEmBus` / `USB/IP`
- [x] Windows 10/11 `x64` Stabilization (Direct2D Split Hub, `WinMfEncoder` fixes, VDD discovery, Immersive Mode — **Beta**)
- [ ] Stabilize Windows x64 client & host (verify triggers/haptics, Immersive Mode & driver UX on real hardware)
- [ ] Windows Virtual Monitor Driver (IDD) for headless & aspect-matched Windows host sessions

---

<div align="center">
<sub>Crafted in C++20, Metal, Direct3D 11 &amp; GTK4 · <a href="LICENSE">MIT License</a> · <a href="README.es.md">Leer en Español</a></sub>
</div>
