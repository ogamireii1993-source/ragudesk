#!/usr/bin/env bash
set -euo pipefail

export PATH="/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin:${PATH:-}"

if [[ "${EUID}" -ne 0 ]]; then
    echo "Please run as root (pkexec bash $0)" >&2
    exit 1
fi

install -d -m 0755 /etc/modules-load.d
cat > /etc/modules-load.d/ragudesk.conf <<'EOF'
# Persist kernel modules required for RaguDesk Wayland input, virtual Xbox 360, and native DualSense/DS4
uinput
uhid
EOF
chmod 0644 /etc/modules-load.d/ragudesk.conf

install -d -m 0755 /etc/udev/rules.d
# Remove legacy 85-* rule (ordered after 73-seat-late.rules, which skipped uaccess ACL on /dev/uhid)
rm -f /etc/udev/rules.d/85-ragudesk-uinput.rules
cat > /etc/udev/rules.d/65-ragudesk-input.rules <<'EOF'
# Grant local desktop session users read/write access to /dev/uinput for Wayland gaming input & virtual Xbox 360 gamepads
KERNEL=="uinput", MODE="0660", TAG+="uaccess"
# Grant local desktop session users read/write access to /dev/uhid for virtual DualSense (054c:0ce6) & DualShock 4 (054c:09cc)
KERNEL=="uhid", MODE="0660", TAG+="uaccess"
# Grant direct raw HID access to Sony DualSense / DualSense Edge / DualShock 4 controllers (USB & Bluetooth)
KERNEL=="hidraw*", ATTRS{idVendor}=="054c", ATTRS{idProduct}=="0ce6", MODE="0660", TAG+="uaccess"
KERNEL=="hidraw*", ATTRS{idVendor}=="054c", ATTRS{idProduct}=="0df2", MODE="0660", TAG+="uaccess"
KERNEL=="hidraw*", ATTRS{idVendor}=="054c", ATTRS{idProduct}=="09cc", MODE="0660", TAG+="uaccess"
KERNEL=="hidraw*", ATTRS{idVendor}=="054c", ATTRS{idProduct}=="05c4", MODE="0660", TAG+="uaccess"
KERNEL=="hidraw*", KERNELS=="*054C:0CE6*", MODE="0660", TAG+="uaccess"
KERNEL=="hidraw*", KERNELS=="*054C:0DF2*", MODE="0660", TAG+="uaccess"
KERNEL=="hidraw*", KERNELS=="*054C:09CC*", MODE="0660", TAG+="uaccess"
KERNEL=="hidraw*", KERNELS=="*054C:05C4*", MODE="0660", TAG+="uaccess"
# Sunshine/inputtino-style explicit libinput classification for virtual USB keyboard & mouse
SUBSYSTEM=="input", KERNEL=="event*", ATTRS{name}=="RaguDesk Keyboard passthrough", ENV{ID_INPUT}="1", ENV{ID_INPUT_KEYBOARD}="1"
SUBSYSTEM=="input", KERNEL=="event*", ATTRS{name}=="RaguDesk Mouse passthrough", ENV{ID_INPUT}="1", ENV{ID_INPUT_MOUSE}="1"
# Prevent joydev from exposing the fallback RaguDesk Virtual Pointer as a phantom gamepad (/dev/input/js*)
SUBSYSTEM=="input", KERNEL=="js*", ATTRS{name}=="RaguDesk Virtual Pointer", MODE="0000", ENV{ID_INPUT_JOYSTICK}=""
EOF
chmod 0644 /etc/udev/rules.d/65-ragudesk-input.rules

if command -v modprobe >/dev/null 2>&1; then
    modprobe uinput || true
    modprobe uhid || true
fi
if command -v udevadm >/dev/null 2>&1; then
    udevadm control --reload-rules
    udevadm trigger --action=change --sysname-match=uinput --sysname-match=uhid || true
    udevadm trigger --action=change --subsystem-match=hidraw || true
    udevadm settle --timeout=3 || true
fi

# Fallback for minimal/non-logind systems where uaccess did not grant an ACL to the invoking user
TARGET_UID="${PKEXEC_UID:-${SUDO_UID:-}}"
if [[ "${TARGET_UID}" =~ ^[0-9]+$ ]] && [[ "${TARGET_UID}" != "0" ]] && command -v setfacl >/dev/null 2>&1; then
    for dev in /dev/uhid /dev/uinput; do
        if [[ -e "${dev}" ]]; then
            need_acl=1
            if command -v getfacl >/dev/null 2>&1; then
                acl_out="$(getfacl -p -n "${dev}" 2>/dev/null || true)"
                if grep -Eq "^user:${TARGET_UID}:rw" <<< "${acl_out}"; then
                    need_acl=0
                fi
            fi
            if [[ "${need_acl}" -eq 1 ]]; then
                setfacl -m "u:${TARGET_UID}:rw" "${dev}" || true
            fi
        fi
    done
fi

echo "Installed /etc/modules-load.d/ragudesk.conf and /etc/udev/rules.d/65-ragudesk-input.rules for /dev/uinput, /dev/uhid, and Sony hidraw gaming input."
