#!/usr/bin/env bash
set -euo pipefail

if [[ "${EUID:-$(id -u)}" -ne 0 ]]; then
    echo "Ejecuta este script con sudo: sudo bash $0"
    exit 1
fi

SHARE_USER="${SUDO_USER:-$USER}"
SHARE_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
LAN_IP="$(ip -4 -o addr show scope global 2>/dev/null | awk '{print $4}' | cut -d/ -f1 | head -n1 || true)"

cat > /etc/samba/smb.conf << EOF
[global]
   workgroup = WORKGROUP
   server string = RaguOS
   security = user
   map to guest = Bad User
   server min protocol = SMB2
   vfs objects = fruit streams_xattr
   fruit:metadata = stream
   fruit:model = MacSamba
   fruit:posix_rename = yes
   fruit:veto_appledouble = no
   fruit:wipe_intentionally_left_blank_rfork = yes
   fruit:delete_empty_adfiles = yes

[ragudesk]
   comment = RaguDesk Project
   path = $SHARE_DIR
   browseable = yes
   read only = no
   guest ok = yes
   force user = $SHARE_USER
   force group = $SHARE_USER
   create mask = 0664
   directory mask = 0775
EOF

if [[ -n "${SMB_PASS:-}" ]]; then
    printf '%s\n%s\n' "$SMB_PASS" "$SMB_PASS" | smbpasswd -a -s "$SHARE_USER"
else
    echo "Configurando contraseña Samba para usuario '$SHARE_USER' (opcional, también permite invitado):"
    smbpasswd -a "$SHARE_USER" || true
fi
smbpasswd -e "$SHARE_USER" || true

mkdir -p /etc/avahi/services
cat > /etc/avahi/services/smb.service << 'EOF'
<?xml version="1.0" standalone='no'?>
<!DOCTYPE service-group SYSTEM "avahi-service.dtd">
<service-group>
  <name replace-wildcards="yes">%h</name>
  <service>
    <type>_smb._tcp</type>
    <port>445</port>
  </service>
  <service>
    <type>_device-info._tcp</type>
    <port>0</port>
  </service>
</service-group>
EOF

testparm -s
systemctl enable --now smb avahi-daemon
smbclient //127.0.0.1/ragudesk -N -c "ls"

echo ""
echo "Compartido listo. En tu MacBook abre Finder -> Cmd+K -> smb://${LAN_IP:-<linux-ip>}/ragudesk"
