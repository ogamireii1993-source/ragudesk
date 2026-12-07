#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
VERSION="${VERSION:-2.0.0}"
ARCH="$(uname -m)"

if [[ -z "${RPM_DISTRO_TAG:-}" ]]; then
    if [[ -r /etc/os-release ]]; then
        # shellcheck disable=SC1091
        source /etc/os-release
        if [[ "${ID:-}" == "fedora" && -n "${VERSION_ID:-}" ]]; then
            RPM_DISTRO_TAG="fc${VERSION_ID}"
        else
            RPM_DISTRO_TAG="${ID:-linux}${VERSION_ID:-}"
        fi
    else
        RPM_DISTRO_TAG="fedora"
    fi
fi

DIST_DIR="$ROOT_DIR/dist"
RPM_TOP="$DIST_DIR/_rpmbuild"
OUT_RPM="$DIST_DIR/RaguDesk-${VERSION}-${RPM_DISTRO_TAG}-${ARCH}.rpm"

cd "$ROOT_DIR"
make -j"$(nproc 2>/dev/null || echo 4)" all

rm -rf "$RPM_TOP"
mkdir -p "$RPM_TOP"/{BUILD,RPMS,SOURCES,SPECS,SRPMS}

cat > "$RPM_TOP/SPECS/ragudesk.spec" <<'SPEC'
%global debug_package %{nil}
%global _missing_build_ids_terminate_build 0

Name:           ragudesk
Version:        %{_ver}
Release:        1%{?dist}
Summary:        Ultra-low-latency native remote desktop & game streaming (60-120 FPS)
License:        MIT
URL:            https://github.com/ogamireii1993-source/ragudesk
Recommends:     wl-clipboard

%description
Native C++20 / GTK4 / PipeWire / VAAPI / NVENC remote desktop host and viewer
with Sony DualSense Adaptive Triggers, 4-channel HD Haptics, Wayland Portal,
and ChaCha20-Poly1305 end-to-end encryption.

%install
rm -rf %{buildroot}
mkdir -p \
    %{buildroot}%{_bindir} \
    %{buildroot}%{_datadir}/applications \
    %{buildroot}%{_datadir}/icons/hicolor/scalable/apps \
    %{buildroot}%{_datadir}/icons/hicolor/256x256/apps \
    %{buildroot}%{_datadir}/ragudesk/devices \
    %{buildroot}%{_datadir}/licenses/ragudesk \
    %{buildroot}%{_datadir}/doc/ragudesk \
    %{buildroot}%{_libexecdir}/ragudesk \
    %{buildroot}/usr/lib/udev/rules.d \
    %{buildroot}/usr/lib/modules-load.d

: > %{_builddir}/files.lst

for b in ragudesk ragudesk-host ragudesk-client ragudesk-relay; do
    if [ -f "%{_srcdir}/build/${b}" ]; then
        install -m 0755 "%{_srcdir}/build/${b}" "%{buildroot}%{_bindir}/${b}"
        echo "%{_bindir}/${b}" >> %{_builddir}/files.lst
    fi
done

install -m 0644 "%{_srcdir}/packaging/linux/ragudesk.desktop" "%{buildroot}%{_datadir}/applications/ragudesk.desktop"
echo "%{_datadir}/applications/ragudesk.desktop" >> %{_builddir}/files.lst

install -m 0644 "%{_srcdir}/packaging/linux/65-ragudesk-input.rules" "%{buildroot}/usr/lib/udev/rules.d/65-ragudesk-input.rules"
echo "/usr/lib/udev/rules.d/65-ragudesk-input.rules" >> %{_builddir}/files.lst

install -m 0644 "%{_srcdir}/packaging/linux/ragudesk-modules.conf" "%{buildroot}/usr/lib/modules-load.d/ragudesk.conf"
echo "/usr/lib/modules-load.d/ragudesk.conf" >> %{_builddir}/files.lst

