#!/usr/bin/env bash
set -euo pipefail

export COPYFILE_DISABLE=1

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="$ROOT_DIR/build"
DIST_DIR="$ROOT_DIR/dist"
APP_NAME="RaguDesk.app"
APP_DIR="$BUILD_DIR/$APP_NAME"
LOCAL_APP="$HOME/Applications/$APP_NAME"
VERSION="${VERSION:-2.0.0}"
DEPLOYMENT_TARGET="${MACOSX_DEPLOYMENT_TARGET:-12.0}"
INSTALL_LOCAL=0
UNIVERSAL=0
CREATE_DMG=0

for arg in "$@"; do
    case "$arg" in
        --install) INSTALL_LOCAL=1 ;;
        --universal) UNIVERSAL=1 ;;
        --dmg) CREATE_DMG=1 ;;
        *)
            echo "Unknown option: $arg" >&2
            echo "Usage: $0 [--install] [--universal] [--dmg]" >&2
            exit 1
            ;;
    esac
done

if [[ "$(uname -s)" != "Darwin" ]]; then
    echo "Error: build_macos.sh must be run on macOS (detected $(uname -s))." >&2
    exit 1
fi

if ! command -v clang++ >/dev/null 2>&1 || ! xcrun --find clang++ >/dev/null 2>&1; then
    echo "Error: clang++ / Xcode Command Line Tools not found." >&2
    echo "Install them by running: xcode-select --install" >&2
    exit 1
fi

STAGE_DIR="$(mktemp -d "${TMPDIR:-/tmp}/ragudesk_mac_build.XXXXXX")"
cleanup() {
    rm -rf "$STAGE_DIR"
}
trap cleanup EXIT

STAGE_OBJ="$STAGE_DIR/obj"
STAGE_APP="$STAGE_DIR/$APP_NAME"
STAGE_MACOS="$STAGE_APP/Contents/MacOS"
STAGE_RES="$STAGE_APP/Contents/Resources"
mkdir -p "$STAGE_OBJ" "$STAGE_MACOS" "$STAGE_RES"

ARCH_FLAGS=()
ARCH_LABEL="$(uname -m)"
if [[ "$UNIVERSAL" == "1" ]]; then
    ARCH_FLAGS=(-arch arm64 -arch x86_64)
    ARCH_LABEL="universal"
fi

NCPU="$(sysctl -n hw.ncpu 2>/dev/null || echo 4)"
COMMON_FLAGS=(-std=c++20 ${ARCH_FLAGS[@]+"${ARCH_FLAGS[@]}"} "-mmacosx-version-min=$DEPLOYMENT_TARGET" -O3 -Wall -Wextra "-I$ROOT_DIR")

CORE_SRCS=(
    "$ROOT_DIR/core/crypto.cpp"
    "$ROOT_DIR/core/audio_codec.cpp"
    "$ROOT_DIR/core/net_socket.cpp"
    "$ROOT_DIR/core/discovery.cpp"
    "$ROOT_DIR/core/fec.cpp"
    "$ROOT_DIR/core/congestion.cpp"
    "$ROOT_DIR/core/stun.cpp"
    "$ROOT_DIR/core/relay.cpp"
    "$ROOT_DIR/core/video_transport.cpp"
    "$ROOT_DIR/core/session.cpp"
    "$ROOT_DIR/core/trust_store.cpp"
    "$ROOT_DIR/core/usbip_tunnel.cpp"
    "$ROOT_DIR/core/host_engine.cpp"
)

OPUS_FLAGS=()
OPUS_LIBS=()
CORE_SRCS+=("$ROOT_DIR/platform/common/opus_codec.cpp")

opus_supports_target() {
    local lib_path="$1"
    if [[ "$UNIVERSAL" != "1" ]]; then
        return 0
    fi
    if [[ -z "$lib_path" || ! -e "$lib_path" ]]; then
        return 1
    fi
    local archs
    archs="$(lipo -archs "$lib_path" 2>/dev/null || lipo -info "$lib_path" 2>/dev/null || true)"
    if [[ "$archs" == *arm64* && "$archs" == *x86_64* ]]; then
        return 0
    fi
    return 1
}

if command -v pkg-config >/dev/null 2>&1 && pkg-config --exists opus; then
    _opus_lib_dir="$(pkg-config --variable=libdir opus 2>/dev/null || true)"
    _opus_lib="${_opus_lib_dir}/libopus.dylib"
    [[ -e "$_opus_lib" ]] || _opus_lib="${_opus_lib_dir}/libopus.a"
    if opus_supports_target "$_opus_lib"; then
        # shellcheck disable=SC2207
        OPUS_FLAGS=(-DRAGUDESK_HAVE_OPUS=1 $(pkg-config --cflags opus))
        # shellcheck disable=SC2207
        OPUS_LIBS=($(pkg-config --libs opus))
    else
        echo "[macOS] Skipping single-arch pkg-config libopus for --universal build (falling back to IMA-ADPCM)."
    fi
