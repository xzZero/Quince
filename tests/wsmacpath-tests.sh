#!/bin/bash
# Runs the guest wsmacpath tool (with sh) against the vector table shared with wsmac_paths_tests.
set -u
tool=$1
vectors=$2
export WSMAC_SHARES=$3   # the share table wsmacpath reads (C2 installs /usr/local/wsmac/shares)
fail=0
count=0
while IFS=$'\t' read -r mode input expected; do
    expected=${expected%$'\r'}
    case $mode in ''|'#'*) continue ;; esac
    count=$((count + 1))
    if got=$(sh "$tool" "-$mode" "$input" 2>/tmp/wsmacpath-err.$$); then :; else got='!'
        grep -qF "wsmacpath: $input is not shared with macOS; add it in WSMac Settings > Sharing" /tmp/wsmacpath-err.$$ ||
            { echo "FAIL -$mode [$input]: wrong error text: $(cat /tmp/wsmacpath-err.$$)"; fail=1; }
    fi
    [ "$got" = "$expected" ] || { echo "FAIL -$mode [$input] expected [$expected] got [$got]"; fail=1; }
done < "$vectors"
rm -f /tmp/wsmacpath-err.$$
# -u is the default; usage errors exit 2.
[ "$(sh "$tool" 'C:\x')" = /Volumes/C/x ] || { echo "FAIL default mode"; fail=1; }
sh "$tool" 2>/dev/null; [ $? -eq 2 ] || { echo "FAIL no argument"; fail=1; }
sh "$tool" -q x 2>/dev/null; [ $? -eq 2 ] || { echo "FAIL bad flag"; fail=1; }
[ "$count" -ge 30 ] || { echo "only $count vectors read"; fail=1; }
[ $fail -eq 0 ] && echo "wsmacpath-tests: $count vectors ok"
exit $fail
