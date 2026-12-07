#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
VERSION="${VERSION:-2.0.0}"
DPKG_ARCH="$(dpkg --print-architecture)"

if [[ -z "${DISTRO_TAG:-}" ]]; then
    if [[ -r /etc/os-release ]]; then
        # shellcheck disable=SC1091
        source /etc/os-release
        DISTRO_TAG="${ID:-linux}${VERSION_ID:-}"
    else
        DISTRO_TAG="debian"
    fi
fi

DIST_DIR="$ROOT_DIR/dist"
STAGE_DIR="$DIST_DIR/_debpkg"
SHLIB_DIR="$DIST_DIR/_debshlib"
OUT_DEB="$DIST_DIR/RaguDesk-${VERSION}-${DISTRO_TAG}-${DPKG_ARCH}.deb"

cd "$ROOT_DIR"
make -j"$(nproc 2>/dev/null || echo 4)" all

rm -rf "$STAGE_DIR" "$SHLIB_DIR"
mkdir -p \
    "$STAGE_DIR/DEBIAN" \
    "$STAGE_DIR/usr/bin" \
    "$STAGE_DIR/usr/share/applications" \
    "$STAGE_DIR/usr/share/icons/hicolor/scalable/apps" \
    "$STAGE_DIR/usr/share/icons/hicolor/256x256/apps" \
    "$STAGE_DIR/usr/share/ragudesk/devices" \
    "$STAGE_DIR/usr/libexec/ragudesk" \
    "$STAGE_DIR/usr/lib/udev/rules.d" \
    "$STAGE_DIR/usr/lib/modules-load.d"

BIN_ARGS=()
for b in ragudesk ragudesk-host ragudesk-client ragudesk-relay; do
    if [[ -f "build/$b" ]]; then
        install -m 0755 "build/$b" "$STAGE_DIR/usr/bin/$b"
        BIN_ARGS+=("$STAGE_DIR/usr/bin/$b")
    fi
done

install -m 0644 packaging/linux/ragudesk.desktop "$STAGE_DIR/usr/share/applications/ragudesk.desktop"
install -m 0644 packaging/linux/65-ragudesk-input.rules "$STAGE_DIR/usr/lib/udev/rules.d/65-ragudesk-input.rules"
install -m 0644 packaging/linux/ragudesk-modules.conf "$STAGE_DIR/usr/lib/modules-load.d/ragudesk.conf"

if [[ -f assets/ragudesk-icon.svg ]]; then
    install -m 0644 assets/ragudesk-icon.svg "$STAGE_DIR/usr/share/icons/hicolor/scalable/apps/ragudesk.svg"
fi
if [[ -f assets/ragudesk-icon.png ]]; then
    install -m 0644 assets/ragudesk-icon.png "$STAGE_DIR/usr/share/icons/hicolor/256x256/apps/ragudesk.png"
fi
if [[ -d assets/devices ]]; then
    cp assets/devices/*.png "$STAGE_DIR/usr/share/ragudesk/devices/" 2>/dev/null || true
    chmod 0644 "$STAGE_DIR"/usr/share/ragudesk/devices/*.png 2>/dev/null || true
fi
if [[ -f scripts/setup_wayland_uinput.sh ]]; then
    install -m 0755 scripts/setup_wayland_uinput.sh "$STAGE_DIR/usr/share/ragudesk/setup_wayland_uinput.sh"
fi
if [[ -f scripts/novadesk-vdisplay-helper ]]; then
    install -m 0755 scripts/novadesk-vdisplay-helper "$STAGE_DIR/usr/libexec/ragudesk/ragudesk-vdisplay-helper"
fi

DEPENDS=""
if command -v dpkg-shlibdeps >/dev/null 2>&1 && [[ "${#BIN_ARGS[@]}" -gt 0 ]]; then
    mkdir -p "$SHLIB_DIR/debian"
    cat > "$SHLIB_DIR/debian/control" <<'CTL'
Source: ragudesk
Section: net
Priority: optional
Maintainer: RaguDesk <noreply@ragudesk.org>

Package: ragudesk
Architecture: any
CTL
    RAW_DEPS="$(cd "$SHLIB_DIR" && dpkg-shlibdeps -O "${BIN_ARGS[@]}" 2>/dev/null || true)"
    DEPENDS="${RAW_DEPS#shlibs:Depends=}"
fi

INSTALLED_KB="$(du -sk "$STAGE_DIR/usr" | awk '{print $1}')"

{
    echo "Package: ragudesk"
    echo "Version: $VERSION"
    echo "Section: net"
    echo "Priority: optional"
    echo "Architecture: $DPKG_ARCH"
    echo "Installed-Size: $INSTALLED_KB"
    if [[ -n "$DEPENDS" ]]; then
        echo "Depends: $DEPENDS"
    fi
    echo "Recommends: wl-clipboard, polkitd | policykit-1"
    echo "Maintainer: RaguDesk <noreply@ragudesk.org>"
    echo "Homepage: https://github.com/ogamireii1993-source/ragudesk"
    echo "Description: Ultra-low-latency native remote desktop & game streaming (60-120 FPS)"
    echo " Native C++20 / GTK4 / PipeWire / VAAPI / NVENC remote desktop host and viewer"
    echo " with DualSense Adaptive Triggers, 4ch HD Haptics, and E2EE transport."
} > "$STAGE_DIR/DEBIAN/control"

cat > "$STAGE_DIR/DEBIAN/postinst" <<'POST'
#!/usr/bin/env bash
set -e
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
exit 0
POST
chmod 0755 "$STAGE_DIR/DEBIAN/postinst"

cat > "$STAGE_DIR/DEBIAN/postrm" <<'RM'
#!/usr/bin/env bash
set -e
if command -v udevadm >/dev/null 2>&1; then
    udevadm control --reload-rules || true
fi
if command -v update-desktop-database >/dev/null 2>&1; then
    update-desktop-database -q /usr/share/applications || true
fi
if command -v gtk-update-icon-cache >/dev/null 2>&1; then
    gtk-update-icon-cache -q -t -f /usr/share/icons/hicolor || true
fi
exit 0
RM
chmod 0755 "$STAGE_DIR/DEBIAN/postrm"

rm -f "$OUT_DEB" "${OUT_DEB}.sha256"
dpkg-deb --root-owner-group --build "$STAGE_DIR" "$OUT_DEB"
(cd "$DIST_DIR" && sha256sum "$(basename "$OUT_DEB")" > "$(basename "${OUT_DEB}.sha256")")
rm -rf "$STAGE_DIR" "$SHLIB_DIR"

echo "Debian/Ubuntu package ready: $OUT_DEB"
ls -lh "$OUT_DEB"
