#!/bin/bash
# The staged asset tree (asset_dir(), K1): every path the code names exists, and nothing is
# staged under src/. Usage: quince-asset-tree-tests.sh <share/quince dir> <asset-tree.txt>
set -u
dir=${1:?asset dir}
list=${2:?asset-tree.txt}
fail=0
[ -d "$dir" ] || { echo "FAIL: no asset dir $dir"; exit 1; }
[ -s "$list" ] || { echo "FAIL: empty or missing list $list"; exit 1; }
while IFS= read -r rel || [ -n "$rel" ]; do
    [ -z "$rel" ] && continue
    if [ -e "$dir/$rel" ]; then echo "ok: $rel"; else echo "FAIL: missing $rel"; fail=1; fi
done < "$list"
if [ -e "$dir/src" ]; then echo "FAIL: a staged path starts with src/"; fail=1; fi
exit $fail
