#!/bin/bash
# quinced is headless: it links no display or toolkit library. Usage: quinced-no-display-libs.sh <quinced>
set -u
bin=${1:?quinced}
[ -x "$bin" ] || { echo "FAIL: $bin is not an executable"; exit 1; }
libs=$(ldd "$bin") || { echo "FAIL: ldd $bin"; exit 1; }
if bad=$(grep -iE 'wayland|X11|xcb|gtk|webkit' <<<"$libs"); then
    echo "FAIL: display libraries linked:"; echo "$bad"; exit 1
fi
echo "ok: no display libraries"
