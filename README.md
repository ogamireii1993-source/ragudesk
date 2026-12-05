<div align="center">

<img src="docs/images/banner.png" alt="RaguDesk v1.2.0 — Ultra-Low-Latency Native Remote Desktop" width="100%" />

<br/><br/>

[![Release](https://img.shields.io/github/v/release/ogamireii1993-source/ragudesk?style=flat-square&color=EF4444&label=Release)](https://github.com/ogamireii1993-source/ragudesk/releases/latest)
[![macOS Universal DMG](https://img.shields.io/badge/macOS-Universal%20.dmg-22C55E?style=flat-square&logo=apple&logoColor=white)](https://github.com/ogamireii1993-source/ragudesk/releases/latest)
[![Linux x86_64](https://img.shields.io/badge/Linux-x86__64%20.tar.gz-22C55E?style=flat-square&logo=linux&logoColor=white)](https://github.com/ogamireii1993-source/ragudesk/releases/latest)
[![Windows Coming Soon](https://img.shields.io/badge/Windows-Coming%20Soon-F59E0B?style=flat-square&logo=windows&logoColor=white)](#roadmap)
[![License: MIT](https://img.shields.io/badge/License-MIT-1B202A?style=flat-square)](LICENSE)

**Escritorio remoto nativo escrito 100% desde cero en C++20 y Objective-C++ — cero Electron, cero WebView, cero copias CPU en renderizado — diseñado para controlar Linux desde macOS (y viceversa) a 60–120 FPS por LAN.**

[Descargar macOS `.dmg`](https://github.com/ogamireii1993-source/ragudesk/releases/latest) · [Descargar Linux `.tar.gz`](https://github.com/ogamireii1993-source/ragudesk/releases/latest) · [Arquitectura](#arquitectura) · [Compilar](#compilar-desde-código-fuente)

</div>

---

## Descargas (Releases)

<img src="docs/images/platforms.png" alt="RaguDesk Platform Availability" width="100%" />

| Plataforma | Paquete | Estado | Notas |
|---|---|---|---|
| **macOS 12+** (Apple Silicon & Intel) | `RaguDesk-1.2.0-macOS-universal.dmg` | **Disponible** | Arrastra `RaguDesk.app` a `Applications`. Si macOS muestra advertencia de firma ad-hoc, ejecuta `xattr -cr /Applications/RaguDesk.app`. |
| **Linux** (`x86_64`) | `RaguDesk-1.2.0-linux-x86_64.tar.gz` | **Disponible** | Incluye `ragudesk` (GTK4), `ragudesk-host` (CLI), `ragudesk-client` (SDL3) y `./install.sh`. |
| **Windows 10 / 11** (`x64`) | — | **Coming Soon** | En desarrollo para `v1.3`: DXGI Desktop Duplication, D3D11 NV12, NVENC / AMF / QSV, WASAPI y driver de monitor virtual IDD. |

> Descarga siempre la última compilación verificada en **[GitHub Releases](https://github.com/ogamireii1993-source/ragudesk/releases/latest)**.

---

## Interfaz RaguOS Obsidian Precision

<div align="center">
<img src="docs/images/macos-ui.png" alt="RaguDesk macOS Cocoa & Metal 3-Pane UI" width="92%" />
<br/>
<sub><b>RaguDesk Client en macOS (Cocoa + Metal + VideoToolbox — 3 paneles):</b> Dispositivos emparejados en 1 clic sin PIN, descubrimiento LAN automático, panel derecho integrado de <i>File Transfers</i> con Drag & Drop E2EE y renderizado GPU NV12 zero-copy.</sub>
<br/><br/>
<img src="docs/images/linux-host-ui.png" alt="RaguDesk Linux Host GTK4 UI" width="92%" />
<br/>
<sub><b>RaguDesk Host en Linux (GTK4 — diseño 3 paneles):</b> Navegación lateral, tarjeta PIN con keycaps individuales, telemetría en vivo (resolución virtual CVT-RBv2, FPS, encode y bitrate), panel derecho de <i>File Transfers</i> con Drag & Drop cifrado y cierre limpio a segundo plano.</sub>
</div>

### Características clave

- **60–120 FPS reales con baja latencia**: Renderizado **Metal** directo desde `CVPixelBuffer` NV12 (conversión BT.709 en GPU, **cero copias CPU**) en macOS y **VAAPI** (`h264_vaapi` / `hevc_vaapi`) + **MIT-SHM** en Linux.
- **Monitor virtual dedicado en Linux (Solo / Extend)**:
  - Crea automáticamente un display virtual (**VKMS** o respaldo **AMDGPU synthetic EDID**).
  - Generador puro en C++20 de timings **VESA CVT-RBv2** a nivel de píxel par exacto (soporta `1636×1024`, `1470×956`, `1512×982`, `2880×1800`, `3840×2160` o resolución personalizada sin errores de `cvt` ni desbordes de `--fb`).
  - Resincronización automática del compositor **picom GLX** y shell (`SIGUSR1`) en cada cambio de resolución.
- **Emparejamiento persistente 1-Click**: Autenticación inicial con PIN de 6 dígitos; tras el primer enlace intercambia un token criptográfico por dispositivo para reconectar en 1 clic sin volver a escribir el PIN.
- **Cifrado de extremo a extremo (E2EE)**: Handshake efímero **X25519** + verificación HMAC del PIN + cifrado autenticado **ChaCha20-Poly1305** con protección anti-replay en TCP y UDP.
- **Gestor de archivos bidireccional**: Exploración remota local/host en doble panel, arrastrar y soltar archivos a la ventana de sesión y verificación automática **SHA-256**.
- **Audio estéreo y portapapeles sincronizado**: Audio **IMA-ADPCM** 48 kHz en paquetes de 10 ms con retardo algorítmico 0 + portapapeles bidireccional UTF-8 + Modo Privacidad (oculta monitores físicos).
- **Segundo plano inteligente**: Cerrar la ventana en Linux minimiza a segundo plano manteniendo el túnel activo sin perder la conexión; botón explícito `Cerrar servidor y salir` en la barra lateral.

---

## Arquitectura

<img src="docs/images/architecture.png" alt="RaguDesk Zero-Copy Pipeline Architecture" width="100%" />

```text
v1.2/
├── core/                    # Motor C++20 portable (0 dependencias externas)
│   ├── crypto.*             # X25519, ChaCha20-Poly1305, SHA-256, HMAC-SHA256
│   ├── session.*            # Handshake, canal TCP seguro, file manager + checksums
│   ├── video_transport.*    # Fragmentación UDP MTU<=1280, NACK <3ms y PLI
│   ├── audio_codec.*        # IMA-ADPCM estéreo 48kHz (0 muestras de retardo)
│   ├── trust_store.*        # PIN persistente + tokens por dispositivo (con migración)
│   ├── discovery.*          # Beacon auto-descubrimiento LAN (UDP 47988)
│   └── host_engine.*        # Loop captura->encode->UDP, input remoto y archivos
├── platform/
│   ├── linux/               # X11 MIT-SHM, VKMS/XRandR + CVT-RBv2, VAAPI, GTK4, SDL3
│   └── macos/               # Metal NV12 shader, VideoToolbox, AudioToolbox, Cocoa UI
├── scripts/
│   ├── build_macos.sh       # Compila RaguDesk.app universal (--universal --dmg)
│   ├── package_linux.sh     # Empaqueta dist/RaguDesk-<ver>-linux-x86_64.tar.gz
│   ├── setup_virtual_display.sh
│   └── install_linux_service.sh
└── tests/                   # Suite unitaria criptográfica, transporte y benchmark VAAPI
```

---

## Instalación rápida desde Release

### macOS (`RaguDesk.app` desde `.dmg`)
1. Descarga `RaguDesk-1.2.0-macOS-universal.dmg` desde [Releases](https://github.com/ogamireii1993-source/ragudesk/releases/latest).
2. Abre el `.dmg` y arrastra **RaguDesk** a `Applications`.
3. Si macOS indica app de desarrollador no identificado (firma ad-hoc local):
   ```bash
   xattr -cr /Applications/RaguDesk.app
   ```
4. Permite acceso a **Red local** (y **Grabación de pantalla / Accesibilidad** solo si usarás *Share This Mac*).

### Linux (`x86_64` desde `.tar.gz`)
```bash
tar -xzf RaguDesk-1.2.0-linux-x86_64.tar.gz
cd RaguDesk-1.2.0-linux-x86_64
./install.sh
```
Dependencias en runtime (Arch / RaguOS): `gtk4 sdl3 ffmpeg libpulse libx11 libxext libxtst libxfixes libxrandr`.

Para habilitar el **Monitor Virtual dedicado (VKMS Solo / Extend)** en Linux sin pedir contraseña `sudo` en cada conexión:
```bash
sudo bash scripts/setup_virtual_display.sh
```

---

## Compilar desde código fuente

### Linux (Arch / Ubuntu / Fedora)
```bash
make -j"$(nproc)" tests all
./build/ragudesk
```
- `./build/ragudesk` — Interfaz gráfica Host & Connect (GTK4).
- `./build/ragudesk-host` — Host headless CLI (`--pin`, `--fps`, `--bitrate`, `--codec`, `--res WxH`).
- `./build/ragudesk-client <host_ip>` — Cliente nativo Linux (SDL3 + FFmpeg).
- `bash scripts/package_linux.sh` — Genera el paquete distribuible `.tar.gz` en `dist/`.

### macOS (solo requiere Xcode Command Line Tools)
```bash
xcode-select --install   # si aún no está instalado
bash scripts/build_macos.sh --universal --dmg
# O para compilar e instalar directo en ~/Applications:
bash scripts/build_macos.sh --install && open ~/Applications/RaguDesk.app
```

---

## Atajos en sesión

| Acción | Linux (SDL3) | macOS (Metal) |
|---|---|---|
| Pantalla completa | `F11` / `Ctrl+Alt+F` | `Ctrl+Opt+F` |
| Bloqueo de ratón (FPS / 3D) | `Ctrl+Alt+G` | `Ctrl+Opt+G` |
| Mostrar / ocultar HUD | `Ctrl+Alt+H` | `Ctrl+Opt+H` |
| Silenciar audio | `Ctrl+Alt+M` | `Ctrl+Opt+M` |
| Cambiar monitor remoto | `Ctrl+Alt+D` | Selector en barra HUD |
| Desconectar sesión | `Ctrl+Alt+Q` | `Ctrl+Opt+Q` |
| Enviar archivos | Arrastrar archivo a la ventana | Arrastrar archivo o panel **Files** |

---

## Roadmap

- [x] Motor C++20 cifrado E2EE (X25519 + ChaCha20-Poly1305) y transporte UDP NACK/PLI
- [x] Cliente macOS nativo Metal NV12 zero-copy + VideoToolbox + AudioToolbox + HUD Control Center
- [x] Monitor virtual Linux VKMS con CVT-RBv2 exacto y resincronización automática de `picom`
- [x] Emparejamiento 1-Click persistente y Gestor de Archivos bidireccional con SHA-256
- [ ] **Windows 10/11 (Coming Soon — v1.3)**: Captura DXGI Desktop Duplication, renderizado D3D11, NVENC / AMF / QuickSync, audio WASAPI y monitor virtual IDD.

---

<div align="center">
<sub>Construido con precisión en C++20, Metal & GTK4 · Licencia <a href="LICENSE">MIT</a></sub>
</div>
