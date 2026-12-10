#!/usr/bin/env bash
# Prints the `remove` command of every LEDGER.tsv line, newest first.
# With --run and a typed "yes" it runs them. Touches nothing outside the ledger.
# Override the ledger path with QUINCE_LEDGER (used for tests).
set -u
ledger=${QUINCE_LEDGER:-$HOME/Working_2/.quince-dev/LEDGER.tsv}
[ -f "$ledger" ] || { echo "no ledger: $ledger" >&2; exit 1; }
mapfile -t cmds < <(tail -n +2 "$ledger" | awk -F'\t' 'NF>=6 && $6!="" {print $6}' | tac)
for c in "${cmds[@]}"; do printf '%s\n' "$c"; done
[ "${1:-}" = "--run" ] || exit 0
[ "${#cmds[@]}" -gt 0 ] || exit 0
read -r -p "Run the ${#cmds[@]} commands above? Type yes: " a
[ "$a" = yes ] || { echo aborted; exit 1; }
for c in "${cmds[@]}"; do echo "+ $c"; bash -c "$c" || echo "failed: $c" >&2; done
