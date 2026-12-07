#!/usr/bin/env bash
set -euo pipefail

# Cross-distro Linux build & runtime dependencies installer for RaguDesk.
# Supports Ubuntu/Debian/Pop!_OS/Mint (apt), Fedora/Nobara (dnf),
# Arch/Manjaro/CachyOS/RaguOS (pacman), and openSUSE (zypper).

SUDO=""
if [[ "${EUID:-$(id -u)}" -ne 0 ]]; then
    if command -v sudo >/dev/null 2>&1; then
        SUDO="sudo"
    else
        echo "Please run as root or install sudo." >&2
        exit 1
    fi
fi

if command -v apt-get >/dev/null 2>&1; then
    echo "[RaguDesk] Detected APT (Ubuntu / Debian)"
    export DEBIAN_FRONTEND=noninteractive
    $SUDO apt-get update -y
    $SUDO apt-get install -y \
        g++ make pkg-config git \
        libavcodec-dev libavfilter-dev libavutil-dev libswscale-dev libopus-dev \
        libx11-dev libxext-dev libxtst-dev libxfixes-dev libxrandr-dev \
        libpipewire-0.3-dev libglib2.0-dev libwayland-dev libxkbcommon-dev \
        libpulse-dev libgtk-4-dev wl-clipboard
    if apt-cache show libsdl3-dev >/dev/null 2>&1; then
        $SUDO apt-get install -y libsdl3-dev || true
    else
        echo "[RaguDesk] Note: libsdl3-dev is not in apt on this Ubuntu/Debian release;"
        echo "           ragudesk (GTK4 GUI) + ragudesk-host will build cleanly without SDL3."
    fi
elif command -v dnf >/dev/null 2>&1; then
    echo "[RaguDesk] Detected DNF (Fedora / Nobara)"
    FFMPEG_PKGS="libavcodec-free-devel libavfilter-free-devel libavutil-free-devel libswscale-free-devel"
    if rpm -q ffmpeg-devel >/dev/null 2>&1 || dnf info ffmpeg-devel >/dev/null 2>&1; then
        FFMPEG_PKGS="ffmpeg-devel"
    fi
    $SUDO dnf install -y \
        gcc-c++ make pkgconfig git \
        $FFMPEG_PKGS opus-devel \
        libX11-devel libXext-devel libXtst-devel libXfixes-devel libXrandr-devel \
        pipewire-devel glib2-devel wayland-devel libxkbcommon-devel \
        pulseaudio-libs-devel gtk4-devel SDL3-devel wl-clipboard
    echo "[RaguDesk] Tip (Fedora): RaguDesk includes libopenh264 fallback; install RPM Fusion ffmpeg-libs if you want libx264/VAAPI Mesa codecs."
elif command -v pacman >/dev/null 2>&1; then
    echo "[RaguDesk] Detected Pacman (Arch / CachyOS / RaguOS)"
    $SUDO pacman -Syu --noconfirm --needed \
        base-devel pkgconf git gtk4 sdl3 ffmpeg libpulse opus \
        libx11 libxext libxtst libxfixes libxrandr libpipewire wayland libxkbcommon wl-clipboard
elif command -v zypper >/dev/null 2>&1; then
    echo "[RaguDesk] Detected Zypper (openSUSE)"
    $SUDO zypper --non-interactive install -y \
        gcc-c++ make pkg-config git wl-clipboard \
        "pkgconfig(libavcodec)" "pkgconfig(libavfilter)" "pkgconfig(libavutil)" "pkgconfig(libswscale)" "pkgconfig(opus)" \
        "pkgconfig(x11)" "pkgconfig(xext)" "pkgconfig(xtst)" "pkgconfig(xfixes)" "pkgconfig(xrandr)" \
        "pkgconfig(libpipewire-0.3)" "pkgconfig(gio-2.0)" "pkgconfig(gio-unix-2.0)" \
        "pkgconfig(wayland-client)" "pkgconfig(xkbcommon)" "pkgconfig(libpulse-simple)" "pkgconfig(gtk4)"
else
    echo "Unsupported package manager. Install g++, make, pkg-config, ffmpeg dev, x11/xrandr/xtst/xfixes, libpipewire-0.3, gio-2.0, wayland-client, xkbcommon, libpulse-simple, gtk4, wl-clipboard." >&2
    exit 1
fi

echo "[RaguDesk] Dependencies installed. Next: make -j\"\$(nproc)\" all && ./build/ragudesk-host --probe"
