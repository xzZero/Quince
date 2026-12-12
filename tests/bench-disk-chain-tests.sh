#!/usr/bin/env bash
# P5 K1: bench-disk-chain.sh in dry mode makes, drops and runs nothing and prints the exact commands.
# Usage: bench-disk-chain-tests.sh SCRIPT
set -uo pipefail
s=${1:?script}
rc=0
fail() { echo "FAIL $*"; rc=1; }
export QUINCE_BENCH_DRY=1 QEMU_IMG=qemu-img QEMU=qemu-system-x86_64 QUINCE_BENCH=quince-bench
w=$(mktemp -d "${TMPDIR:?set TMPDIR}/k1dry.XXXXXX") || exit 1
trap 'rm -rf "$w"' EXIT

out=$(bash "$s" make L1 "$w/golden.qcow2" "$w/ov.qcow2") || fail "make L1 exit"
grep -qxF -- "qemu-img create -q -f qcow2 -F qcow2 -b $w/golden.qcow2 $w/ov.qcow2" <<<"$out" || fail "make L1 line: $out"
[[ -z $(ls -A "$w") ]] || fail "dry run made files: $(ls -A "$w")"
bash "$s" make L2 "$w/g" "$w/o" >/dev/null 2>&1 && fail "make accepted layout L2 (owner cut: L0 vs L1 only)"

out=$(bash "$s" probe "$w/ov.qcow2") || fail "probe exit"
[[ $(grep -c -- '-machine none -nodefaults' <<<"$out") == 2 ]] || fail "probe sets: $out"
grep -E '^C3 ' <<<"$out" | grep -qF -- '-set drive.disk.cache.direct=on -set drive.disk.aio=native -qmp stdio' || fail "probe C3: $out"
grep -qF -- 'if=none,id=disk,format=qcow2,file=' <<<"$out" || fail "probe drive id disk: $out"

bash "$s" row C2 "$w/r" >/dev/null 2>&1 && fail "row ran without TERMINAL_APP_ID"
out=$(TERMINAL_APP_ID=7 bash "$s" row C2 "$w/r") || fail "row exit"
grep -q 'quince-bench boot --runs 2 --cold --label K1-C2' <<<"$out" || fail "row boot: $out"
grep -q 'launch --app 7 --bundle com.apple.Terminal --proc Terminal --runs 2 --cold' <<<"$out" || fail "row launch: $out"
[[ $(grep -c 'quince-bench disk' <<<"$out") == 2 ]] || fail "row disk x2: $out"
bash "$s" row 'a/b' "$w/r" >/dev/null 2>&1 && fail "row accepted a name with /"

# --clean removes only what make listed, inside the dir.
mkdir -p "$w/c" && touch "$w/c/ov.qcow2" "$w/keep.qcow2"
printf '%s\n' "$w/c/ov.qcow2" "$w/keep.qcow2" >"$w/c/.bench-disk-chain.made"
unset QUINCE_BENCH_DRY
bash "$s" --clean "$w/c" >/dev/null 2>&1 || fail "--clean exit"
[[ ! -e $w/c/ov.qcow2 && -e $w/keep.qcow2 && ! -e $w/c/.bench-disk-chain.made ]] || fail "--clean removed the wrong files"
[[ $rc == 0 ]] && echo PASS
exit $rc
