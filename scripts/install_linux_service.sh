#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
UNIT_DIR="${HOME}/.config/systemd/user"
APP_DIR="${HOME}/.local/share/applications"

mkdir -p "$UNIT_DIR" "$APP_DIR"

cat > "$UNIT_DIR/ragudesk-host.service" <<EOF
[Unit]
Description=RaguDesk Native Low-Latency Remote Desktop Host
After=graphical-session.target

[Service]
Type=simple
PassEnvironment=DISPLAY WAYLAND_DISPLAY XDG_SESSION_TYPE XDG_CURRENT_DESKTOP DBUS_SESSION_BUS_ADDRESS XDG_RUNTIME_DIR
ExecStart=${ROOT_DIR}/build/ragudesk-host --fps 60 --bitrate 25 --codec h264
Restart=on-failure
RestartSec=3

[Install]
WantedBy=default.target
EOF

cat > "$APP_DIR/ragudesk.desktop" <<EOF
[Desktop Entry]
Type=Application
Name=RaguDesk
Comment=Ultra-Low Latency Native Remote Desktop (60-120 FPS)
Exec=${ROOT_DIR}/build/ragudesk
Icon=ragudesk
Terminal=false
Categories=Network;RemoteAccess;
EOF

echo "Created:"
echo "  $UNIT_DIR/ragudesk-host.service"
echo "  $APP_DIR/ragudesk.desktop"
echo ""
echo "To enable headless host auto-start:"
echo "  systemctl --user daemon-reload && systemctl --user enable --now ragudesk-host.service"
