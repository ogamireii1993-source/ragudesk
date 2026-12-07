#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
VERSION="${VERSION:-2.0.0}"
ARCH="$(uname -m)"
DIST_DIR="$ROOT_DIR/dist"
ARCH_STAGE="$DIST_DIR/_archpkg"
OUT_PKG="$DIST_DIR/RaguDesk-${VERSION}-arch-${ARCH}.pkg.tar.zst"

cd "$ROOT_DIR"
make -j"$(nproc 2>/dev/null || echo 4)" all

rm -rf "$ARCH_STAGE"
mkdir -p "$ARCH_STAGE"

DEPENDS_LINE="'gtk4' 'ffmpeg' 'libpulse' 'libpipewire' 'wayland' 'libxkbcommon' 'libx11' 'libxext' 'libxtst' 'libxfixes' 'libxrandr'"
if [[ -f build/ragudesk-client ]]; then
    DEPENDS_LINE="$DEPENDS_LINE 'sdl3'"
fi

cat > "$ARCH_STAGE/ragudesk.install" <<'INST'
post_install() {
    if command -v modprobe >/dev/null 2>&1; then
        modprobe uinput || true
        modprobe uhid || true
    fi
    if command -v udevadm >/dev/null 2>&1; then
        udevadm control --reload-rules || true
        udevadm trigger --action=change --sysname-match=uinput --sysname-match=uhid || true
        udevadm trigger --action=change --subsystem-match=hidraw || true
    fi
    if command -v update-desktop-database >/dev/null 2>&1; then
        update-desktop-database -q /usr/share/applications || true
    fi
    if command -v gtk-update-icon-cache >/dev/null 2>&1; then
        gtk-update-icon-cache -q -t -f /usr/share/icons/hicolor || true
    fi
}

post_upgrade() {
    post_install
}

post_remove() {
    if command -v udevadm >/dev/null 2>&1; then
        udevadm control --reload-rules || true
    fi
    if command -v gtk-update-icon-cache >/dev/null 2>&1; then
        gtk-update-icon-cache -q -t -f /usr/share/icons/hicolor || true
    fi
}
INST

cat > "$ARCH_STAGE/PKGBUILD" <<PKGB
pkgname=ragudesk
pkgver=${VERSION//-/_}
pkgrel=1
pkgdesc='Ultra-low-latency native remote desktop & game streaming (60-120 FPS)'
arch=('x86_64' 'aarch64')
url='https://github.com/ogamireii1993-source/ragudesk'
license=('MIT')
depends=($DEPENDS_LINE)
optdepends=('wl-clipboard: Wayland clipboard synchronization')
options=('!debug')
install=ragudesk.install

package() {
    local src="${ROOT_DIR}"
    install -d "\$pkgdir/usr/bin" \
               "\$pkgdir/usr/share/applications" \
               "\$pkgdir/usr/share/icons/hicolor/scalable/apps" \
               "\$pkgdir/usr/share/icons/hicolor/256x256/apps" \
               "\$pkgdir/usr/share/ragudesk/devices" \
               "\$pkgdir/usr/share/licenses/\$pkgname" \
               "\$pkgdir/usr/libexec/ragudesk" \
               "\$pkgdir/usr/lib/udev/rules.d" \
               "\$pkgdir/usr/lib/modules-load.d"

    for b in ragudesk ragudesk-host ragudesk-client ragudesk-relay; do
        if [[ -f "\$src/build/\$b" ]]; then
            install -m 0755 "\$src/build/\$b" "\$pkgdir/usr/bin/\$b"
        fi
    done

    install -m 0644 "\$src/packaging/linux/ragudesk.desktop" "\$pkgdir/usr/share/applications/ragudesk.desktop"
    install -m 0644 "\$src/packaging/linux/65-ragudesk-input.rules" "\$pkgdir/usr/lib/udev/rules.d/65-ragudesk-input.rules"
    install -m 0644 "\$src/packaging/linux/ragudesk-modules.conf" "\$pkgdir/usr/lib/modules-load.d/ragudesk.conf"

    if [[ -f "\$src/assets/ragudesk-icon.svg" ]]; then
        install -m 0644 "\$src/assets/ragudesk-icon.svg" "\$pkgdir/usr/share/icons/hicolor/scalable/apps/ragudesk.svg"
    fi
    if [[ -f "\$src/assets/ragudesk-icon.png" ]]; then
        install -m 0644 "\$src/assets/ragudesk-icon.png" "\$pkgdir/usr/share/icons/hicolor/256x256/apps/ragudesk.png"
    fi
    if [[ -d "\$src/assets/devices" ]]; then
        for img in "\$src/assets/devices"/*.png; do
            [[ -f "\$img" ]] || continue
            install -m 0644 "\$img" "\$pkgdir/usr/share/ragudesk/devices/\$(basename "\$img")"
        done
    fi
    if [[ -f "\$src/scripts/setup_wayland_uinput.sh" ]]; then
        install -m 0755 "\$src/scripts/setup_wayland_uinput.sh" "\$pkgdir/usr/share/ragudesk/setup_wayland_uinput.sh"
    fi
    if [[ -f "\$src/scripts/novadesk-vdisplay-helper" ]]; then
        install -m 0755 "\$src/scripts/novadesk-vdisplay-helper" "\$pkgdir/usr/libexec/ragudesk/ragudesk-vdisplay-helper"
    fi
    if [[ -f "\$src/LICENSE" ]]; then
        install -m 0644 "\$src/LICENSE" "\$pkgdir/usr/share/licenses/\$pkgname/LICENSE"
    fi
}
PKGB

rm -f "$OUT_PKG" "${OUT_PKG}.sha256"

if [[ "${EUID:-$(id -u)}" -eq 0 ]]; then
    if ! id -u ragubuilder >/dev/null 2>&1; then
        useradd -m -s /bin/bash ragubuilder
    fi
    chown -R ragubuilder:ragubuilder "$ARCH_STAGE"
    chmod -R a+rX "$ROOT_DIR/build" "$ROOT_DIR/packaging" "$ROOT_DIR/assets" "$ROOT_DIR/scripts" "$ROOT_DIR/LICENSE" 2>/dev/null || true
    su -s /bin/bash ragubuilder -c "cd '$ARCH_STAGE' && PKGEXT='.pkg.tar.zst' makepkg -f --nodeps"
else
    (cd "$ARCH_STAGE" && PKGEXT='.pkg.tar.zst' makepkg -f --nodeps)
fi

BUILT_PKG="$(find "$ARCH_STAGE" -maxdepth 1 -name '*.pkg.tar.zst' | head -n1)"
if [[ -z "$BUILT_PKG" || ! -f "$BUILT_PKG" ]]; then
    echo "Failed to locate built Arch package inside $ARCH_STAGE" >&2
    exit 1
fi

mv "$BUILT_PKG" "$OUT_PKG"
(cd "$DIST_DIR" && sha256sum "$(basename "$OUT_PKG")" > "$(basename "${OUT_PKG}.sha256")")
rm -rf "$ARCH_STAGE"

echo "Arch/RaguOS package ready: $OUT_PKG"
ls -lh "$OUT_PKG"
