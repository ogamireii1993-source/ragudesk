#!/usr/bin/env bash
set -euo pipefail

# Build and install static SDL3 (3.2.x) to /usr/local when the host distro
# does not ship libsdl3-dev in its package manager (e.g. Ubuntu 24.04 LTS).
# Because SDL_WAYLAND_SHARED / SDL_X11_SHARED / SDL_PIPEWIRE_SHARED /
# SDL_PULSEAUDIO_SHARED default ON, the resulting ragudesk-client binary
# carries zero libSDL3.so runtime dependency and runs cleanly on Ubuntu 24.04+.

SDL3_VER="${SDL3_VER:-release-3.2.30}"
PREFIX="${PREFIX:-/usr/local}"
WORK_DIR="/tmp/ragudesk-sdl3-build"

export PKG_CONFIG_PATH="${PREFIX}/lib/pkgconfig:${PREFIX}/lib/x86_64-linux-gnu/pkgconfig:${PKG_CONFIG_PATH:-}"

if pkg-config --exists sdl3; then
    echo "[SDL3] Already installed via pkg-config: $(pkg-config --modversion sdl3)"
    exit 0
fi

SUDO=""
if [[ "${EUID:-$(id -u)}" -ne 0 ]] && command -v sudo >/dev/null 2>&1; then
    SUDO="sudo"
fi

if command -v apt-get >/dev/null 2>&1; then
    export DEBIAN_FRONTEND=noninteractive
    $SUDO apt-get update -y
    $SUDO apt-get install -y --no-install-recommends \
        cmake ninja-build git ca-certificates \
        libxcursor-dev libxi-dev libxss-dev \
        libdrm-dev libgbm-dev libgl1-mesa-dev libegl1-mesa-dev \
        libdbus-1-dev libudev-dev libibus-1.0-dev \
        wayland-protocols libdecor-0-dev
fi

rm -rf "$WORK_DIR"
git clone --depth 1 --branch "$SDL3_VER" https://github.com/libsdl-org/SDL.git "$WORK_DIR/src"

cmake -S "$WORK_DIR/src" -B "$WORK_DIR/build" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_INSTALL_PREFIX="$PREFIX" \
    -DCMAKE_INSTALL_LIBDIR=lib \
    -DSDL_STATIC=ON \
    -DSDL_SHARED=OFF \
    -DSDL_TESTS=OFF \
    -DSDL_EXAMPLES=OFF \
    -DSDL_TEST_LIBRARY=OFF \
    -DSDL_WAYLAND=ON \
    -DSDL_WAYLAND_SHARED=ON \
    -DSDL_X11=ON \
    -DSDL_X11_SHARED=ON \
    -DSDL_PIPEWIRE=ON \
    -DSDL_PIPEWIRE_SHARED=ON \
    -DSDL_PULSEAUDIO=ON \
    -DSDL_PULSEAUDIO_SHARED=ON \
    -DSDL_OPENGL=ON \
    -DSDL_OPENGLES=ON \
    -DSDL_VULKAN=ON

cmake --build "$WORK_DIR/build" -j"$(nproc 2>/dev/null || echo 4)"
$SUDO cmake --install "$WORK_DIR/build"
rm -rf "$WORK_DIR"

echo "[SDL3] Static SDL3 installed: $(pkg-config --modversion sdl3)"
