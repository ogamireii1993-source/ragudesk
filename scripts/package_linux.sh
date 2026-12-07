#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
VERSION="${VERSION:-2.0.0}"
ARCH="$(uname -m)"
PKG_NAME="RaguDesk-${VERSION}-linux-${ARCH}"
DIST_DIR="$ROOT_DIR/dist"
STAGE_DIR="$DIST_DIR/$PKG_NAME"
OUT_TAR="$DIST_DIR/${PKG_NAME}.tar.gz"

cd "$ROOT_DIR"
NPROC="$(nproc 2>/dev/null || echo 4)"
make -j"$NPROC" all

rm -rf "$STAGE_DIR"
mkdir -p "$STAGE_DIR/bin" "$STAGE_DIR/libexec" "$STAGE_DIR/share/icons" "$STAGE_DIR/share/ragudesk/devices"

if [[ -f build/ragudesk ]]; then
    install -m 0755 build/ragudesk        "$STAGE_DIR/bin/ragudesk"
fi
install -m 0755 build/ragudesk-host   "$STAGE_DIR/bin/ragudesk-host"
if [[ -f build/ragudesk-relay ]]; then
    install -m 0755 build/ragudesk-relay  "$STAGE_DIR/bin/ragudesk-relay"
fi
if [[ -f build/ragudesk-client ]]; then
    install -m 0755 build/ragudesk-client "$STAGE_DIR/bin/ragudesk-client"
fi

if [[ -f scripts/novadesk-vdisplay-helper ]]; then
    install -m 0755 scripts/novadesk-vdisplay-helper "$STAGE_DIR/libexec/ragudesk-vdisplay-helper"
fi
if [[ -f scripts/setup_wayland_uinput.sh ]]; then
    install -m 0755 scripts/setup_wayland_uinput.sh "$STAGE_DIR/libexec/setup_wayland_uinput.sh"
fi
if [[ -f assets/ragudesk-icon.svg ]]; then
    cp assets/ragudesk-icon.svg "$STAGE_DIR/share/icons/ragudesk.svg"
fi
if [[ -f assets/ragudesk-icon.png ]]; then
    cp assets/ragudesk-icon.png "$STAGE_DIR/share/icons/ragudesk.png"
