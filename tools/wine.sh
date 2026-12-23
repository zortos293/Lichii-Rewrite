#!/usr/bin/env bash
# Runs a cross-built Windows program. CTest calls this for the windows-cross preset.
set -euo pipefail

root="${LICHII_TOOLCHAIN_DIR:-$HOME/.local/share/lichii-toolchain}"
export WINEPREFIX="${WINEPREFIX:-$root/wine-prefix}"
export WINEDEBUG="${WINEDEBUG:--all}"
# Without these, the first start offers to download Mono and Gecko.
export WINEDLLOVERRIDES="${WINEDLLOVERRIDES:-mscoree,mshtml=}"

mkdir -p "$WINEPREFIX"
exec 9>"$WINEPREFIX.lock"
flock 9
if [ ! -f "$WINEPREFIX/.ready" ]; then
    wineboot --init >/dev/null 2>&1 9>&-
    wineserver --wait 9>&-
    touch "$WINEPREFIX/.ready"
fi
flock --unlock 9
exec 9>&-

exec wine "$@"
