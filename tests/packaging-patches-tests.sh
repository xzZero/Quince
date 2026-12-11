#!/usr/bin/env bash
# P8 B1: every patch in QEMU-SOURCES.txt exists, matches its SHA-256 and carries an SPDX line before its first diff.
set -u
root=${1:-.}
list=$root/packaging/patches/QEMU-SOURCES.txt
rc=0
fail() { echo "FAIL $*"; rc=1; }
declare -A seen
while read -r name sum; do
  seen[$name]=1
  f=$root/packaging/patches/$name
  [[ $name != qemu-whpx* && $name != qemu-usbdk* ]] || fail "windows patch listed: $name"
  [[ -f $f ]] || { fail "missing $name"; continue; }
  [[ $(sha256sum "$f" | cut -d' ' -f1) == "$sum" ]] || fail "sha256 $name"
  awk '/^diff --git/{exit} /SPDX-License-Identifier:/{found=1} END{exit !found}' "$f" || fail "no SPDX line before diff in $name"
done < <(grep -E '^\s*[a-z0-9-]+\.patch [0-9a-f]{64}$' "$list")
for p in qemu-reims-kernel70.patch reims-ctl-kernel70.patch; do [[ -n ${seen[$p]:-} ]] || fail "$p not listed"; done
grep -A2 "^Build helpers" "$list" | grep -q "scripts/cmake-sdl-wrapper.sh" || fail "cmake-sdl-wrapper.sh not listed under Build helpers"
bash -n "$root/scripts/cmake-sdl-wrapper.sh" || fail "cmake-sdl-wrapper.sh syntax"
exit $rc
