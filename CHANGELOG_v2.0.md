# RaguDesk v2.0.0 Changelog

## Highlights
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
