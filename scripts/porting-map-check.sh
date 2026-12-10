#!/bin/bash
# Checks docs/quince-analysis/porting-map.md against the repo: every file under the mapped
# trees needs a row (a row ending in / covers its directory), and delete rows must be gone.
# Usage: scripts/porting-map-check.sh <map>   (run inside the repo)
set -u
map=$(realpath "${1:?usage: porting-map-check.sh <map>}") || exit 2
cd "$(git rev-parse --show-toplevel)" || exit 2
trees=(src tests scripts packaging .github/workflows .github/actions)
fail=0
declare -A row
# Table rows: | `path` | verdict | phase | notes |
while IFS='|' read -r _ path verdict _; do
    path=$(tr -d '` ' <<<"$path"); verdict=$(tr -d ' ' <<<"$verdict")
    case $path in ''|Path|-*) continue ;; esac
    case $verdict in
        builds|port|replace) [ -e "$path" ] || echo "warning: no such file: $path" >&2 ;;
        delete) [ -e "$path" ] && { echo "delete row still exists: $path"; fail=1; } ;;
        *) echo "bad verdict '$verdict': $path"; fail=1 ;;
    esac
    row[$path]=1
done < <(grep '^|' "$map")
while IFS= read -r f; do
    [ -e "$f" ] || continue   # deleted in the work tree but not yet staged
    p=$f; covered=${row[$f]:-}
    while [ -z "$covered" ] && [ "$p" != "${p%/*}" ]; do p=${p%/*}; covered=${row[$p/]:-}; done
    [ -n "$covered" ] || { echo "no row: $f"; fail=1; }
done < <(git ls-files -co --exclude-standard -- "${trees[@]}")
exit $fail
