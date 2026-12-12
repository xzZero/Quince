#!/bin/bash
# The Quince icon set: assets/icons/quince.svg and a PNG of exactly n x n for each hicolor size.
# Usage: quince-icon-tests.sh <assets/icons dir>
set -u
dir=${1:?icons dir}
fail=0
[ -s "$dir/quince.svg" ] || { echo "FAIL: no quince.svg"; fail=1; }
grep -q 'viewBox="0 0 512 512"' "$dir/quince.svg" 2>/dev/null || { echo "FAIL: quince.svg is not a 512x512 viewBox"; fail=1; }
grep -qi '<text' "$dir/quince.svg" 2>/dev/null && { echo "FAIL: quince.svg has text"; fail=1; }
for n in 16 32 48 64 128 256 512; do
    f="$dir/hicolor/${n}x${n}/apps/quince.png"
    # PNG signature, then the IHDR width and height (big-endian) at bytes 16..23.
    if [ ! -s "$f" ]; then echo "FAIL: missing $f"; fail=1; continue; fi
    sig=$(head -c 8 "$f" | od -An -tx1 | tr -d ' \n')
    wh=$(dd if="$f" bs=1 skip=16 count=8 2>/dev/null | od -An -tu1 -w8 | awk '{print $1*16777216+$2*65536+$3*256+$4 "x" $5*16777216+$6*65536+$7*256+$8}')
    if [ "$sig" = 89504e470d0a1a0a ] && [ "$wh" = "${n}x${n}" ]; then echo "ok: ${n}x${n}"; else echo "FAIL: $f is $sig $wh"; fail=1; fi
done
exit $fail
