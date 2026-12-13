# RaguDesk v2.x Changelog

## v2.1.0 — Ink-Blue Native UI, PipeWire 6-Buf DMA-BUF, Multi-Block FEC & Cross-Platform Hardening
- **Ink-Blue / Mint / Lavender UI & Dual-Display Brand Identity (`gtk_theme.hpp`, `mac_theme.hpp`, `mac_controls.*`, `win_style.hpp`, `assets/ragudesk-icon.*`)**:
  - Redesigned Overview, Host Studio, WAN Relay, Transfers, and Settings across Linux (GTK4), macOS (Cocoa/Metal), and Windows (Direct2D Beta), surfacing local sharing, Quick Connect, and device latency sparklines on the first screen alongside the dual-screen vector icon and discovery artwork (`assets/devices/discovery.*`).
- **Multi-Block Reed-Solomon FEC, Ordered `DecodeQueue` & Clean Handover**:
  - `VideoReassembler` and `AdaptiveBitrateController` (`core/video_transport.*`, `core/congestion.*`) split >64-fragment frames across balanced FEC blocks, buffer up to 6 out-of-order frames, bound burst NACK retries, smooth sparse-traffic ABR feedback (16-packet minimum window), and add `DecodeQueue` (`core/decode_queue.hpp`) for macOS & Windows.
  - `HostEngine` (`core/host_engine.*`, `core/session.*`) performs authenticated display handover (`AuthenticatedDisplays`) so rejected attempts never disrupt active LAN/WAN sessions.
- **PipeWire 6-Buffer Instant Start & Linux 200 µs Video Pacing**:
  - `WaylandScreenCapture` negotiates a 6-surface DMA-BUF pool from frame 1, eliminates GPU->CPU readback stalling on the PipeWire thread, and pairs with `200 µs` host video-loop wakeup margin (~9× lower spin CPU usage).
  - Updated libx264 GOP/AQ/deblocking tuning (`2s` GOP, `superfast` at `<=60 FPS` / `ultrafast` >60 FPS), aligned SDR color reporting in `FFmpegVideoEncoder`, and unified SDL3/FFmpeg decoder recovery (`platform/linux/ffmpeg_decoder.*`, `platform/linux/sdl3_client.cpp`).
- **macOS, Windows & Ordered Mouse Input Hardening**:
  - Direct zero-copy `CVPixelBuffer` capture forwarding + per-frame Metal HDR10/SDR tagging (`mac_host.mm`, `mac_videotoolbox.mm`, `mac_metal_view.mm`) and reliable AppKit disconnect teardown (`mac_client_window.mm`).
  - Shared BT.709 NV12/P010 converter (`platform/windows/win_video_pixels.hpp`), safe D3D11 plane uploads (`win_d3d11_client.cpp`), and `MouseMotionOrder` (`core/mouse_input.hpp`) with focus-loss mouse button release across Linux, macOS, and Windows.
- **Expanded Verification Suite**:
  - Added `test_decode_queue`, `test_pipewire_frames`, `test_video_motion`, and `test_win_pixels` to `Makefile`, `CMakeLists.txt`, `.github/workflows/ci.yml`, and `.github/workflows/release.yml`.

## Highlights
- **Dual-Mode Split Hub 2.0 UI (Linux GTK4, macOS Cocoa/Metal & Windows Direct2D Beta)**:
  - Complete Obsidian-Coral 2.0 interface redesign across all three desktop platforms with top navigation (`Split Hub`, `Host Studio`, `WAN Relay`, `Transfers`, `Settings`), unified Split Hub showing live Host card + Remote Machines side-by-side, 1-click quality presets (`Gaming 120`, `Desktop 4:4:4`, `4K HDR`, `WAN Saver`), individual PIN keycaps, and live telemetry sparklines.
- **3D Gaming GPU Load Stability & Bit-Exact Color Fidelity (Linux Wayland/X11)**:
  - Prioritized native **VAAPI DMA-BUF zero-copy** (`DRM_PRIME -> VAAPI -> scale_vaapi -> h264_vaapi / hevc_vaapi`) in `AUTO` mode for 4:2:0 on AMD/Intel GPUs, sustaining **`82–91 FPS` (`~11–12 ms`) under 99% 3D gaming GPU load** and **`~2.9 ms`** idle by bypassing 3D GFX compute-ring contention.
  - Configured Vulkan Video with async-compute priority (`disable_queues=graphics`) and single-push `libplacebo` zero-copy conversion.
  - Added runtime self-probing **`probe_libplacebo_vulkan_rb_swapped`** and zero-copy `.bgra` hook + corrected PipeWire `SPA_VIDEO_FORMAT_* -> DRM_FORMAT_*` mapping, eliminating any `R <-> B` channel swap on Vulkan/VAAPI streams.
  - Fixed `HostEngine` codec fallback per-frame re-init loop (`cur_codec = cfg.video_codec`) + 5-failure auto-recovery, ABR HW encoder reopen hysteresis (12% delta / 2s cooldown), and XWayland cursor `XQueryTree` throttling (2 Hz).