fi
if [[ -d assets/devices ]]; then
    cp assets/devices/*.png "$STAGE_DIR/share/ragudesk/devices/" 2>/dev/null || true
fi
[[ -f LICENSE ]] && cp LICENSE "$STAGE_DIR/"
[[ -f README.md ]] && cp README.md "$STAGE_DIR/"

cat > "$STAGE_DIR/install.sh" <<'EOF'
#!/usr/bin/env bash
set -euo pipefail

PKG_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
BIN_DIR="$HOME/.local/bin"
APP_DIR="$HOME/.local/share/applications"
ICON_DIR="$HOME/.local/share/icons/hicolor/scalable/apps"
PNG_ICON_DIR="$HOME/.local/share/icons/hicolor/256x256/apps"
DEV_ASSETS_DIR="$HOME/.local/share/ragudesk/devices"

mkdir -p "$BIN_DIR" "$APP_DIR" "$ICON_DIR" "$PNG_ICON_DIR" "$DEV_ASSETS_DIR"
[[ -f "$PKG_DIR/bin/ragudesk" ]]        && install -m 0755 "$PKG_DIR/bin/ragudesk"        "$BIN_DIR/ragudesk"
[[ -f "$PKG_DIR/bin/ragudesk-host" ]]   && install -m 0755 "$PKG_DIR/bin/ragudesk-host"   "$BIN_DIR/ragudesk-host"
[[ -f "$PKG_DIR/bin/ragudesk-relay" ]]  && install -m 0755 "$PKG_DIR/bin/ragudesk-relay"  "$BIN_DIR/ragudesk-relay"
[[ -f "$PKG_DIR/bin/ragudesk-client" ]] && install -m 0755 "$PKG_DIR/bin/ragudesk-client" "$BIN_DIR/ragudesk-client"

if [[ -f "$PKG_DIR/share/icons/ragudesk.png" ]]; then
    cp "$PKG_DIR/share/icons/ragudesk.png" "$PNG_ICON_DIR/ragudesk.png"
fi
if [[ -f "$PKG_DIR/share/icons/ragudesk.svg" ]]; then
    cp "$PKG_DIR/share/icons/ragudesk.svg" "$ICON_DIR/ragudesk.svg"
fi
if [[ -d "$PKG_DIR/share/ragudesk/devices" ]]; then
    cp "$PKG_DIR"/share/ragudesk/devices/*.png "$DEV_ASSETS_DIR/" 2>/dev/null || true
fi
if [[ -f "$PKG_DIR/libexec/setup_wayland_uinput.sh" ]]; then
    mkdir -p "$HOME/.local/share/ragudesk"
    install -m 0755 "$PKG_DIR/libexec/setup_wayland_uinput.sh" "$HOME/.local/share/ragudesk/setup_wayland_uinput.sh"
fi

cat > "$APP_DIR/ragudesk.desktop" <<DESKTOP
[Desktop Entry]
Type=Application
Name=RaguDesk
Comment=Ultra-Low Latency Native Remote Desktop (60-120 FPS)
Exec=$BIN_DIR/ragudesk
Icon=ragudesk
Terminal=false
Categories=Network;RemoteAccess;
DESKTOP

echo "Installed RaguDesk into $BIN_DIR and $APP_DIR/ragudesk.desktop"

if [[ ! -r /dev/uhid || ! -w /dev/uhid || ! -r /dev/uinput || ! -w /dev/uinput ]]; then
    if [[ -f "$PKG_DIR/libexec/setup_wayland_uinput.sh" ]]; then
        echo ""
        echo "Configuring one-time Linux gaming input & native DualSense permissions (/dev/uinput & /dev/uhid)..."
        if [[ -n "${DISPLAY:-}${WAYLAND_DISPLAY:-}" ]] && command -v pkexec >/dev/null 2>&1; then
            pkexec bash "$PKG_DIR/libexec/setup_wayland_uinput.sh" || true
        elif command -v sudo >/dev/null 2>&1; then
            sudo bash "$PKG_DIR/libexec/setup_wayland_uinput.sh" || true
        fi
    fi
fi

if [[ -r /dev/uhid && -w /dev/uhid && -r /dev/uinput && -w /dev/uinput ]]; then
    echo "Native DualSense (/dev/uhid) & Wayland gaming input (/dev/uinput) permissions are ready."
else
    echo ""
    echo "Note: Native DualSense & Wayland gaming input setup was skipped."
    echo "You can enable it anytime in 1 click inside RaguDesk (Host or Settings)."
fi

echo ""
echo "Optional (X11): To enable Linux Virtual Monitor (VKMS Solo/Extend) without password prompts:"
echo "  sudo install -d -m 0755 /usr/local/libexec"
echo "  sudo install -o root -g root -m 0755 \"$PKG_DIR/libexec/ragudesk-vdisplay-helper\" /usr/local/libexec/ragudesk-vdisplay-helper"
echo "  echo \"$(whoami) ALL=(root) NOPASSWD: /usr/local/libexec/ragudesk-vdisplay-helper\" | sudo tee /etc/sudoers.d/ragudesk-vdisplay >/dev/null"
echo "  sudo chmod 0440 /etc/sudoers.d/ragudesk-vdisplay"
EOF
chmod +x "$STAGE_DIR/install.sh"

cat > "$STAGE_DIR/uninstall.sh" <<'EOF'
#!/usr/bin/env bash
set -euo pipefail

rm -f "$HOME/.local/bin/ragudesk" \
      "$HOME/.local/bin/ragudesk-host" \
      "$HOME/.local/bin/ragudesk-client" \
      "$HOME/.local/share/applications/ragudesk.desktop" \
      "$HOME/.local/share/icons/hicolor/scalable/apps/ragudesk.svg" \
      "$HOME/.local/share/icons/hicolor/256x256/apps/ragudesk.png" \
      "$HOME/.local/share/ragudesk/setup_wayland_uinput.sh"
rm -rf "$HOME/.local/share/ragudesk/devices"
echo "Removed user RaguDesk binaries and desktop entry."
EOF
chmod +x "$STAGE_DIR/uninstall.sh"

rm -f "$OUT_TAR" "${OUT_TAR}.sha256"
tar -C "$DIST_DIR" -czf "$OUT_TAR" "$PKG_NAME"
(cd "$DIST_DIR" && sha256sum "$(basename "$OUT_TAR")" > "$(basename "${OUT_TAR}.sha256")")
rm -rf "$STAGE_DIR"

echo "Linux release archive ready: $OUT_TAR"
ls -lh "$OUT_TAR"
