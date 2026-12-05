<div align="center">

<img src="docs/images/banner.png" alt="RaguDesk v1.2.1 — Escritorio Remoto Nativo de Latencia Ultrabaja" width="100%" />

<br/><br/>

[English](README.md) · **Español**

<br/>

[![Release](https://img.shields.io/github/v/release/ogamireii1993-source/ragudesk?style=flat-square&color=EF4444&label=Release)](https://github.com/ogamireii1993-source/ragudesk/releases/latest)
[![macOS Universal DMG](https://img.shields.io/badge/macOS-Universal%20.dmg-22C55E?style=flat-square&logo=apple&logoColor=white)](https://github.com/ogamireii1993-source/ragudesk/releases/latest)
[![Linux x86_64](https://img.shields.io/badge/Linux-x86__64%20.tar.gz-22C55E?style=flat-square&logo=linux&logoColor=white)](https://github.com/ogamireii1993-source/ragudesk/releases/latest)
[![Windows Coming Soon](https://img.shields.io/badge/Windows-Coming%20Soon-F59E0B?style=flat-square&logo=windows&logoColor=white)](#roadmap)
[![Apoyar en Ko-fi](https://img.shields.io/badge/Apoyar-Ko--fi-EF4444?style=flat-square&logo=ko-fi&logoColor=white)](https://ko-fi.com/ragudesk)
[![License: MIT](https://img.shields.io/badge/License-MIT-1B202A?style=flat-square)](LICENSE)

**Escritorio remoto nativo escrito 100% desde cero en C++20 y Objective-C++ — cero Electron, cero WebView, cero copias CPU en renderizado — diseñado para controlar Linux desde macOS (y viceversa) a 60–120 FPS por red local.**

[Descargar macOS `.dmg`](https://github.com/ogamireii1993-source/ragudesk/releases/latest) · [Descargar Linux `.tar.gz`](https://github.com/ogamireii1993-source/ragudesk/releases/latest) · [Apoyar en Ko-fi](https://ko-fi.com/ragudesk) · [Arquitectura](#arquitectura)

</div>

---

## Descargas (Releases)

<img src="docs/images/platforms.png" alt="Disponibilidad por plataforma en RaguDesk" width="100%" />

| Plataforma | Paquete | Estado | Notas |
|---|---|---|---|
| **macOS 12+** (Apple Silicon e Intel) | `RaguDesk-1.2.1-macOS-universal.dmg` | **Disponible** | Arrastra `RaguDesk.app` a `Applications`. Si macOS advierte por firma ad-hoc local en el primer arranque, ejecuta `xattr -cr /Applications/RaguDesk.app`. |
| **Linux** (`x86_64`) | `RaguDesk-1.2.1-linux-x86_64.tar.gz` | **Disponible** | Incluye `ragudesk` (GTK4), `ragudesk-host` (CLI), `ragudesk-client` (SDL3) e `./install.sh`. |
| **Windows 10 / 11** (`x64`) | — | **Coming Soon** | En desarrollo para `v1.3`: DXGI Desktop Duplication, D3D11 NV12, NVENC / AMF / QSV, audio WASAPI y driver de monitor virtual IDD. |

> Descarga siempre la última compilación verificada en **[GitHub Releases](https://github.com/ogamireii1993-source/ragudesk/releases/latest)**.

---

## Interfaz RaguOS Coral-Obsidian

<div align="center">
<img src="docs/images/macos-ui.png" alt="RaguDesk Client en macOS Cocoa y Metal" width="92%" />
<br/>
<sub><b>RaguDesk Client en macOS (Cocoa + Metal + VideoToolbox — 3 paneles):</b> Dispositivos emparejados en 1 clic sin PIN, descubrimiento LAN automático, panel derecho integrado de <i>File Transfers</i> con Drag &amp; Drop E2EE y renderizado GPU NV12 zero-copy.</sub>
<br/><br/>
<img src="docs/images/macos-stream-ui.png" alt="RaguDesk Sesión en Vivo con HUD Metal y Centro de Control" width="92%" />
<br/>
<sub><b>HUD y Centro de Control en sesión activa (macOS → Linux):</b> Píldora flotante de telemetría (<code>60 FPS · 2.3 ms · 1636×1024</code>), cambio en vivo de bitrate/FPS/códec (<code>H.264 HW</code> / <code>HEVC HW</code>), selector de monitor virtual <code>Virtual-1-1</code>, audio/privacidad y acceso directo a transferencia de archivos.</sub>
<br/><br/>
<img src="docs/images/game-mode-overwatch.jpg" alt="RaguDesk Modo Juego transmitiendo Overwatch a 60 FPS y 2.9 ms desde Linux Wayland a macOS" width="92%" />
<br/>
<sub><b>Modo Juego en acción (<code>60 FPS · 2.9 ms · 1636×1024</code> — Overwatch en Steam Proton bajo Linux Wayland/PipeWire + VAAPI → macOS Metal):</b> Passthrough USB por kernel de teclado y ratón con soporte automático de foco <code>WM_TAKE_FOCUS</code> y captura relativa sin aceleración.</sub>
<br/><br/>
<img src="docs/images/linux-host-ui.png" alt="RaguDesk Linux Host GTK4" width="92%" />
<br/>
<sub><b>RaguDesk Host en Linux (GTK4 — 3 paneles):</b> Barra lateral Coral-Obsidian, tarjeta PIN con keycaps individuales, telemetría en vivo con sparklines (resolución virtual CVT-RBv2 exacta, FPS, latencia de encode y bitrate), panel de <i>File Transfers</i> y cierre limpio a segundo plano.</sub>
</div>

### Características clave

- **60–120 FPS reales con baja latencia**: Renderizado **Metal** directo desde `CVPixelBuffer` NV12 (shader BT.709 en GPU, **cero copias CPU**) en macOS y **VAAPI** (`h264_vaapi` / `hevc_vaapi`) + **X11 MIT-SHM** o **Wayland nativo (PipeWire + xdg-desktop-portal)** en Linux.
- **Modo Juego de baja latencia (`Ctrl+Opt+G` / `Ctrl+Alt+G`)**: Passthrough USB por kernel de teclado y ratón relativo para juegos, cero joysticks fantasma `/dev/input/js0`, soporte automático de foco `WM_TAKE_FOCUS` para Steam Proton/Wine en XWayland y Auto Game Lock cuando el juego oculta el cursor.
- **Soporte nativo Wayland y autodetección X11 / Wayland**:
  - Detecta automáticamente sesiones Wayland (`XDG_SESSION_TYPE=wayland` / `WAYLAND_DISPLAY`, o selección manual con `--backend auto|x11|wayland` / `RAGUDESK_BACKEND`).
  - Usa `xdg-desktop-portal` (**RemoteDesktop + ScreenCast**) con captura **PipeWire** (`BGRx`/`BGRA`/`RGBx`/`RGBA` + DMA-BUF) y token persistente `restore_token` en **GNOME** y **KDE Plasma**, más fallback automático a `/dev/uinput` y `wl-clipboard` en **Hyprland, Sway y wlroots**.
  - Enumeración de monitores de solo lectura vía `wl_output` para iniciar en segundo plano sin cuadros de diálogo emergentes hasta que se conecte un cliente.
- **Monitor virtual dedicado en Linux (Solo / Extend en X11)**:
  - Crea automáticamente una pantalla virtual (**VKMS** o respaldo **AMDGPU synthetic EDID**).
  - Generador puro en C++20 de modelines **VESA CVT-RBv2** exactos a nivel de píxel par (soporta `1636×1024`, `1470×956`, `1512×982`, `2880×1800`, `3840×2160` o resolución personalizada sin redondeo de 8 px de `cvt` ni desbordes de `--fb`).
  - Resincronización automática del compositor **picom GLX** y shell (`SIGUSR1`) tras cada cambio de resolución.
- **Emparejamiento persistente 1-Click**: PIN de 6 dígitos en el primer enlace y luego token criptográfico por dispositivo para reconectar en 1 clic sin volver a pedir PIN.
- **Cifrado de extremo a extremo (E2EE)**: Handshake efímero **X25519** + verificación HMAC del PIN + **ChaCha20-Poly1305** en TCP y UDP con protección anti-replay.
- **Gestor de archivos bidireccional**: Explorador local/remoto en doble panel, arrastrar y soltar archivos en la ventana principal o dentro de la sesión, velocidad en MB/s y verificación automática **SHA-256**.
- **Audio estéreo y portapapeles sincronizado**: Audio **IMA-ADPCM** 48 kHz (paquetes de 10 ms, 0 muestras de retardo algorítmico), sincronización de portapapeles UTF-8 y Modo Privacidad.
- **Segundo plano inteligente**: Al cerrar la ventana en Linux el servidor permanece activo sin cortar sesiones remotas, con botón explícito `Stop Server & Exit` en la barra lateral.

---

## Arquitectura

<img src="docs/images/architecture.png" alt="Arquitectura zero-copy de RaguDesk" width="100%" />

```text
ragudesk/
├── core/                    # Motor C++20 portable (0 dependencias externas)
│   ├── crypto.*             # X25519, ChaCha20-Poly1305, SHA-256, HMAC-SHA256
│   ├── session.*            # Handshake, canal TCP seguro, file manager + SHA-256
│   ├── video_transport.*    # Fragmentación UDP MTU<=1280, NACK <3ms y PLI
│   ├── audio_codec.*        # IMA-ADPCM estéreo 48kHz (0 muestras de retardo)
│   ├── trust_store.*        # PIN persistente + tokens por dispositivo (con migración)
│   ├── discovery.*          # Beacon auto-descubrimiento LAN (puerto UDP 47988)
│   └── host_engine.*        # Loop captura->encode->UDP, input remoto y eventos
├── docs/
│   ├── images/              # Diagramas de arquitectura, banners y capturas de UI / Modo Juego
│   └── posts/               # Notas de lanzamiento y publicaciones (ES / EN)
├── platform/
│   ├── linux/               # X11 MIT-SHM, Wayland PipeWire/Portal + uinput, VAAPI, GTK4, SDL3
│   └── macos/               # Shader Metal NV12, VideoToolbox, AudioToolbox, UI 3 paneles
├── scripts/
│   ├── build_macos.sh       # Compila RaguDesk.app universal (--universal --dmg --install)
│   ├── package_linux.sh     # Empaqueta dist/RaguDesk-<ver>-linux-x86_64.tar.gz
│   ├── setup_virtual_display.sh
│   ├── setup_wayland_uinput.sh
│   └── install_linux_service.sh
└── tests/                   # Suite unitaria criptográfica, transporte y benchmark VAAPI
```

---

## Instalación rápida

### macOS (`RaguDesk.app` desde `.dmg`)
1. Descarga `RaguDesk-1.2.1-macOS-universal.dmg` desde [GitHub Releases](https://github.com/ogamireii1993-source/ragudesk/releases/latest).
2. Abre el `.dmg` y arrastra **RaguDesk** a `Applications`.
3. Si macOS muestra advertencia por firma ad-hoc local en el primer arranque:
   ```bash
   xattr -cr /Applications/RaguDesk.app
   ```
4. Concede permisos de **Red local** (y **Grabación de pantalla / Accesibilidad** si usarás *Share This Mac*).

### Linux (`x86_64` desde `.tar.gz`)
```bash
tar -xzf RaguDesk-1.2.1-linux-x86_64.tar.gz
cd RaguDesk-1.2.1-linux-x86_64
./install.sh
```
Dependencias en runtime (Arch / RaguOS): `gtk4 sdl3 ffmpeg libpulse libpipewire wayland wl-clipboard libx11 libxext libxtst libxfixes libxrandr`.

Para habilitar el **Monitor Virtual dedicado (X11 VKMS)** o permisos de **`/dev/uinput` en Wayland (wlroots/Hyprland/Sway)** sin contraseñas durante la conexión:
```bash
sudo bash scripts/setup_virtual_display.sh     # X11 VKMS
sudo bash scripts/setup_wayland_uinput.sh      # Wayland wlroots / Hyprland / Sway
```

---

## Compilar desde código fuente

### Linux
```bash
make -j"$(nproc)" tests all
./build/ragudesk
```
- `./build/ragudesk` — Interfaz gráfica 3 paneles (GTK4).
- `./build/ragudesk-host` — Host headless CLI (`--pin`, `--fps`, `--bitrate`, `--codec`, `--res WxH`).
- `./build/ragudesk-client <host_ip>` — Cliente nativo Linux (SDL3 + FFmpeg).
- `bash scripts/package_linux.sh` — Genera el paquete distribuible `.tar.gz` en `dist/`.

### macOS (solo requiere Xcode Command Line Tools)
```bash
xcode-select --install
bash scripts/build_macos.sh --universal --dmg
# O para compilar e instalar directo en ~/Applications:
bash scripts/build_macos.sh --install && open ~/Applications/RaguDesk.app
```

---

## Atajos en sesión

| Acción | Linux (SDL3) | macOS (Metal) |
|---|---|---|
| Pantalla completa | `F11` / `Ctrl+Alt+F` | `Ctrl+Opt+F` |
| Modo Juego (FPS / 3D) | `Ctrl+Alt+G` | `Ctrl+Opt+G` (`Ctrl+Opt+Esc` para salir) |
| Mostrar / ocultar HUD | `Ctrl+Alt+H` | `Ctrl+Opt+H` |
| Silenciar / activar audio | `Ctrl+Alt+M` | `Ctrl+Opt+M` |
| Cambiar monitor remoto | `Ctrl+Alt+D` | Selector en barra HUD |
| Desconectar sesión | `Ctrl+Alt+Q` | `Ctrl+Opt+Q` |
| Enviar archivos | Arrastrar archivo a la ventana | Arrastrar archivo o panel **Files** |

---

## Registro de cambios y errores corregidos (v1.2.1)

- **Corregido crash de PipeWire en Wayland al conectar**: Se asignó y gestionó un `spa_hook` válido en `pw_stream_add_listener` (con limpieza `spa_hook_remove`) en lugar de `nullptr`, eliminando el `SIGSEGV` dentro de `libpipewire-0.3` al iniciar el stream.
- **Corregido cambio de resoluciones en Wayland y `buffer constraint mismatch`**: Se conservan los nombres reales de `wl_output` (`HDMI-A-1`, etc.), se declaran `SPA_PARAM_BUFFERS_size`/`stride`/`align` exactos para forzar la reasignación de buffers `MemFd` en PipeWire, se añade soporte `wlr-randr --custom-mode` (`@60Hz`/`@50Hz`/`@30Hz`) + `--preferred` al restaurar, y se resincroniza el stream automáticamente al cambiar de modo.
- **Corregida caída/oscilación a 30–45 FPS en Wayland**: Se eliminó el bloqueo de `24 ms` por frame en régimen estable en `WaylandScreenCapture::capture_frame()`, se negoció `SPA_FORMAT_VIDEO_maxFramerate = 120/1`, se movió la conversión 32-bit `RGBx/BGRx -> BGRA` fuera del mutex con triple-buffer en `O(1)` (`swap`) y se reemplazó el pacing relativo por `steady_clock::sleep_until` libre de deriva en `HostEngine`.
- **Corregido cursor oculto o atrapado detrás del HUD / Control Center en macOS**: Se prioriza `cursor_mode = 1` (`HIDDEN`) en el portal Wayland para renderizar el cursor nativo siempre encima del menú sin doble cursor, y se añadió detección de overlays en `NDMetalView` para restaurar `[NSCursor arrowCursor]` sobre `_orbPill` y `_controlPanel`.
- **Corregido redondeo a 8 px de `cvt` y desfase de `picom` en monitor virtual X11**: Generador puro en C++20 de modelines **VESA CVT-RBv2** exactos a nivel de píxel par más resincronización `SIGUSR1`.
- **Corregido el foco de teclado en juegos Steam Proton/Wine bajo Wayland (`labwc` / `wlroots`)**: Detecta ventanas Wine/Proton en XWayland con `WM_TAKE_FOCUS` y `WM_HINTS.input=False` (como Overwatch) y promueve `WM_HINTS.input=True` (más recuperación segura de foco al hacer clic), permitiendo que el compositor entregue las teclas sin modificar prefijos de Wine.
- **Corregidas desincronizaciones ABI incrementales al compilar**: Se activó el seguimiento de headers `-MMD -MP` en el [Makefile](Makefile).

📖 [Notas de lanzamiento v1.2.1 (ES)](docs/posts/v1.2.1-launch-es.md) · [Full v1.2.1 Release Notes (EN)](docs/posts/v1.2.1-launch-en.md)

---

## Apoya el proyecto (Ko-fi)

Si **RaguDesk** te resulta útil en tu flujo diario entre Linux y Mac, puedes invitar un café en **Ko-fi** para mantener el proyecto **100% gratis, sin anuncios y open-source**, e impulsar la próxima versión nativa para **Windows (DXGI / D3D11)**:

<div align="center">

[![Apoyar a RaguDesk en Ko-fi](https://img.shields.io/badge/Invita%20un%20caf%C3%A9%20en-Ko--fi%20(ragudesk)-EF4444?style=for-the-badge&logo=ko-fi&logoColor=white)](https://ko-fi.com/ragudesk)

**[https://ko-fi.com/ragudesk](https://ko-fi.com/ragudesk)**

</div>

---

## Roadmap

- [x] Motor C++20 cifrado E2EE (X25519 + ChaCha20-Poly1305) y transporte UDP NACK/PLI
- [x] Cliente macOS nativo Metal NV12 zero-copy + VideoToolbox + AudioToolbox + UI 3 paneles
- [x] Monitor virtual Linux VKMS con CVT-RBv2 exacto y sincronización automática de `picom`
- [x] Soporte nativo en Linux Wayland (PipeWire + `xdg-desktop-portal` + `/dev/uinput` + `wl-clipboard`)
- [x] Emparejamiento 1-Click persistente y File Transfers cifrado con SHA-256
- [ ] **Windows 10/11 (Coming Soon — v1.3)**: Captura DXGI Desktop Duplication, renderizado D3D11, NVENC / AMF / QuickSync, audio WASAPI y driver de monitor virtual IDD.

---

<div align="center">
<sub>Construido con precisión en C++20, Metal y GTK4 · Licencia <a href="LICENSE">MIT</a> · <a href="README.md">Read in English</a></sub>
</div>
