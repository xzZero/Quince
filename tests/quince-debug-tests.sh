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
echo "ok: quince-debug"
