#!/bin/bash
# Runs the guest wsmacpath tool (with sh) against the vector table shared with wsmac_paths_tests.
set -u
tool=$1
vectors=$2
export WSMAC_SHARES=$3   # the share table wsmacpath reads (C2 installs /usr/local/wsmac/shares)
# L-215: wsmacpath checks /Volumes/<name> with readlink. This host has no /Volumes: a readlink stub
# answers like C2's links, except for the names in STUB_REAL_VOLUMES (real macOS volumes).
stubs=$(mktemp -d /tmp/wsmacpath-stubs.XXXXXXXX)
trap 'case "$stubs" in /tmp/wsmacpath-stubs.*) rm -rf -- "$stubs" ;; esac' EXIT
cat > "$stubs/readlink" <<'EOF2'
#!/bin/sh
case $1 in /Volumes/*) ;; *) exit 1 ;; esac
n=${1#/Volumes/}
case ",${STUB_REAL_VOLUMES-}," in *",$n,"*) exit 1 ;; esac
printf '/Users/wsm/Windows/%s\n' "$n"
EOF2
chmod +x "$stubs/readlink"
export PATH="$stubs:$PATH" STUB_REAL_VOLUMES=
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
# L-215: a real macOS volume named like a share is not the share. -w refuses it (the share stays
# reachable as ~/Windows/<name>); -u gives the share's folder instead of the clashing /Volumes name.
export STUB_REAL_VOLUMES=E,WSMac-share
out=$(sh "$tool" -w /Volumes/E/x 2>&1); rc=$?
[ $rc -eq 1 ] || { echo "FAIL clash -w: exit $rc [$out]"; fail=1; }
case $out in *"/Volumes/E is a macOS volume, not the WSMac share; use ~/Windows/E"*) ;; *) echo "FAIL clash -w message [$out]"; fail=1 ;; esac
[ "$(sh "$tool" -w '~/Windows/E/x')" = 'E:\x' ] || { echo "FAIL clash ~/Windows"; fail=1; }
[ "$(sh "$tool" -u 'E:\x')" = /Users/wsm/Windows/E/x ] || { echo "FAIL clash -u: [$(sh "$tool" -u 'E:\x')]"; fail=1; }
[ "$(sh "$tool" -u 'H:\WSMac-share\inner\y')" = /Volumes/inner/y ] || { echo "FAIL clash -u other share"; fail=1; }
[ "$(sh "$tool" -w /Volumes/D/z)" = 'D:\z' ] || { echo "FAIL clash -w other share"; fail=1; }
export STUB_REAL_VOLUMES=
[ "$count" -ge 30 ] || { echo "only $count vectors read"; fail=1; }
[ $fail -eq 0 ] && echo "wsmacpath-tests: $count vectors ok"
exit $fail