elif [[ -f "/opt/homebrew/opt/opus/include/opus/opus.h" ]]; then
    _opus_lib="/opt/homebrew/opt/opus/lib/libopus.dylib"
    [[ -e "$_opus_lib" ]] || _opus_lib="/opt/homebrew/opt/opus/lib/libopus.a"
    if opus_supports_target "$_opus_lib"; then
        OPUS_FLAGS=(-DRAGUDESK_HAVE_OPUS=1 "-I/opt/homebrew/opt/opus/include")
        OPUS_LIBS=("-L/opt/homebrew/opt/opus/lib" -lopus)
    else
        echo "[macOS] Skipping single-arch Homebrew libopus for --universal build (falling back to IMA-ADPCM)."
    fi
elif [[ -f "/usr/local/opt/opus/include/opus/opus.h" ]]; then
    _opus_lib="/usr/local/opt/opus/lib/libopus.dylib"
    [[ -e "$_opus_lib" ]] || _opus_lib="/usr/local/opt/opus/lib/libopus.a"
    if opus_supports_target "$_opus_lib"; then
        OPUS_FLAGS=(-DRAGUDESK_HAVE_OPUS=1 "-I/usr/local/opt/opus/include")
        OPUS_LIBS=("-L/usr/local/opt/opus/lib" -lopus)
    else
        echo "[macOS] Skipping single-arch /usr/local libopus for --universal build (falling back to IMA-ADPCM)."
    fi
fi

MM_SRCS=(
    "$ROOT_DIR/platform/macos/mac_videotoolbox.mm"
    "$ROOT_DIR/platform/macos/mac_metal_view.mm"
    "$ROOT_DIR/platform/macos/mac_audio.mm"
    "$ROOT_DIR/platform/macos/mac_gamepad_client.mm"
    "$ROOT_DIR/platform/macos/mac_host.mm"
    "$ROOT_DIR/platform/macos/mac_controls.mm"
    "$ROOT_DIR/platform/macos/mac_file_manager.mm"
    "$ROOT_DIR/platform/macos/mac_client_window.mm"
    "$ROOT_DIR/platform/macos/mac_app_main.mm"
)

OBJ_FILES=()
PIDS=()