if [ -f "%{_srcdir}/assets/ragudesk-icon.svg" ]; then
    install -m 0644 "%{_srcdir}/assets/ragudesk-icon.svg" "%{buildroot}%{_datadir}/icons/hicolor/scalable/apps/ragudesk.svg"
    echo "%{_datadir}/icons/hicolor/scalable/apps/ragudesk.svg" >> %{_builddir}/files.lst
fi
if [ -f "%{_srcdir}/assets/ragudesk-icon.png" ]; then
    install -m 0644 "%{_srcdir}/assets/ragudesk-icon.png" "%{buildroot}%{_datadir}/icons/hicolor/256x256/apps/ragudesk.png"
    echo "%{_datadir}/icons/hicolor/256x256/apps/ragudesk.png" >> %{_builddir}/files.lst
fi
if [ -d "%{_srcdir}/assets/devices" ]; then
    for img in "%{_srcdir}/assets/devices"/*.png; do
        [ -f "$img" ] || continue
        bn="$(basename "$img")"
        install -m 0644 "$img" "%{buildroot}%{_datadir}/ragudesk/devices/${bn}"
        echo "%{_datadir}/ragudesk/devices/${bn}" >> %{_builddir}/files.lst
    done
fi
if [ -f "%{_srcdir}/scripts/setup_wayland_uinput.sh" ]; then
    install -m 0755 "%{_srcdir}/scripts/setup_wayland_uinput.sh" "%{buildroot}%{_datadir}/ragudesk/setup_wayland_uinput.sh"
    echo "%{_datadir}/ragudesk/setup_wayland_uinput.sh" >> %{_builddir}/files.lst
fi
if [ -f "%{_srcdir}/scripts/novadesk-vdisplay-helper" ]; then
    install -m 0755 "%{_srcdir}/scripts/novadesk-vdisplay-helper" "%{buildroot}%{_libexecdir}/ragudesk/ragudesk-vdisplay-helper"
    echo "%{_libexecdir}/ragudesk/ragudesk-vdisplay-helper" >> %{_builddir}/files.lst
fi
if [ -f "%{_srcdir}/LICENSE" ]; then
    install -m 0644 "%{_srcdir}/LICENSE" "%{buildroot}%{_datadir}/licenses/ragudesk/LICENSE"
    echo "%{_datadir}/licenses/ragudesk/LICENSE" >> %{_builddir}/files.lst
fi
if [ -f "%{_srcdir}/README.md" ]; then
    install -m 0644 "%{_srcdir}/README.md" "%{buildroot}%{_datadir}/doc/ragudesk/README.md"
    echo "%{_datadir}/doc/ragudesk/README.md" >> %{_builddir}/files.lst
fi

%post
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

%postun
if command -v udevadm >/dev/null 2>&1; then
    udevadm control --reload-rules || true
fi
if command -v gtk-update-icon-cache >/dev/null 2>&1; then
    gtk-update-icon-cache -q -t -f /usr/share/icons/hicolor || true
fi

%files -f %{_builddir}/files.lst
SPEC

rpmbuild -bb \
    --define "_topdir $RPM_TOP" \
    --define "_ver ${VERSION//-/.}" \
    --define "_srcdir $ROOT_DIR" \
    "$RPM_TOP/SPECS/ragudesk.spec"

BUILT_RPM="$(find "$RPM_TOP/RPMS" -name '*.rpm' | head -n1)"
if [[ -z "$BUILT_RPM" || ! -f "$BUILT_RPM" ]]; then
    echo "Failed to locate built RPM inside $RPM_TOP/RPMS" >&2
    exit 1
fi

rm -f "$OUT_RPM" "${OUT_RPM}.sha256"
mv "$BUILT_RPM" "$OUT_RPM"
(cd "$DIST_DIR" && sha256sum "$(basename "$OUT_RPM")" > "$(basename "${OUT_RPM}.sha256")")
rm -rf "$RPM_TOP"

echo "Fedora/RPM package ready: $OUT_RPM"
ls -lh "$OUT_RPM"