- **Vulkan Video Pipeline (Linux Encode + Decode + DMA-BUF Zero-Copy Probe)**:
  - Added native FFmpeg `h264_vulkan`, `hevc_vulkan`, and `av1_vulkan` encoding alongside Vulkan Video hardware decoding (`Vulkan Video -> VAAPI -> NVDEC -> CPU`) and SDL3 Vulkan renderer preference.
  - Self-contained runtime `dlopen("libvulkan.so.1")` GPU selector (`core/vulkan_dmabuf.*`) automatically skips software `llvmpipe` and prefers discrete/integrated GPUs.
  - PipeWire `SPA_DATA_DmaBuf` zero-copy capture negotiation + `av_hwframe_map` DRM PRIME -> Vulkan zero-copy path with automatic CPU fallback.
  - Measured 1080p60 loopback on **AMD Radeon RX 6700 XT (RADV NAVI22)**: `hevc_vulkan` `5.98ms` enc / `2.56ms` dec (**`117.19 effective FPS`**), `h264_vulkan` `6.19ms` enc / `2.38ms` dec (**`116.78 effective FPS`**); full Wayland 1636x1024 capture+encode+decode pipeline `7.02ms` (`hevc_vulkan`) / `8.98ms` (`h264_vulkan`).
- **GF(2^8) Reed-Solomon FEC & Hybrid Delay/Loss Adaptive Bitrate (ABR)**:
  - Pure C++20 systematic Cauchy Reed-Solomon erasure coding (`core/fec.*`, `k <= 64`, `m <= 16`) recovering burst packet loss in `<0.21ms` without NACK round-trips (`UDP_VIDEO_FEC`).
  - Hybrid congestion controller (`core/congestion.*`) combining EWMA baseline RTT queuing delay and packet-loss feedback with live `set_bitrate()` adaptation without restarting encoders.
- **Opus 48 kHz Audio + Packet Loss Concealment + Bidirectional Mic + Mute Host Speakers**:
  - Low-delay stereo Opus audio (`platform/common/opus_codec.*`, ~13% bandwidth vs PCM16 at `44.9 dB` SNR) + up to 3-frame PLC seamlessly concealing jitter/drops.
  - Bidirectional Client -> Host microphone passthrough (`UDP_MIC_AUDIO`) via PulseAudio virtual mic (`ragudesk_virtual_mic`) with `Ctrl+Alt+V` live hotkey.
  - Automatic Mute Host Physical Speakers on Linux (temporary null-sink routing) and Windows (WASAPI `IAudioEndpointVolume`) with guaranteed restoration on disconnect/exit.
- **Next-Gen Color, Presets & RBAC Permissions**:
  - Stream Presets (`Desktop 4:4:4`, `Gaming ULL 120fps`, `Cinema 4K HDR`, `WAN Saver Opus+FEC`).
  - AV1 / YUV 4:4:4 / 10-bit P010 HDR10 across Linux, macOS (`VideoToolbox` AV1 `av1C` for M3+, `P010` BT.2020 ST.2084 -> `RGBA16Float` Metal EDR), and Windows Media Foundation.
  - Live per-session client permission mask (`kPermInput`, `kPermClipboard`, `kPermFiles`, `kPermAudio`, `kPermMic`, `kPermGamepad`, plus `Full Access` and `Guest Gamepad-Only` quick toggles).
  - Live `Ctrl+Alt+O` telemetry overlay (pipeline, capture/encode/RTT/jitter/decode latency, loss, FEC recoveries, ABR Mbps, Opus/Mic state) and `Ctrl+Alt+1..4` multi-monitor switching.
- **Zero-Knowledge WAN Relay (`ragudesk-relay`) & RFC 5389 STUN**:
  - Self-hostable C++20 relay server (`relay/relay_main.cpp`, `Dockerfile.relay`) + STUN NAT probe (`core/stun.*`) routing opaque E2EE TCP/UDP streams by Remote ID without ever seeing keys or media.
