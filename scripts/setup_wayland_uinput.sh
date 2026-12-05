#!/usr/bin/env bash
set -euo pipefail

if [[ "${EUID}" -ne 0 ]]; then
    echo "Please run as root (sudo bash $0)" >&2
    exit 1
fi

install -d -m 0755 /etc/udev/rules.d
cat > /etc/udev/rules.d/85-ragudesk-uinput.rules <<'EOF'
# Grant local desktop session users read/write access to /dev/uinput for Wayland gaming input
KERNEL=="uinput", MODE="0660", TAG+="uaccess"
# Sunshine/inputtino-style explicit libinput classification for virtual USB keyboard & mouse
SUBSYSTEM=="input", KERNEL=="event*", ATTRS{name}=="RaguDesk Keyboard passthrough", ENV{ID_INPUT}="1", ENV{ID_INPUT_KEYBOARD}="1"
SUBSYSTEM=="input", KERNEL=="event*", ATTRS{name}=="RaguDesk Mouse passthrough", ENV{ID_INPUT}="1", ENV{ID_INPUT_MOUSE}="1"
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

echo "Installed /etc/udev/rules.d/85-ragudesk-uinput.rules for Sunshine-style /dev/uinput gaming input."
