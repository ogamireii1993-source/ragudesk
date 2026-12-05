#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
OUT_TAR="/tmp/ragudesk-v1.2-src.tar.gz"
LAN_IP="$(ip -4 -o addr show scope global 2>/dev/null | awk '{print $4}' | cut -d/ -f1 | head -n1 || true)"
USER_NAME="$(whoami)"

tar --exclude='build' --exclude='dist' --exclude='.git' --exclude='.DS_Store' -czf "$OUT_TAR" -C "$(dirname "$ROOT_DIR")" "$(basename "$ROOT_DIR")"

echo "================================================================="
echo "  RaguDesk v1.2 source archive ready: $OUT_TAR"
echo "================================================================="
echo ""
echo "Run these commands on your MacBook Terminal to build RaguDesk.app:"
echo ""
echo "  cd /Volumes/appremoto/v1.2 && bash scripts/build_macos.sh --install"
echo "  open ~/Applications/\"RaguDesk.app\""
echo ""
echo "Or via SCP tarball:"
echo "  scp ${USER_NAME}@${LAN_IP:-<linux-ip>}:${OUT_TAR} ~/Downloads/"
echo "  cd ~/Downloads && tar -xzf ragudesk-v1.2-src.tar.gz && cd v1.2"
echo "  bash scripts/build_macos.sh --install"
echo "  open ~/Applications/\"RaguDesk.app\""
