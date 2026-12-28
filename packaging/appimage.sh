#!/bin/sh
# Builds puke-x86_64.AppImage: puke_gui and puke_render with the libraries
# they need, as one file that runs on Linux systems as new as this one or
# newer (it uses this system's C library). Build it on the oldest system
# you want it to run on.
#
#   packaging/appimage.sh [WORK_DIR]       (default: build-appimage)
#
# Extra CMake options go in CMAKE_ARGS, e.g. on Ubuntu 22.04:
#   CMAKE_ARGS=-DCMAKE_PREFIX_PATH=$HOME/.local/ocio-2.1 packaging/appimage.sh
# Built against the libraries from packaging/deps.sh, it's much smaller:
#   CMAKE_ARGS=-DCMAKE_PREFIX_PATH=$PWD/build-deps/prefix packaging/appimage.sh
#
# It downloads linuxdeploy and its Qt plugin, the versions below, checked
# against their SHA-256 sums.
set -eu

LINUXDEPLOY=https://github.com/linuxdeploy/linuxdeploy/releases/download/1-alpha-20251107-1/linuxdeploy-x86_64.AppImage
LINUXDEPLOY_SHA256=c20cd71e3a4e3b80c3483cef793cda3f4e990aca14014d23c544ca3ce1270b4d
QT_PLUGIN=https://github.com/linuxdeploy/linuxdeploy-plugin-qt/releases/download/1-alpha-20250213-1/linuxdeploy-plugin-qt-x86_64.AppImage
QT_PLUGIN_SHA256=15106be885c1c48a021198e7e1e9a48ce9d02a86dd0a1848f00bdbf3c1c92724

src=$(cd "$(dirname "$0")/.." && pwd)
work=$(mkdir -p "${1:-$src/build-appimage}" && cd "${1:-$src/build-appimage}" && pwd)

# puke, installed into the AppImage's folder as if into /usr. No Python
# module: it's tied to one Python version (pip installs it instead).
# shellcheck disable=SC2086
cmake -S "$src" -B "$work/build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX=/usr \
    -DPUKE_PYTHON=OFF -DPUKE_TESTS=OFF ${CMAKE_ARGS:-}
cmake --build "$work/build"
rm -rf "$work/AppDir"
DESTDIR="$work/AppDir" cmake --install "$work/build"

fetch() {  # url sha256 file
    if [ ! -f "$3" ] || ! echo "$2  $3" | sha256sum -c --status; then
        curl -fL --retry 3 -o "$3.part" "$1"
        echo "$2  $3.part" | sha256sum -c --quiet || { echo "$3: checksum mismatch" >&2; exit 1; }
        mv "$3.part" "$3"
        chmod +x "$3"
    fi
}
mkdir -p "$work/tools"
fetch "$LINUXDEPLOY" "$LINUXDEPLOY_SHA256" "$work/tools/linuxdeploy-x86_64.AppImage"
fetch "$QT_PLUGIN" "$QT_PLUGIN_SHA256" "$work/tools/linuxdeploy-plugin-qt-x86_64.AppImage"

# The Qt plugin finds Qt through qmake; the tools run without FUSE.
export QMAKE="${QMAKE:-$(command -v qmake6 || echo /usr/lib/qt6/bin/qmake)}"
export APPIMAGE_EXTRACT_AND_RUN=1
export PATH="$work/tools:$PATH"
export LINUXDEPLOY_OUTPUT_VERSION="$(sed -n 's/^CMAKE_PROJECT_VERSION:STATIC=//p' "$work/build/CMakeCache.txt")"
cd "$work"
linuxdeploy-x86_64.AppImage --appdir AppDir \
    --executable AppDir/usr/bin/puke_render \
    --desktop-file AppDir/usr/share/applications/puke.desktop \
    --icon-file AppDir/usr/share/icons/hicolor/scalable/apps/puke.svg \
    --custom-apprun "$src/packaging/AppRun" \
    --plugin qt --output appimage
echo "built: $(ls "$work"/puke-*.AppImage)"
