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
# Every name mentioned in a line start must carry a hash, and the build script's QEMU list must match.
[[ $(grep -cE '^[a-z0-9-]+\.patch( |$)' "$list") == "$n" ]] || { echo "FAIL a listed patch has no SHA-256"; rc=1; }
(( n >= 6 )) || { echo "FAIL fewer than 6 patches listed"; rc=1; }
for p in $(grep -E '^[a-z0-9-]+\.patch ' "$list" | cut -d' ' -f1); do
  grep -q "$p" "$root/scripts/build-qemu-reims.sh" || { echo "FAIL $p not applied by build-qemu-reims.sh"; rc=1; }
done
[[ $rc == 0 ]] && echo PASS
exit $rc
