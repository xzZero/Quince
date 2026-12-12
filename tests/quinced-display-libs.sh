#!/bin/bash
# quinced links libwayland-client (P3) and no toolkit or other display library. Usage: quinced-display-libs.sh <quinced>
set -u
bin=${1:?quinced}
[ -x "$bin" ] || { echo "FAIL: $bin is not an executable"; exit 1; }
libs=$(ldd "$bin") || { echo "FAIL: ldd $bin"; exit 1; }
grep -q 'libwayland-client' <<<"$libs" || { echo "FAIL: libwayland-client is not linked"; exit 1; }
if bad=$(grep -iE 'libgtk|libX11|libxcb|libwebkit|libEGL' <<<"$libs"); then
    echo "FAIL: toolkit or display libraries linked:"; echo "$bad"; exit 1
fi
echo "ok: libwayland-client, no toolkit libraries"
