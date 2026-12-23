#!/usr/bin/env bash
# Takes a clean Ubuntu 24.04 machine to a working build. Safe to run again.
# Usage: tools/setup.sh [linux] [windows-cross] [android]     (default: linux windows-cross)
set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
[ "$#" -gt 0 ] || set -- linux windows-cross

if command -v apt-get >/dev/null; then
    packages=(ca-certificates cmake curl git libarchive-tools ninja-build python3 zstd
        libc6-dev libgcc-14-dev libstdc++-14-dev)
    for component in "$@"; do
        case "$component" in
        # Qt: link-time OpenGL, then what its offscreen and xcb platforms load at run time.
        linux) packages+=(libvulkan1 mesa-vulkan-drivers
            libgl-dev libopengl-dev libegl-dev libdbus-1-3 libfontconfig1 libglib2.0-0t64 libglib2.0-dev
            libxkbcommon0 libxkbcommon-x11-0 libxcb-cursor0 libxcb-icccm4 libxcb-image0 libxcb-keysyms1
            libxcb-randr0 libxcb-render-util0 libxcb-shape0 libxcb-xinerama0 libxcb-xkb1
            libxcb1-dev libxcb-randr0-dev libwayland-dev wayland-protocols glslang-tools
            xvfb xauth weston libpng-dev libpulse-dev) ;;
        windows-cross) packages+=(libdbus-1-3 libglib2.0-0t64 libgl1 libegl1 libfontconfig1 libxkbcommon0
            wine wine64 xvfb xauth) ;;
        esac
    done
    missing=()
    for package in "${packages[@]}"; do
        dpkg-query -W -f='${Status}' "$package" 2>/dev/null | grep -q '^install ok installed$' ||
            missing+=("$package")
    done
    if [ "${#missing[@]}" -gt 0 ]; then
        as_root=()
        [ "$(id -u)" -eq 0 ] || as_root=(sudo -n)
        "${as_root[@]}" env DEBIAN_FRONTEND=noninteractive apt-get update -q
        "${as_root[@]}" env DEBIAN_FRONTEND=noninteractive \
            apt-get install -q -y --no-install-recommends "${missing[@]}"
    fi
fi

exec python3 "$here/setup.py" "$@"
