#!/usr/bin/env bash
# Throwaway check of a QEMU that scripts/build-qemu-reims.sh built (or the P0 A3 local build): no disk,
# no network, no VM files, the guest paused (-S) for 8 s under KVM. Passes when
#   1. -device help lists reims-graphics-pci;
#   2. q35 with -accel kvm runs the 8 s without exiting early;
#   3. QMP query-kvm answers "enabled": true.
# Usage: test-qemu-reims.sh QEMU     (scratch under $TMPDIR)
set -uo pipefail

qemu=${1:?usage: test-qemu-reims.sh QEMU}
: "${TMPDIR:?set TMPDIR (scratch dir)}"
command -v nc >/dev/null && nc -h 2>&1 | grep -q -- -U || { echo "needs netcat-openbsd (nc -U)" >&2; exit 1; }
fail() { echo "FAIL $*"; exit 1; }

"$qemu" -device help 2>&1 | grep -q 'reims-graphics-pci' || fail "no reims-graphics-pci in -device help"

dir=$(mktemp -d "$TMPDIR/qemu-reims.XXXXXX") || fail "mktemp"
trap 'kill "$pid" 2>/dev/null; rm -rf "$dir"' EXIT
sock=$dir/q.sock
timeout 8 "$qemu" -machine q35 -accel kvm -nodefaults -display none -m 512 -smp 1 -S \
  -qmp "unix:$sock,server=on,wait=off" >"$dir/log" 2>&1 &
pid=$!
for _ in $(seq 40); do [[ -S $sock ]] && break; sleep 0.1; done
[[ -S $sock ]] || fail "no QMP socket: $(cat "$dir/log")"
# QMP over nc -U (netcat-openbsd, stock on Ubuntu); the commands are sent together after the greeting.
reply=$( { printf '{"execute":"qmp_capabilities"}\n{"execute":"query-kvm"}\n'; sleep 1; } | nc -U -w3 "$sock")
echo "$reply" | grep -q '"enabled": *true' || fail "query-kvm: $reply"
wait "$pid"
code=$?
[[ $code == 124 ]] || fail "QEMU exited $code before 8 s: $(cat "$dir/log")"
echo PASS
