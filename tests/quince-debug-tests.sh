#!/bin/bash
# quince-debug: no arguments gives rc 1 and a usage text naming exactly the Linux verbs;
# doctor prints only "ok: "/"fail: " lines and exits 1 exactly when one is "fail: ".
# Usage: quince-debug-tests.sh <quince-debug>
set -u
bin=${1:?quince-debug}
fail() { echo "FAIL: $*"; exit 1; }
out=$("$bin" 2>&1); rc=$?
[ "$rc" -eq 1 ] || fail "no arguments: rc $rc, want 1"
verbs=$(sed -n 's/^  quince-debug \([a-z-]*\).*/\1/p' <<<"$out" | tr '\n' ' ')
[ "$verbs" = "doctor vm-cmd apps " ] || fail "usage verbs: '$verbs'"
for v in import open launch register-shell bench compositor-verify inspect qmp; do
    grep -qw -- "quince-debug $v" <<<"$out" && fail "usage lists deleted verb $v"
done
out=$("$bin" doctor 2>&1); rc=$?
[ -n "$out" ] || fail "doctor printed nothing"
grep -qvE '^(ok|fail): ' <<<"$out" && fail "doctor line without ok:/fail: prefix: $out"
if grep -q '^fail: ' <<<"$out"; then want=1; else want=0; fi
[ "$rc" -eq "$want" ] || fail "doctor rc $rc, want $want"
"$bin" bogus >/dev/null 2>&1; [ "$?" -eq 1 ] || fail "unknown verb must exit 1"

# Sandbox: own HOME/XDG/root under CTest's TMPDIR; a fake reims-ctl, never the real one.
sb=$(mktemp -d "${TMPDIR:-/tmp}/quince-debug-test.XXXXXX") || fail "mktemp"
trap 'rm -rf "$sb"' EXIT
run() { env -u REIMS_ACCEL HOME="$sb/home" XDG_DATA_HOME="$sb/data" XDG_CONFIG_HOME="$sb/config" XDG_CACHE_HOME="$sb/cache" \
    XDG_RUNTIME_DIR="$sb/run" QUINCE_ROOT="$sb/root" "$@"; }
mkdir -p "$sb/home" "$sb/run"

# A data root not made yet (before setup): free space of its parent, never "0 GiB free"; no reims-ctl.
out=$(run "$bin" doctor 2>&1)
grep -q "GiB free for $sb/root" <<<"$out" || fail "storage line missing: $out"
grep -q '^[a-z]*: 0 GiB free' <<<"$out" && fail "false 0 GiB free: $out"
grep -qE 'reims-ctl not found|no Vulkan ICD' <<<"$out" || fail "no-reims-ctl Vulkan line: $out"
[ "$(grep -c -i vulkan <<<"$out")" -le 1 ] || fail "Vulkan checked twice: $out"

# TCG: the KVM line is not a fail.
out=$(run env REIMS_ACCEL=tcg "$bin" doctor 2>&1)
grep -q '^ok: TCG (slow)' <<<"$out" || fail "TCG line: $out"
grep -q 'kvm' <<<"$out" && grep '^fail: .*kvm' <<<"$out" && fail "TCG must not fail on /dev/kvm"

# reims-ctl present (fake): the GPU line comes from its list.
mkdir -p "$sb/root/cache/cargo/bin"
printf '#!/bin/sh\necho " 1. Fake GPU  [10de:1430]  fake.json"\n' >"$sb/root/cache/cargo/bin/reims-ctl"
chmod +x "$sb/root/cache/cargo/bin/reims-ctl"
out=$(run "$bin" doctor 2>&1)
grep -q '^ok: reims-ctl lists 1 GPU(s), first: Fake GPU' <<<"$out" || fail "reims-ctl GPU line: $out"

# apps on a missing root: valid JSON-ish output, rc 0, no directory made.
rm -rf "$sb/root"
run "$bin" apps >/dev/null 2>&1 || fail "apps rc"
[ ! -e "$sb/root" ] || fail "apps created the data root"
echo "ok: quince-debug"
