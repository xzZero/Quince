#!/usr/bin/env bash
# Q1: the QEMU scripts parse, and QEMU-SOURCES.txt names real patches with their SHA-256, no WHPX.
# Usage: qemu-scripts-tests.sh REPO_ROOT
set -uo pipefail
root=${1:?repo root}
rc=0
for s in build-qemu-reims.sh test-qemu-reims.sh; do
  bash -n "$root/scripts/$s" || { echo "FAIL syntax $s"; rc=1; }
done
list=$root/packaging/patches/QEMU-SOURCES.txt
n=0
while read -r name sum; do
  n=$((n+1))
  [[ $name != qemu-whpx* ]] || { echo "FAIL whpx patch listed: $name"; rc=1; }
  [[ -f $root/packaging/patches/$name ]] || { echo "FAIL missing $name"; rc=1; continue; }
  [[ $(sha256sum "$root/packaging/patches/$name" | cut -d' ' -f1) == "$sum" ]] || { echo "FAIL sha256 $name"; rc=1; }
done < <(grep -E '^[a-z0-9-]+\.patch [0-9a-f]{64}$' "$list")
[[ $(grep -ciE '^[^ ]*\.patch' "$list") == "$n" ]] || { echo "FAIL a listed patch has no SHA-256"; rc=1; }
# --check-sources must die on each kind of bad line (it runs the parse only: no tools, no network).
bad=$(mktemp -d "${TMPDIR:?set TMPDIR}/q1bad.XXXXXX") || exit 1
for v in 's/^qemu-usb-kbd-1ms.patch .*/qemu-usb-kbd-1ms.patch/' 's/^\(qemu-usb-kbd-1ms.patch [0-9a-f]\{63\}\).*/\1/' \
  's/^\(qemu-usb-kbd-1ms.patch [0-9a-f]*\)/\U\1/' 's/$/ /;/^qemu-usb/!s/ $//' 's/^qemu-usb-kbd-1ms/Qemu_usb-kbd-1ms/' 's/^qemu-usb-kbd-1ms.patch .*/&\r/'; do
  mkdir -p "$bad/s" "$bad/packaging/patches"; cp "$root/scripts/build-qemu-reims.sh" "$bad/s/"; cp "$root/scripts/reims-pins.env" "$bad/s/" 2>/dev/null
  sed "$v" "$list" >"$bad/packaging/patches/QEMU-SOURCES.txt"; cp "$root"/packaging/patches/*.patch "$bad/packaging/patches/"
  mkdir -p "$bad/scripts"; cp "$bad/s/"* "$bad/scripts/"
  bash "$bad/scripts/build-qemu-reims.sh" --check-sources >/dev/null 2>&1 && { echo "FAIL --check-sources accepted: $v"; rc=1; }
done
rm -rf "$bad"
bash "$root/scripts/build-qemu-reims.sh" --check-sources >/dev/null || { echo "FAIL --check-sources rejects the real list"; rc=1; }
(( n >= 6 )) || { echo "FAIL fewer than 6 patches listed"; rc=1; }
# The build script reads the list from QEMU-SOURCES.txt: no patch name of its own, so no stale extras or order drift.
grep -vE '^\s*#' "$root/scripts/build-qemu-reims.sh" | grep -E '(qemu|metal2vulkan|reims-vgpu)-[a-z0-9-]+\.patch' &&
  { echo "FAIL build-qemu-reims.sh hard-codes patch names"; rc=1; }
[[ $rc == 0 ]] && echo PASS
exit $rc
