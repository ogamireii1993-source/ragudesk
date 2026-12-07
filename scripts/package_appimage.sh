#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
VERSION="${VERSION:-2.0.0}"
ARCH="$(uname -m)"
DIST_DIR="$ROOT_DIR/dist"
APPDIR="$DIST_DIR/_AppDir"
OUT_APPIMAGE="$DIST_DIR/RaguDesk-${VERSION}-linux-${ARCH}.AppImage"

cd "$ROOT_DIR"
make -j"$(nproc 2>/dev/null || echo 4)" all

rm -rf "$APPDIR"
mkdir -p \
    "$APPDIR/usr/bin" \
    "$APPDIR/usr/lib" \
    "$APPDIR/usr/share/applications" \
    "$APPDIR/usr/share/icons/hicolor/scalable/apps" \
    "$APPDIR/usr/share/icons/hicolor/256x256/apps" \
    "$APPDIR/usr/share/ragudesk/devices" \
    "$APPDIR/usr/libexec/ragudesk"

for b in ragudesk ragudesk-host ragudesk-client ragudesk-relay; do
    if [[ -f "build/$b" ]]; then
        install -m 0755 "build/$b" "$APPDIR/usr/bin/$b"
    fi
done

install -m 0644 packaging/linux/ragudesk.desktop "$APPDIR/ragudesk.desktop"
sed 's|^Exec=.*|Exec=ragudesk|' packaging/linux/ragudesk.desktop > "$APPDIR/ragudesk.desktop"
cp "$APPDIR/ragudesk.desktop" "$APPDIR/usr/share/applications/ragudesk.desktop"

if [[ -f assets/ragudesk-icon.svg ]]; then
    install -m 0644 assets/ragudesk-icon.svg "$APPDIR/ragudesk.svg"
    install -m 0644 assets/ragudesk-icon.svg "$APPDIR/usr/share/icons/hicolor/scalable/apps/ragudesk.svg"
fi
if [[ -f assets/ragudesk-icon.png ]]; then
    install -m 0644 assets/ragudesk-icon.png "$APPDIR/.DirIcon"
    install -m 0644 assets/ragudesk-icon.png "$APPDIR/ragudesk.png"
    install -m 0644 assets/ragudesk-icon.png "$APPDIR/usr/share/icons/hicolor/256x256/apps/ragudesk.png"