wait_slot() {
    while (( ${#PIDS[@]} >= NCPU )); do
        local pid="${PIDS[0]}"
        PIDS=("${PIDS[@]:1}")
        wait "$pid"
    done
}

echo "[1/4] Compiling C++20 Core Engine (${#CORE_SRCS[@]} files, arch=${ARCH_LABEL}, -j$NCPU)..."
for src in "${CORE_SRCS[@]}"; do
    obj="$STAGE_OBJ/$(basename "${src%.cpp}").o"
    OBJ_FILES+=("$obj")
    clang++ "${COMMON_FLAGS[@]}" ${OPUS_FLAGS[@]+"${OPUS_FLAGS[@]}"} -c "$src" -o "$obj" &
    PIDS+=($!)
    wait_slot
done

echo "[2/4] Compiling Native Objective-C++ (${#MM_SRCS[@]} files, Cocoa + Metal + VideoToolbox + AudioToolbox)..."
for src in "${MM_SRCS[@]}"; do
    obj="$STAGE_OBJ/$(basename "${src%.mm}").o"
    OBJ_FILES+=("$obj")
    clang++ "${COMMON_FLAGS[@]}" ${OPUS_FLAGS[@]+"${OPUS_FLAGS[@]}"} -fobjc-arc -c "$src" -o "$obj" &
    PIDS+=($!)
    wait_slot
done

for pid in ${PIDS[@]+"${PIDS[@]}"}; do
    wait "$pid"
done

echo "[3/4] Linking & bundling $APP_NAME (macOS >= $DEPLOYMENT_TARGET, $ARCH_LABEL)..."
clang++ -std=c++20 ${ARCH_FLAGS[@]+"${ARCH_FLAGS[@]}"} "-mmacosx-version-min=$DEPLOYMENT_TARGET" -O3 -fobjc-arc "${OBJ_FILES[@]}" \
    -framework Cocoa \
    -framework Metal \
    -framework QuartzCore \
    -framework VideoToolbox \
    -framework CoreMedia \
    -framework CoreVideo \
    -framework CoreGraphics \
    -framework ApplicationServices \
    -framework AudioToolbox \
    -framework CoreAudio \
    -framework IOKit \
    -framework GameController \
    -framework CoreHaptics \
    -weak_framework ScreenCaptureKit \
    ${OPUS_LIBS[@]+"${OPUS_LIBS[@]}"} \
    -o "$STAGE_MACOS/RaguDesk"

cp "$ROOT_DIR/platform/macos/Info.plist" "$STAGE_APP/Contents/Info.plist"
printf 'APPL????' > "$STAGE_APP/Contents/PkgInfo"

ICON_PNG="$ROOT_DIR/assets/ragudesk-icon.png"
if [[ -f "$ICON_PNG" ]]; then
    cp "$ICON_PNG" "$STAGE_RES/ragudesk-icon.png"
fi
if [[ -d "$ROOT_DIR/assets/devices" ]]; then
    mkdir -p "$STAGE_RES/devices"
    cp "$ROOT_DIR"/assets/devices/*.png "$STAGE_RES/devices/" 2>/dev/null || true
fi
if [[ -f "$ICON_PNG" ]] && command -v sips >/dev/null 2>&1 && command -v iconutil >/dev/null 2>&1; then
    ICONSET_DIR="$STAGE_DIR/AppIcon.iconset"
    mkdir -p "$ICONSET_DIR"
    sips -z 16 16     "$ICON_PNG" --out "$ICONSET_DIR/icon_16x16.png" >/dev/null
    sips -z 32 32     "$ICON_PNG" --out "$ICONSET_DIR/icon_16x16@2x.png" >/dev/null
    sips -z 32 32     "$ICON_PNG" --out "$ICONSET_DIR/icon_32x32.png" >/dev/null
    sips -z 64 64     "$ICON_PNG" --out "$ICONSET_DIR/icon_32x32@2x.png" >/dev/null
    sips -z 128 128   "$ICON_PNG" --out "$ICONSET_DIR/icon_128x128.png" >/dev/null
    sips -z 256 256   "$ICON_PNG" --out "$ICONSET_DIR/icon_128x128@2x.png" >/dev/null
    sips -z 256 256   "$ICON_PNG" --out "$ICONSET_DIR/icon_256x256.png" >/dev/null
    sips -z 512 512   "$ICON_PNG" --out "$ICONSET_DIR/icon_256x256@2x.png" >/dev/null
    sips -z 512 512   "$ICON_PNG" --out "$ICONSET_DIR/icon_512x512.png" >/dev/null
    cp "$ICON_PNG" "$ICONSET_DIR/icon_512x512@2x.png"
    iconutil -c icns "$ICONSET_DIR" -o "$STAGE_RES/AppIcon.icns" || true
fi

xattr -cr "$STAGE_APP" 2>/dev/null || true
codesign --force --deep --sign - "$STAGE_APP"
codesign --verify --deep --strict "$STAGE_APP"

mkdir -p "$BUILD_DIR"
rm -rf "$APP_DIR"
ditto --noextattr --noqtn "$STAGE_APP" "$APP_DIR"
find "$APP_DIR" -name '._*' -delete 2>/dev/null || true
xattr -cr "$APP_DIR" 2>/dev/null || true

if [[ "$CREATE_DMG" == "1" ]]; then
    echo "[4/4] Packaging macOS DMG ($ARCH_LABEL)..."
    mkdir -p "$DIST_DIR"
    DMG_STAGE="$STAGE_DIR/dmg_root"
    DMG_OUT="$DIST_DIR/RaguDesk-${VERSION}-macOS-${ARCH_LABEL}.dmg"
    mkdir -p "$DMG_STAGE"
    ditto --noextattr --noqtn "$APP_DIR" "$DMG_STAGE/$APP_NAME"
    ln -s /Applications "$DMG_STAGE/Applications"
    rm -f "$DMG_OUT"

    dmg_ok=0
    for attempt in 1 2 3; do
        if hdiutil create -volname "RaguDesk" -srcfolder "$DMG_STAGE" -ov -format UDZO "$DMG_OUT"; then
            dmg_ok=1
            break
        fi
        echo "hdiutil retry $attempt/3..." >&2
        sleep 2
    done
    if [[ "$dmg_ok" != "1" ]]; then
        echo "Error: hdiutil failed to create DMG." >&2
        exit 1
    fi
    shasum -a 256 "$DMG_OUT" > "${DMG_OUT}.sha256"
    echo "DMG created: $DMG_OUT"
fi

if [[ "$INSTALL_LOCAL" == "1" ]]; then
    mkdir -p "$HOME/Applications"
    rm -rf "$LOCAL_APP"
    ditto --noextattr --noqtn "$STAGE_APP" "$LOCAL_APP"
    xattr -cr "$LOCAL_APP" 2>/dev/null || true
    codesign --verify --deep --strict "$LOCAL_APP"
    echo "Installed signed local bundle (APFS): $LOCAL_APP"
    echo "Run with: open \"$LOCAL_APP\""
else
    echo "Success! Built and verified native bundle: $APP_DIR"
fi
