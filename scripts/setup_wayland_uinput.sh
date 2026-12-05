#!/usr/bin/env bash
set -euo pipefail

if [[ "${EUID}" -ne 0 ]]; then
    echo "Please run as root (sudo bash $0)" >&2
    exit 1
fi

install -d -m 0755 /etc/udev/rules.d
cat > /etc/udev/rules.d/85-ragudesk-uinput.rules <<'EOF'
# Grant local desktop session users read/write access to /dev/uinput for Wayland input injection
KERNEL=="uinput", MODE="0660", TAG+="uaccess"
# Prevent joydev from exposing the fallback RaguDesk Virtual Pointer as a phantom gamepad (/dev/input/js*)
SUBSYSTEM=="input", KERNEL=="js*", ATTRS{name}=="RaguDesk Virtual Pointer", MODE="0000", ENV{ID_INPUT_JOYSTICK}=""
EOF
chmod 0644 /etc/udev/rules.d/85-ragudesk-uinput.rules

if command -v modprobe >/dev/null 2>&1; then
    modprobe uinput || true
fi
if command -v udevadm >/dev/null 2>&1; then
    udevadm control --reload-rules
    udevadm trigger /dev/uinput || true
fi

echo "Installed /etc/udev/rules.d/85-ragudesk-uinput.rules for Wayland /dev/uinput gaming input."
