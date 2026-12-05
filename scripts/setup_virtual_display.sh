#!/usr/bin/env bash
set -euo pipefail

if [[ "${EUID}" -ne 0 ]]; then
    echo "Please run as root (sudo bash $0)" >&2
    exit 1
fi

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
TARGET_USER="${SUDO_USER:-$USER}"
if ! id "$TARGET_USER" >/dev/null 2>&1; then
    echo "Target user not found: $TARGET_USER" >&2
    exit 1
fi

install -d -m 0755 /usr/local/libexec
install -o root -g root -m 0755 "$SCRIPT_DIR/novadesk-vdisplay-helper" /usr/local/libexec/ragudesk-vdisplay-helper

TMP_SUDO=$(mktemp)
trap 'rm -f "$TMP_SUDO"' EXIT
printf '%s ALL=(root) NOPASSWD: /usr/local/libexec/ragudesk-vdisplay-helper\n' "$TARGET_USER" > "$TMP_SUDO"
chmod 0440 "$TMP_SUDO"
visudo -cf "$TMP_SUDO"
install -o root -g root -m 0440 "$TMP_SUDO" /etc/sudoers.d/ragudesk-vdisplay

rm -f /etc/modules-load.d/novadesk-vkms.conf
install -d -m 0755 /etc/modprobe.d
printf 'options vkms enable_cursor=1\n' > /etc/modprobe.d/ragudesk-vkms.conf
chmod 0644 /etc/modprobe.d/ragudesk-vkms.conf

echo "RaguDesk Virtual Display helper installed for user '$TARGET_USER'."
