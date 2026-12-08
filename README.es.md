<div align="center">

<img src="docs/images/banner.png" alt="RaguDesk v2.0.0 — Escritorio Remoto Nativo de Latencia Ultrabaja" width="100%" />

<br/><br/>

[English](README.md) · **Español**

<br/>

[![Release](https://img.shields.io/github/v/release/ogamireii1993-source/ragudesk?style=flat-square&color=EF4444&label=Release)](https://github.com/ogamireii1993-source/ragudesk/releases/latest)
[![Version 2.0](https://img.shields.io/badge/Version-2.0.0%20Vulkan-E9534F?style=flat-square&logo=vulkan&logoColor=white)](CHANGELOG_v2.0.md)
[![macOS Universal DMG](https://img.shields.io/badge/macOS-Universal%20.dmg-22C55E?style=flat-square&logo=apple&logoColor=white)](https://github.com/ogamireii1993-source/ragudesk/releases/latest)
[![Linux Packages](https://img.shields.io/badge/Linux-.AppImage%20%7C%20.deb%20%7C%20.rpm%20%7C%20Arch-22C55E?style=flat-square&logo=linux&logoColor=white)](https://github.com/ogamireii1993-source/ragudesk/releases/latest)
[![Windows x64 Beta](https://img.shields.io/badge/Windows-x64%20Beta%20(Con%20errores)-F59E0B?style=flat-square&logo=windows&logoColor=white)](#windows-beta-errores-conocidos)
[![Apoyar en Ko-fi](https://img.shields.io/badge/Apoyar-Ko--fi-EF4444?style=flat-square&logo=ko-fi&logoColor=white)](https://ko-fi.com/ragudesk)
[![License: MIT](https://img.shields.io/badge/License-MIT-1B202A?style=flat-square)](LICENSE)

**Escritorio remoto nativo y streaming de juegos escrito 100% desde cero en C++20 y Objective-C++ — cero Electron, cero WebView, cero copias CPU en renderizado — diseñado para macOS, Linux y Windows x64 (Beta) a 60–120 FPS.**

[Descargar macOS `.dmg`](https://github.com/ogamireii1993-source/ragudesk/releases/latest) · [Descargar Linux (`.AppImage` / `.deb` / `.rpm` / Arch)](https://github.com/ogamireii1993-source/ragudesk/releases/latest) · [Descargar Windows `.exe` (Beta)](https://github.com/ogamireii1993-source/ragudesk/releases/latest) · [Apoyar en Ko-fi](https://ko-fi.com/ragudesk) · [Arquitectura](#arquitectura)

</div>

---

## Demo en vivo (1080p 60 FPS)

https://github.com/user-attachments/assets/8c942fa4-8246-41ee-bed3-626ddd5a6052

<div align="center">
<sub><b>Demo real en LAN (macOS Metal → Linux Wayland PipeWire + VAAPI):</b> Launcher, Host Linux a 60 FPS, cambio en vivo a pantalla virtual <code>4K UHD</code>, Modo Juego en Overwatch con audio real, burbuja flotante Favicon HUD de <code>42×42</code>, File Manager E2EE y ajustes DualSense <code>/dev/uhid</code>. <a href="https://github.com/ogamireii1993-source/ragudesk/releases/download/v1.3.0/RaguDesk-v1.3.0-Promo.mp4">Descargar MP4 1080p60 bitrate completo (24.2 MB)</a>.</sub>
</div>

---

## Descargas (Releases)

<img src="docs/images/platforms.png" alt="Disponibilidad por plataforma en RaguDesk v2.0.0" width="100%" />

| Plataforma | Paquete | Estado | Notas |
|---|---|---|---|
| **macOS 12+** (Apple Silicon e Intel) | `RaguDesk-2.0.0-macOS-universal.dmg` | **Disponible** | Arrastra `RaguDesk.app` a `Applications`. Si macOS advierte por firma ad-hoc local en el primer arranque, ejecuta `xattr -cr /Applications/RaguDesk.app`. |
| **Linux — Universal `.AppImage`** (`x86_64`) | `RaguDesk-2.0.0-linux-x86_64.AppImage` | **Disponible** | Funciona en **cualquier distro moderna** (incluye `ragudesk`, `ragudesk-host`, `ragudesk-client` con SDL3 estático, `ragudesk-relay` y FFmpeg sin conflictos de SONAME). |
| **Linux — Ubuntu / Debian / Mint** | `RaguDesk-2.0.0-{ubuntu24.04,ubuntu26.04,ubuntu26.10,debian13}-amd64.deb` | **Disponible** | Elige el de tu versión (o usa `.AppImage` en otras): `sudo apt install ./RaguDesk-2.0.0-ubuntu26.04-amd64.deb` (incluye reglas `udev` + `ragudesk`, `ragudesk-host` y `ragudesk-client`). |
| **Linux — Fedora 43 / 44 / 45** | `RaguDesk-2.0.0-fc{43,44,45}-x86_64.rpm` | **Disponible** | `sudo dnf install ./RaguDesk-2.0.0-fc44-x86_64.rpm` (incluye `ragudesk`, `ragudesk-host` y `ragudesk-client` SDL3, emparejado al SONAME `libavcodec` de cada Fedora). |
| **Linux — Arch / CachyOS / RaguOS** | `RaguDesk-2.0.0-arch-x86_64.pkg.tar.zst` | **Disponible** | `sudo pacman -U ./RaguDesk-2.0.0-arch-x86_64.pkg.tar.zst` (incluye `ragudesk`, `ragudesk-host` y `ragudesk-client` SDL3). |
| **Linux — Portable** (`x86_64`) | `RaguDesk-2.0.0-linux-x86_64.tar.gz` | **Disponible** | Descomprime y ejecuta `./install.sh` (incluye `ragudesk`, `ragudesk-host` y `ragudesk-client`). |
| **Windows 10 / 11** (`x64`) | `RaguDesk-2.0.0-Windows-x64-Setup.exe` | **Beta · Con errores** | Instalador nativo Win32 + Direct2D / DXGI / D3D11 / Media Foundation con `usbip-win2` y `ViGEmBus` incluidos (`--probe`, VDD, relay WAN, `test_win_smoke`). **Todavía en pruebas en hardware físico.** |

> [!WARNING]
> **Estado Beta de Windows x64 — Todavía tiene errores:** La compilación para Windows (`RaguDesk-2.0.0-Windows-x64-Setup.exe`) añade estabilización de `WinMfEncoder`, detección VDD, `--probe`, relay WAN y smoke-tests `test_win_smoke`, junto a gatillos adaptativos / háptica HD 4ch y Modo Inmersivo (`Ctrl+Alt+I`), pero **todavía requiere validación completa en una PC física con Windows**.

> Descarga siempre la última compilación verificada en **[GitHub Releases](https://github.com/ogamireii1993-source/ragudesk/releases/latest)**.

---

## Interfaz RaguOS Coral-Obsidian 2.0 — Dual-Mode Split Hub

<div align="center">
<img src="docs/images/macos-ui.png" alt="RaguDesk v2.0.0 Dual-Mode Split Hub en macOS Cocoa y Metal" width="92%" />
<br/>
<sub><b>RaguDesk 2.0 Dual-Mode Split Hub en macOS (Cocoa + Metal + VideoToolbox):</b> Nuevo diseño unificado con tarjeta Host en vivo (miniatura, Remote ID, keycaps de PIN, presets <code>Gaming 120</code>, <code>Desktop 4:4:4</code>, <code>4K HDR</code>, <code>WAN Saver</code>) junto a los equipos remotos, Wake-on-LAN, Quick Connect y pestañas dedicadas <i>Host Studio</i>, <i>WAN Relay</i>, <i>Transfers</i> y <i>Settings</i>.</sub>
<br/><br/>
<img src="docs/images/macos-stream-ui.png" alt="RaguDesk v2.0.0 Sesión en Vivo con HUD Metal y Centro de Control" width="92%" />
<br/>
<sub><b>HUD y Centro de Control en sesión activa (macOS Metal ← Linux Wayland <code>h264_vaapi</code>):</b> Píldora flotante de telemetría (<code>60 FPS · 2.1 ms · 1636×1024 · h264_vaapi</code>), encode real de <code>3.6 ms</code>, cambio en vivo de bitrate/FPS/códec (<code>H.264 HW</code> / <code>HEVC HW</code> / <code>AV1 HW</code>), selector <code>HDMI-A-1 (1636×1024)</code>, Modo Juego, swap Cmd↔Ctrl y Modo Privacidad.</sub>
<br/><br/>
<img src="docs/images/linux-host-ui.png" alt="RaguDesk v2.0.0 Linux Host GTK4 Dual-Mode Split Hub" width="92%" />
<br/>
<sub><b>RaguDesk 2.0 Dual-Mode Split Hub en Linux (GTK4 — Wayland PipeWire DMA-BUF + VAAPI/Vulkan):</b> Pipeline host en tiempo real (<code>PipeWire -&gt; DMA-BUF -&gt; GPU -&gt; Opus 48k</code>) transmitiendo a <code>60 FPS · 3.8 ms · 60.0 Mbps</code> con keycaps individuales de PIN, badge de encoder hardware, presets rápidos y barra inferior X25519 + ChaCha20 + RS-FEC.</sub>
<br/><br/>
<img src="docs/images/game-mode-overwatch.jpg" alt="RaguDesk Modo Juego transmitiendo Overwatch a 60 FPS y 2.9 ms desde Linux Wayland a macOS" width="92%" />
<br/>
<sub><b>Modo Juego en acción (<code>60 FPS · 2.9 ms · 1636×1024</code> — Overwatch en Steam Proton bajo Linux Wayland/PipeWire + VAAPI DMA-BUF → macOS Metal):</b> Passthrough USB por kernel de teclado y ratón con soporte automático de foco <code>WM_TAKE_FOCUS</code> y captura relativa sin aceleración.</sub>
</div>

### Novedades en v2.0.0

- **Interfaz Dual-Mode Split Hub 2.0 (Linux GTK4, macOS Cocoa/Metal y Windows Direct2D Beta)**: Rediseño completo que reemplaza el layout clásico de 3 columnas por un **Split Hub** unificado (Host + Máquinas Remotas simultáneos), vistas dedicadas **Host Studio**, **WAN Relay**, **Transfers** y **Settings**, presets de 1 clic (`Gaming 120`, `Desktop 4:4:4`, `4K HDR`, `WAN Saver`) y sparklines en tiempo real.
- **VAAPI DMA-BUF Zero-Copy (`AUTO` 4:2:0) + Vulkan Video Async Compute y Fidelidad de Color**: `DRM_PRIME -> VAAPI -> scale_vaapi` zero-copy priorizado en `AUTO` para 4:2:0 en GPUs AMD/Intel (sostiene **`82–91 FPS` bajo 99% de carga GPU 3D**, `~2.9 ms` en reposo, sin contención en el anillo GFX), **Vulkan Video** en cola async-compute (`disable_queues=graphics` + `libplacebo` single-push), autodiagnóstico en runtime de intercambio `R ↔ B` para colores bit-exactos y corrección de bucle/re-init de códecs e histéresis ABR. Ver [CHANGELOG_v2.0.md](CHANGELOG_v2.0.md).
- **Opus 48 kHz + PLC + Micrófono Bidireccional + Silenciado de Host**: Audio estéreo Opus con ocultación de pérdida de paquetes (PLC), micrófono virtual en host (`Ctrl+Alt+V`) y silencio automático de altavoces físicos en Linux/Windows.
- **Reed-Solomon FEC `GF(2^8)` + ABR Híbrido**: Recuperación instantánea ante pérdidas (`UDP_VIDEO_FEC`) + control de bitrate dinámico (`2–150 Mbps`) con histéresis del 12%/2s y overlay de telemetría `Ctrl+Alt+O` con sparkline de latencia.
- **AV1, YUV 4:4:4 y HDR 10-bit (Metal EDR)**: Decodificación AV1 M3+ en macOS, modo nitidez escritorio `4:4:4`, renderizado HDR10 `P010 -> RGBA16Float` Metal EDR y permisos RBAC por cliente (`Guest Gamepad-Only` / `Full Access`).
- **Relay WAN Zero-Knowledge (`ragudesk-relay`) + STUN y P2P Hole-Punching**: Servidor auto-hospedable con reflector STUN RFC 5389 embebido, hole-punching UDP simultáneo y fallback automático CGNAT E2EE (`docker-compose.relay.yml`, `packaging/linux/ragudesk-relay.service`, [docs/RELAY_SELFHOST.md](docs/RELAY_SELFHOST.md)) + cambio de monitor `Ctrl+Alt+1..4`.

### Características clave

- **60–144 FPS reales con latencia ultrabaja**:
  - **macOS**: Renderizado **Metal** directo desde `CVPixelBuffer` (`NV12`, `32BGRA 4:4:4`, `P010 HDR10` -> `RGBA16Float` EDR, **cero copias CPU**) + **VideoToolbox** (`H.264` / `HEVC Main10` / `AV1` M3+).
  - **Linux**: Cascada automática GPU/SW — **AMD/Intel `VAAPI` DMA-BUF Zero-Copy** (predeterminado en `AUTO` 4:2:0, cero caídas en juegos 3D) y **Vulkan Video Async Compute** (`h264_vulkan` / `hevc_vulkan` / `av1_vulkan`) + **NVIDIA `NVENC`** → fallback **`libx264` / `libopenh264`** + diagnóstico `ragudesk-host --probe`, sobre **X11 MIT-SHM** o **Wayland nativo (`PipeWire DMA-BUF` + `xdg-desktop-portal`)** con escalado fraccional 125%/150%, multimonitor (`Ctrl+Alt+1..4`), **GTK4** y **SDL3 Vulkan**.
  - **Windows x64 (Beta — Con errores)**: Launcher nativo **Win32 + Direct2D** Dual-Mode Split Hub sin WebView, captura **DXGI Desktop Duplication**, cliente **D3D11** NV12 + FEC, códecs hardware **Media Foundation** H.264/HEVC/AV1 (`NVENC` / `AMD AMF` / `Intel QSV`) y audio/háptica **WASAPI**.
- **Passthrough completo de DualSense y mandos (USB y Bluetooth)**:
  - Preserva funciones nativas de **Sony DualSense y DualSense Edge**: **gatillos adaptativos**, **háptica HD de 4 canales a 48 kHz** (`IMA-ADPCM 4ch`), **giroscopio/acelerómetro (IMU)**, **touchpad**, LEDs y barra de luz — además de **DualShock 4** y **Xbox 360** (`ViGEmBus` / `uinput`).
  - Usa **`IOHIDManager` + CoreAudio AUHAL** (macOS), **`/dev/uhid` + sink virtual 4ch PipeWire/PulseAudio** (Linux) y **Raw HID + WASAPI 4ch + XInput + `usbip-win2`/`ViGEmBus`** (Windows).
  - > **Consejo en Steam (ej. Overwatch 2 / Devil May Cry 5):** Si Steam convierte el DualSense virtual en Xbox 360 (bloqueando gatillos/háptica nativa) o mapea el giroscopio al stick izquierdo, ve en Steam a **Propiedades del juego → Mando → Desactivar Steam Input** (o desactiva el **Giroscopio** en el perfil del juego).
- **HUD flotante colapsable a favicon (`Ctrl+Alt+H`) en macOS, Linux y Windows + Modo Inmersivo estilo Parsec (`Ctrl+Alt+I`, Windows)**:
  - **HUD Flotante con Favicon (macOS, Linux SDL3 y Windows)**: Arrástralo a cualquier borde de la pantalla, comprímelo a una **burbuja flotante de 42×42 con el favicon de RaguDesk** (`Ctrl+Alt+H` o clic en favicon / `—`, ideal al jugar) y cambia a pantalla completa con `F11` / `Ctrl+Alt+F` / `Ctrl+Alt+Enter`.
  - **Modo Inmersivo en Windows (`Ctrl+Alt+I` o botón en HUD / Settings)**: Hook `WH_KEYBOARD_LL` que envía `Alt+Tab`, `Alt+Shift+Tab`, tecla `Win` / `Win+*` (`Win+Tab`, `Win+D`, `Win+E`, `Win+R`, `Win+1..9`), `Alt+F4`, `Alt+Esc`, `Ctrl+Esc`, `Alt+Space` y `PrintScreen` directo al PC remoto, manteniendo locales los atajos de RaguDesk (`Ctrl+Alt+*`, `F11`) y `Ctrl+Shift+Esc`.
- **Dual-Mode Split Hub 2.0**: Remote ID (`RD-XXXX-XXXX`), miniaturas de pantalla en vivo por dispositivo, **Wake-on-LAN (`Wake PC`)**, vistas **Host Studio**, **WAN Relay / USB-IP**, **Transfers** y **Settings**, Quick Connect, emparejamiento 1-Click con revocación individual de clientes, autostart `systemd --user`, cifrado **X25519 + ChaCha20-Poly1305** y File Transfers verificados con **SHA-256**.
- **Wayland nativo y monitor virtual VKMS en Linux**: Autodetección Wayland/X11 (`PipeWire + Portal` con `restore_token` y fallback `/dev/uinput`), además de monitor virtual dedicado en X11 con modelines **VESA CVT-RBv2** exactos y resincronización `picom`.

---

## Arquitectura

<img src="docs/images/architecture.png" alt="Arquitectura zero-copy de RaguDesk v2.0.0" width="100%" />

```text
ragudesk/
├── core/                      # Motor C++20 portable (0 dependencias externas)
│   ├── crypto.*               # X25519, ChaCha20-Poly1305, SHA-256, HMAC-SHA256
│   ├── session.*              # Handshake, canal TCP seguro, file manager + SHA-256
│   ├── video_transport.*      # Fragmentación UDP MTU<=1280, NACK <3ms y PLI
│   ├── fec.*                  # Reed-Solomon GF(2^8) forward error correction
│   ├── congestion.*           # Controlador ABR híbrido por delay EWMA + pérdida (2–150 Mbps)
│   ├── stun.* / relay.*       # Reflector STUN RFC 5389, hole-punching P2P y relay CGNAT
│   ├── audio_codec.*          # Códecs Opus y IMA-ADPCM 48 kHz estéreo / 4 canales
│   ├── gamepad_protocol.hpp   # Protocolo de mandos, feedback y háptica 4ch
│   ├── dualsense_hid.hpp      # Descriptor USB DualSense 273B, BT<->USB y CRC-32
│   ├── usbip_tunnel.*         # Túnel USB/IP multiplexado por TCP y servidor DualSense
│   ├── trust_store.*          # PIN persistente, tokens, Remote ID y miniaturas BMP
│   ├── discovery.*            # Beacon auto-descubrimiento LAN (UDP 47988) y Wake-on-LAN
│   └── host_engine.*          # Loop captura->encode->UDP, ABR, RBAC y mandos
├── docs/
│   ├── images/                # Banners, arquitectura y capturas v2.0.0
│   └── posts/                 # Notas de lanzamiento (ES / EN)
├── relay/                     # Binario standalone ragudesk-relay y configs Docker/systemd
├── platform/
│   ├── linux/                 # X11 MIT-SHM, Wayland PipeWire/Portal + uinput, UHID/4ch, GTK4, SDL3
│   ├── macos/                 # Shader Metal NV12, VideoToolbox, AudioToolbox, IOHID DualSense, Cocoa
│   └── windows/               # Win32 + Direct2D, DXGI, D3D11 NV12, MF HW, WASAPI 4ch, Raw HID/ViGEm
├── scripts/
│   ├── build_macos.sh         # Compila RaguDesk.app universal (--universal --dmg --install)
│   ├── build_windows.ps1      # Compila MSVC + CTest y empaqueta instalador Inno Setup x64
│   ├── windows/ragudesk.iss   # Instalador Windows (incluye usbip-win2 y ViGEmBus WHQL)
│   ├── package_linux.sh       # Empaqueta dist/RaguDesk-<ver>-linux-x86_64.tar.gz
│   ├── setup_virtual_display.sh
│   ├── setup_wayland_uinput.sh
│   └── install_linux_service.sh
└── tests/                     # Tests criptográficos, transporte, DualSense/USB-IP y Wayland
```

---

## Instalación rápida

### macOS (`RaguDesk.app` desde `.dmg`)
1. Descarga `RaguDesk-2.0.0-macOS-universal.dmg` desde [GitHub Releases](https://github.com/ogamireii1993-source/ragudesk/releases/latest).
2. Abre el `.dmg` y arrastra **RaguDesk** a `Applications`.
3. Si macOS muestra advertencia por firma ad-hoc local en el primer arranque:
   ```bash
   xattr -cr /Applications/RaguDesk.app
   ```
4. Concede permisos de **Red local** (y **Grabación de pantalla / Accesibilidad** si usarás *Share This Mac*).

### Linux (`.AppImage` universal e instaladores nativos `.deb`, `.rpm`, `.pkg.tar.zst` y `.tar.gz`)

- **Universal (cualquier distro Linux — sin conflictos de versión de FFmpeg)**:
  ```bash
  chmod +x RaguDesk-2.0.0-linux-x86_64.AppImage
  ./RaguDesk-2.0.0-linux-x86_64.AppImage           # Abrir GUI
  ./RaguDesk-2.0.0-linux-x86_64.AppImage --probe   # Diagnóstico
  ```
- **Ubuntu / Debian / Pop!_OS / Mint** *(elige el `.deb` de tu versión: `ubuntu24.04`, `ubuntu26.04`, `ubuntu26.10` o `debian13`)*:
  ```bash
  sudo apt install ./RaguDesk-2.0.0-ubuntu26.04-amd64.deb   # o ubuntu24.04 / ubuntu26.10 / debian13
  ```
- **Fedora 43 / 44 / 45** *(elige el `.rpm` de tu versión: `fc43`, `fc44` o `fc45`)*:
  ```bash
  sudo dnf install ./RaguDesk-2.0.0-fc"$(rpm -E %fedora)"-x86_64.rpm
  ```
- **Arch Linux / CachyOS / Manjaro / RaguOS**:
  ```bash
  sudo pacman -U ./RaguDesk-2.0.0-arch-x86_64.pkg.tar.zst
  ```
- **Archivo portable `.tar.gz` (cualquier distro)**:
  ```bash
  tar -xzf RaguDesk-2.0.0-linux-x86_64.tar.gz
  cd RaguDesk-2.0.0-linux-x86_64
  ./install.sh
  ```

Todos los paquetes nativos configuran automáticamente `/usr/lib/udev/rules.d/65-ragudesk-input.rules` para `/dev/uinput`, `/dev/uhid` y DualSense raw HID. Dependencias para compilar desde código fuente en **Ubuntu, Debian, Fedora, Arch/RaguOS u openSUSE**:
```bash
sudo bash scripts/install_linux_deps.sh
make -j"$(nproc)" tests all
./build/ragudesk-host --probe   # Verifica encoders GPU, portales Wayland, monitores y permisos
```

Para habilitar permisos de **`/dev/uinput` y DualSense `/dev/uhid`** o el **Monitor Virtual X11 (VKMS)**:
```bash
sudo bash scripts/setup_wayland_uinput.sh      # Wayland uinput + DualSense /dev/uhid
sudo bash scripts/setup_virtual_display.sh     # Monitor virtual X11 VKMS
```

### Windows 10 / 11 `x64` (Beta · Con errores)
1. Descarga [`RaguDesk-2.0.0-Windows-x64-Setup.exe`](https://github.com/ogamireii1993-source/ragudesk/releases/latest).
2. Ejecuta el instalador Inno Setup — ya incluye los instaladores oficiales WHQL de **ViGEmBus** (`v1.22.0`), **usbip-win2** (`v0.9.8.1`) y `ViGEmClient.dll` (también puedes lanzarlos offline desde la pestaña **Host**).
3. Ten presente que **esta versión de Windows sigue en Beta y contiene errores conocidos**: cualquier reporte en Issues ayuda a estabilizarla.

---

## Compilar desde código fuente

### Linux
```bash
sudo bash scripts/install_linux_deps.sh
make -j"$(nproc)" tests all
./build/ragudesk
```
- `./build/ragudesk` — Interfaz Dual-Mode Split Hub 2.0 Host & Cliente (GTK4; instala en `~/.local` con `make install`).
- `./build/ragudesk-host` — Host CLI (`--probe`, `--pin`, `--fps`, `--bitrate`, `--codec`, `--res Ancho x Alto`).
- `./build/ragudesk-client <ip>` — Visor nativo SDL3 + FFmpeg (se compila automáticamente si `sdl3` está instalado).
- `./build/test_encoder_cascade --bench` — Benchmark headless 1080p@60fps para validar NVENC / VAAPI / CPU sin servidor gráfico.

#### Matriz de soporte Linux

| Área | Estado | Detalles |
|---|---|---|
| **GPU AMD / Intel (`VAAPI DMA-BUF` y `Vulkan Video`)** | **Validado** | `AUTO` 4:2:0 prioriza VAAPI DMA-BUF zero-copy (`scale_vaapi`) para evitar contención 3D GFX (`82–91 FPS` con 99% de carga GPU, `~2.9 ms` en reposo), junto a Vulkan Video Async Compute (`disable_queues=graphics`) con autodiagnóstico de fidelidad de color. |
| **GPU NVIDIA en Linux (`NVENC`)** | **Validado en Tesla T4 (Ubuntu 24.04)** | Cascada automática `h264_nvenc` / `hevc_nvenc` (NV12 en memoria de sistema) → `VAAPI` → `libx264` → `libopenh264`. Verificado 120/120 frames H.264 y HEVC en NVIDIA Tesla T4 (`580.82.07`, CUDA 13.0). Agradecemos reportes en RTX de escritorio + Wayland con `ragudesk-host --probe`. |
| **Windows NVIDIA / AMD / Intel** | **Soportado** | Media Foundation enumera MFTs hardware sin filtrar por fabricante (`NVENC`, `AMF`, `QSV`). |
| **Wayland Escalado Fraccional (125% / 150%) y Multimonitor** | **Soportado (en pruebas)** | Geometría lógica vía `zxdg_output_manager_v1`, selección correcta del `node_id` activo y mapeo combinado de monitores de distinta resolución. |
| **Portales estrictos GNOME y KDE Plasma** | **Implementado · Buscamos testers** | Consulta versiones de `RemoteDesktop`/`ScreenCast`, negocia rangos de buffers PipeWire compatibles con Mutter/KWin y cursor embebido en Wayland puro. |
| **Ubuntu / Fedora / Arch / openSUSE** | **Validado (Arch, Ubuntu 24.04 y Fedora)** | Paquetes nativos `.deb`, `.rpm` (`fc43`/`fc44`/`fc45`), `.pkg.tar.zst` y `.AppImage` universal, además de `scripts/install_linux_deps.sh` y fallback `libopenh264` en Fedora. |

### macOS (solo requiere Xcode Command Line Tools)
```bash
xcode-select --install
bash scripts/build_macos.sh --universal --dmg
```

### Windows x64 (MSVC / Visual Studio Build Tools + CMake)
```powershell
pwsh -File scripts/build_windows.ps1 -Version 2.0.0 -Installer
pwsh -File scripts/windows/smoke_test_windows.ps1
```

---

## Atajos en sesión

| Acción | Linux (SDL3) | macOS (Metal) | Windows (D3D11) |
|---|---|---|---|
| Pantalla completa | `F11` / `Ctrl+Alt+F` | `Ctrl+Opt+F` | `F11` / `Ctrl+Alt+F` / `Ctrl+Alt+Enter` |
| Modo Inmersivo (`Alt+Tab` y `Win` → Remoto) | — | — | `Ctrl+Alt+I` o botón **Immersive** en HUD |
| Comprimir / expandir píldora HUD (Favicon) | `Ctrl+Alt+H` o clic en favicon / `—` | `Ctrl+Opt+H` o clic en favicon / `—` | `Ctrl+Alt+H` o clic en favicon / `—` |
| Mover HUD flotante | Arrastrar píldora HUD o burbuja favicon | Arrastrar píldora HUD o burbuja favicon | Arrastrar píldora HUD o burbuja favicon |
| Modo Juego (Ratón relativo) | `Ctrl+Alt+G` | `Ctrl+Opt+G` (`Ctrl+Opt+Esc` salir) | `Ctrl+Alt+G` |
| Silenciar / activar audio | `Ctrl+Alt+M` | `Ctrl+Opt+M` | `Ctrl+Alt+M` |
| Cambiar monitor remoto | `Ctrl+Alt+D` | Selector en barra HUD | `Ctrl+Alt+D` |
| Desconectar sesión | `Ctrl+Alt+Q` | `Ctrl+Opt+Q` | `Ctrl+Alt+Q` |
| Enviar archivos | Arrastrar a la ventana | Arrastrar o panel **Files** | Arrastrar o **Send File** en HUD |

> En Windows los atajos requieren **Alt izquierdo** para no interferir con `AltGr` (`LCtrl+RAlt`) en teclados en español/LatAm, y **`Ctrl+Shift+Esc`** queda siempre reservado localmente como escape de emergencia.

---

<a id="windows-beta-errores-conocidos"></a>

## Registro de cambios y errores conocidos (v2.0.0)

Consulta [CHANGELOG_v2.0.md](CHANGELOG_v2.0.md) para ver los benchmarks completos y la arquitectura v2.0.

### Novedades en v2.0.0 y v1.3.0
- **Dual-Mode Split Hub 2.0 + VAAPI DMA-BUF para Gaming y Fidelidad de Color**: UI unificada Coral-Obsidian 2.0 en Linux/macOS/Windows, VAAPI DMA-BUF zero-copy (`82–91 FPS` con 99% de carga GPU), Vulkan Video async-compute (`disable_queues=graphics`), autodiagnóstico `R <-> B` para colores bit-exactos, histéresis ABR 12%/2s y throttling XWayland.
- **Motor Vulkan Video + PipeWire DMA-BUF Zero-Copy**: Codificación y decodificación nativa `h264_vulkan` / `hevc_vulkan` / `av1_vulkan`, detección GPU sin dependencias (`--probe`), FEC Reed-Solomon `GF(2^8)`, ABR híbrido, Opus 48 kHz + PLC + micrófono bidireccional (`Ctrl+Alt+V`) + silencio de altavoces del host, AV1 / 4:4:4 / HDR10 Metal EDR, presets, permisos RBAC / Guest Co-op y `ragudesk-relay` con STUN RFC 5389 embebido + P2P UDP hole-punching (`docker-compose.relay.yml` / `ragudesk-relay.service`).
- **Estabilización Windows x64 (Beta)**: Corrección de `WinMfEncoder` (bitrate dinámico, OBU AV1 y fallback HDR 10-bit), detección de Virtual Display Driver (VDD), `--probe`, paridad WAN relay + Opus + FEC y batería automatizada `test_win_smoke` (`CTest`).
- **Versión nativa para Windows x64 (Beta)**: UI Coral-Obsidian en Win32 + Direct2D sin WebView, captura DXGI, render D3D11 NV12, códecs hardware Media Foundation (`NVENC`/`AMF`/`QSV`), audio WASAPI, cuadros de texto Direct2D nativos, pacing `timeBeginPeriod(1)` e instalador Inno Setup con **ViGEmBus** (`v1.22.0`), **usbip-win2** (`v0.9.8.1`) y `ViGEmClient.dll` incluidos.
- **HUD movible y colapsable a favicon (`Ctrl+Alt+H` / `Ctrl+Opt+H`) + Modo Inmersivo (`Ctrl+Alt+I`) + Telemetría (`Ctrl+Alt+O`)**: Arrastra la barra HUD flotante en **Linux (SDL3)**, **macOS (Metal)** y **Windows (D3D11)**, comprímela a burbuja favicon y revisa sparklines en tiempo real.
- **Passthrough completo de DualSense, DualShock 4 y Xbox 360**: Descriptores reales `RGF1` (`0x05`/`0x09`/`0x20`), háptica 4ch IMA-ADPCM a 48 kHz, gatillos adaptativos, IMU y touchpad en macOS, Linux (`/dev/uhid` + sink 4ch) y Windows.

### Windows Beta — Errores conocidos (En pruebas)
- **Pendiente validación en hardware físico Windows**: Las mejoras v2.0 (`test_win_smoke`, VDD, arreglos `WinMfEncoder`, `--probe`, WAN relay) junto con el formato WASAPI 4ch, escaneo HID/WASAPI MTA y **Modo Inmersivo (`Ctrl+Alt+I`)** compilan en CI, pero aún requieren validación interactiva en hardware real con Windows mediante `scripts/windows/smoke_test_windows.ps1`.
- **Aviso si Steam Input captura el giroscopio como stick izquierdo o bloquea gatillos**: En el host Linux, abre **Steam → Propiedades del juego → Mando → Desactivar Steam Input** para evitar que Steam emule un Xbox 360 o mapee el giroscopio al stick.

📖 [Changelog v2.0.0](CHANGELOG_v2.0.md) · [Guía Relay WAN Self-Hosted](docs/RELAY_SELFHOST.md) · [Notas v1.3.0 (ES)](docs/posts/v1.3.0-launch-es.md) · [v1.3.0 Release Notes (EN)](docs/posts/v1.3.0-launch-en.md)

---

## Apoya el proyecto (Ko-fi)

Si **RaguDesk** te resulta útil entre macOS, Linux y Windows, puedes invitar un café en **Ko-fi** para mantener el proyecto **100% gratis, sin anuncios y open-source**:

<div align="center">

[![Apoyar a RaguDesk en Ko-fi](https://img.shields.io/badge/Invita%20un%20caf%C3%A9%20en-Ko--fi%20(ragudesk)-EF4444?style=for-the-badge&logo=ko-fi&logoColor=white)](https://ko-fi.com/ragudesk)

**[https://ko-fi.com/ragudesk](https://ko-fi.com/ragudesk)**

</div>

---

## Roadmap

- [x] Motor C++20 cifrado E2EE (X25519 + ChaCha20-Poly1305) y transporte UDP NACK/PLI
- [x] Interfaz Dual-Mode Split Hub 2.0 en Linux (GTK4), macOS (Cocoa + Metal EDR) y Windows (Direct2D Beta)
- [x] VAAPI DMA-BUF Zero-Copy (`82–91 FPS` bajo carga 3D) + Vulkan Video Async Compute y colores bit-exactos
- [x] Opus 48 kHz + PLC + Micrófono, FEC Reed-Solomon GF(2^8), ABR híbrido y Relay WAN Zero-Knowledge
- [x] Monitor virtual Linux VKMS con CVT-RBv2 exacto y sincronización automática de `picom`
- [x] Soporte nativo en Linux Wayland (PipeWire DMA-BUF + `xdg-desktop-portal` + `/dev/uinput` + `wl-clipboard`)
- [x] Passthrough DualSense completo (gatillos adaptativos, háptica 4ch, IMU, touchpad) + `ViGEmBus` / `USB/IP`
- [x] Estabilización Windows 10/11 `x64` (Direct2D Split Hub, arreglos `WinMfEncoder`, VDD, Modo Inmersivo — **Beta**)
- [ ] Estabilizar Windows x64 en hardware real (gatillos/háptica DualSense, Modo Inmersivo y drivers)
- [ ] Driver de monitor virtual IDD para sesiones headless en Windows

---

<div align="center">
<sub>Construido con precisión en C++20, Metal, Direct3D 11 y GTK4 · Licencia <a href="LICENSE">MIT</a> · <a href="README.md">Read in English</a></sub>
</div>
