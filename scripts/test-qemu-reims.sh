#!/usr/bin/env bash
# Throwaway checks of a QEMU that scripts/build-qemu-reims.sh built (P3 M3.6): no disk, no
# network, no VM files, the guest paused (-S), 8 s each. Run in Git Bash or MSYS2.
#   1. WHPX alone (P0 Step 4b): no "Failed to create a virtual processor".
#   2. reims-graphics-pci on each GPU, chosen as reims-ctl chooses one (MESA_VK_DEVICE_SELECT and
#      VK_LOADER_DEVICE_SELECT): no "rvg_graphics_device_create".
# Usage: test-qemu-reims.sh QEMU_EXE ROM VENDOR:DEVICE...   (e.g. 10de:1c82 8086:3e92)
set -uo pipefail

qemu=$1 rom=$2
shift 2
base=(-accel whpx -nodefaults -display none -m 512 -smp 1 -S)
fail=0

# run NAME [ENV...] -- ARGS...: QEMU for 8 s, its output in $log.
run() {
  local name=$1 envs=()
  shift
  while [[ $1 != -- ]]; do envs+=("$1"); shift; done
  shift
  log="$(mktemp)"
  env "${envs[@]}" REIMS_VGPU_LOG=info timeout 8 "$qemu" "$@" >"$log" 2>&1
  local code=$?
  echo "--- $name: exit $code (124 = still running at 8 s)"
  cat "$log"
}

run whpx -- "${base[@]}"
if grep -q "Failed to create a virtual processor" "$log"; then fail=1; echo "FAIL whpx"; fi

for id in "$@"; do
  vendor=${id%%:*} device=${id##*:}
  run "reims-graphics-pci on $id" MESA_VK_DEVICE_SELECT="$id" \
    VK_LOADER_DEVICE_SELECT="0x$vendor:0x$device" -- \
    "${base[@]}" -device "reims-graphics-pci,romfile=$rom"
  if grep -qE "rvg_graphics_device_create|refused it" "$log"; then fail=1; echo "FAIL $id"; fi
done
[[ $fail == 0 ]] && echo "PASS" || echo "FAILED"
exit $fail
