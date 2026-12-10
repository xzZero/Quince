#!/bin/bash
# Runs scripts/quince-cleanup.sh against a fixture ledger under TMPDIR.
set -u
script=$(realpath "${1:-scripts/quince-cleanup.sh}")
work=$(mktemp -d "${TMPDIR:?TMPDIR must be set (CTest sets it)}/cleanup-test.XXXXXX")
trap 'rm -rf "$work"' EXIT
victim=$work/victim
fail=0
ck() { if [ "$2" = ok ]; then echo "ok: $1"; else echo "FAIL: $1"; fail=1; fi; }
touch "$victim"
printf 'date\tkind\twhat\twhere\tsize\tremove\n2026-12-10\tbuild\tfixture\t%s\t0\trm -f %s\n' "$victim" "$victim" > "$work/ledger.tsv"

out=$(QUINCE_LEDGER=$work/ledger.tsv bash "$script" </dev/null)
[ -e "$victim" ] && ck "print-only keeps file" ok || ck "print-only keeps file" no
[ "$out" = "rm -f $victim" ] && ck "print-only lists remove command" ok || ck "print-only lists remove command" no

echo no | QUINCE_LEDGER=$work/ledger.tsv bash "$script" --run >/dev/null 2>&1
[ -e "$victim" ] && ck "--run without yes keeps file" ok || ck "--run without yes keeps file" no

echo yes | QUINCE_LEDGER=$work/ledger.tsv bash "$script" --run >/dev/null 2>&1
[ ! -e "$victim" ] && ck "--run with yes deletes file" ok || ck "--run with yes deletes file" no
exit $fail