fi
if [[ -d assets/devices ]]; then
    cp assets/devices/*.png "$APPDIR/usr/share/ragudesk/devices/" 2>/dev/null || true
    chmod 0644 "$APPDIR"/usr/share/ragudesk/devices/*.png 2>/dev/null || true
fi
if [[ -f scripts/setup_wayland_uinput.sh ]]; then
    install -m 0755 scripts/setup_wayland_uinput.sh "$APPDIR/usr/share/ragudesk/setup_wayland_uinput.sh"
fi
if [[ -f scripts/novadesk-vdisplay-helper ]]; then
    install -m 0755 scripts/novadesk-vdisplay-helper "$APPDIR/usr/libexec/ragudesk/ragudesk-vdisplay-helper"
fi

cat > "$APPDIR/AppRun" <<'APPRUN'
#!/usr/bin/env bash
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
export LD_LIBRARY_PATH="$HERE/usr/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export PATH="$HERE/usr/bin:$PATH"

case "${1:-}" in
    --host)
        shift
        exec "$HERE/usr/bin/ragudesk-host" "$@"
        ;;
    --client)
        shift
        if [[ -x "$HERE/usr/bin/ragudesk-client" ]]; then
            exec "$HERE/usr/bin/ragudesk-client" "$@"
        fi
        exec "$HERE/usr/bin/ragudesk" "$@"
        ;;
    --relay)
        shift
        exec "$HERE/usr/bin/ragudesk-relay" "$@"
        ;;
    --probe|--pin|--port|--fps|--bitrate|--codec|--display|--res|--backend|--virtual-*|--no-*|-h|--help)
        exec "$HERE/usr/bin/ragudesk-host" "$@"
        ;;
    *)
        if [[ -x "$HERE/usr/bin/ragudesk" ]]; then
            exec "$HERE/usr/bin/ragudesk" "$@"
        fi
        exec "$HERE/usr/bin/ragudesk-host" "$@"
        ;;
esac
APPRUN
chmod 0755 "$APPDIR/AppRun"

# Bundle FFmpeg (libavcodec, libavutil, libswscale, libswresample) + non-core codec libraries
# so the AppImage runs across Ubuntu, Debian, Fedora 43/44/45, Arch, and openSUSE
# without FFmpeg SONAME mismatches, while keeping host GPU/Wayland/GTK4/PipeWire native.
should_keep_on_host() {
    local base="$1"
    case "$base" in
        linux-vdso.so*|ld-linux*.so*) return 0 ;;
        libc.so*|libm.so*|libmvec.so*|libpthread.so*|libdl.so*|librt.so*|libresolv.so*|libanl.so*|libutil.so*|libnsl.so*|libcrypt.so*) return 0 ;;
        libstdc++.so*|libgcc_s.so*) return 0 ;;
        libva*.so*|libdrm*.so*|libcuda*.so*|libnvidia*.so*) return 0 ;;
        libGL*.so*|libEGL*.so*|libGLES*.so*|libvulkan*.so*|libgbm.so*|libglapi.so*|libwayland-*.so*) return 0 ;;
        libX11*.so*|libXext.so*|libXtst.so*|libXfixes.so*|libXrandr.so*|libXi.so*|libXrender.so*|libXcursor.so*|libXdamage.so*|libXcomposite.so*|libXinerama.so*|libXau.so*|libXdmcp.so*|libxcb*.so*|libxkbcommon*.so*) return 0 ;;
        libpipewire-*.so*|libspa-*.so*|libpulse*.so*|libsndfile*.so*|libasyncns.so*|libapparmor.so*) return 0 ;;
        libdbus-*.so*|libsystemd.so*|libudev.so*|libcap.so*|libgcrypt.so*|libgpg-error.so*|liblz4.so*|libzstd.so*|liblzma.so*|libz.so*|libbz2.so*|libselinux.so*|libpcre2-*.so*|libblkid.so*|libmount.so*|libuuid.so*) return 0 ;;
        libgtk-4.so*|libgdk_pixbuf-*.so*|libgobject-2.0.so*|libglib-2.0.so*|libgio-2.0.so*|libgmodule-2.0.so*|libpango*.so*|libharfbuzz*.so*|libcairo*.so*|libgraphene-*.so*|libfontconfig.so*|libfreetype.so*|libexpat.so*|libfribidi.so*|libpixman-*.so*|libpng16.so*|libepoxy.so*|libthai.so*|libdatrie.so*) return 0 ;;
    esac
    return 1
}

copy_ffmpeg_deps() {
    local queue=()
    for root_bin in "$APPDIR/usr/bin/ragudesk-host" "$APPDIR/usr/bin/ragudesk" "$APPDIR/usr/bin/ragudesk-client"; do
        [[ -x "$root_bin" ]] || continue
        while IFS= read -r path; do
            [[ -n "$path" && -f "$path" ]] || continue
            local bn
            bn="$(basename "$path")"
            if [[ "$bn" == libavcodec.so* || "$bn" == libavfilter.so* || "$bn" == libavutil.so* || "$bn" == libswscale.so* || "$bn" == libopus.so* ]]; then
                queue+=("$path")
            fi
        done < <(ldd "$root_bin" 2>/dev/null | awk '/=> \// {print $3}')
    done

    local visited_file
    visited_file="$(mktemp)"
    local idx=0
    while [[ "$idx" -lt "${#queue[@]}" ]]; do
        local lib="${queue[$idx]}"
        idx=$((idx + 1))
        local bn
        bn="$(basename "$lib")"
        if grep -qxF "$bn" "$visited_file"; then
            continue
        fi
        echo "$bn" >> "$visited_file"
        if should_keep_on_host "$bn"; then
            continue
        fi
        cp -L -n "$lib" "$APPDIR/usr/lib/$bn"
        while IFS= read -r dep; do
            [[ -n "$dep" && -f "$dep" ]] || continue
            queue+=("$dep")
        done < <(LD_LIBRARY_PATH="$APPDIR/usr/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}" ldd "$APPDIR/usr/lib/$bn" 2>/dev/null | awk '/=> \// {print $3}')
    done
    rm -f "$visited_file"
}

copy_ffmpeg_deps
echo "[AppImage] Bundled $(find "$APPDIR/usr/lib" -maxdepth 1 -type f | wc -l) FFmpeg/codec libraries into usr/lib/"

APPIMAGETOOL_BIN="$(command -v appimagetool || true)"
if [[ -z "$APPIMAGETOOL_BIN" ]]; then
    APPIMAGETOOL_BIN="/tmp/appimagetool-${ARCH}.AppImage"
    if [[ ! -x "$APPIMAGETOOL_BIN" ]]; then
        echo "[AppImage] Downloading appimagetool (${ARCH})..."
        curl -fLsS "https://github.com/AppImage/appimagetool/releases/download/continuous/appimagetool-${ARCH}.AppImage" -o "$APPIMAGETOOL_BIN"
        chmod +x "$APPIMAGETOOL_BIN"
    fi
fi

rm -f "$OUT_APPIMAGE" "${OUT_APPIMAGE}.sha256"
ARCH="$ARCH" "$APPIMAGETOOL_BIN" --appimage-extract-and-run --no-appstream "$APPDIR" "$OUT_APPIMAGE"
chmod 0755 "$OUT_APPIMAGE"
(cd "$DIST_DIR" && sha256sum "$(basename "$OUT_APPIMAGE")" > "$(basename "${OUT_APPIMAGE}.sha256")")
rm -rf "$APPDIR"

echo "Linux AppImage ready: $OUT_APPIMAGE"
ls -lh "$OUT_APPIMAGE"
