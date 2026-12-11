#!/bin/bash
# Runs the guest quincepath tool (with /bin/dash) against the vector table shared with wsmac_paths_tests.
set -u
tool=$1
vectors=$2
export WSMAC_SHARES=$3   # the share table quincepath reads (C2 installs /usr/local/wsmac/shares)
run() { /bin/dash "$tool" "$@"; }
# L-215: quincepath checks /Volumes/<name> with readlink. This host has no /Volumes: a readlink stub
# answers like C2's links, except for the names in STUB_REAL_VOLUMES (real macOS volumes).
work=$(mktemp -d "${TMPDIR:?}/quincepath-tests.XXXXXXXX")
trap 'rm -rf -- "$work"' EXIT
cat > "$work/readlink" <<'EOF2'
#!/bin/sh
case $1 in /Volumes/*) ;; *) exit 1 ;; esac
n=${1#/Volumes/}
case ",${STUB_REAL_VOLUMES-}," in *",$n,"*) exit 1 ;; esac
printf '/Users/wsm/Windows/%s\n' "$n"
EOF2
chmod +x "$work/readlink"
export PATH="$work:$PATH" STUB_REAL_VOLUMES=
fail=0
count=0
while IFS=$'\t' read -r mode input expected; do
    expected=${expected%$'\r'}
    case $mode in ''|'#'*) continue ;; esac
    count=$((count + 1))
    if got=$(run "-$mode" "$input" 2>"$work/err"); then :; else got='!'
        grep -qxF "quincepath: $input: not in a shared folder" "$work/err" ||
            { echo "FAIL -$mode [$input]: wrong error text: $(cat "$work/err")"; fail=1; }
    fi
    [ "$got" = "$expected" ] || { echo "FAIL -$mode [$input] expected [$expected] got [$got]"; fail=1; }
done < "$vectors"
check() { [ "$2" = "$3" ] || { echo "FAIL $1: expected [$3] got [$2]"; fail=1; }; }
# -g is the default; usage errors exit 2; ':' and '\' are plain name characters on Linux.
check "default mode" "$(run /home/u/Quince-share/x)" /Volumes/Quince-share/x
run 2>/dev/null; check "no argument" $? 2
run -u x 2>/dev/null; check "WSL flag" $? 2
check "-l colon" "$(run -l /Volumes/Quince-share/a:b)" /home/u/Quince-share/a:b
check "-l backslash" "$(run -l '/Volumes/data/a\b')" '/mnt/data/a\b'
check "-l share root" "$(run -l '/Volumes/proj b')" '/home/u/Code/proj b'
check "-g dot" "$(run -g /home/u/Quince-share/./x 2>/dev/null || echo '!')" '!'
check "-g control char" "$(run -g "/home/u/Quince-share/a$(printf '\001')b" 2>/dev/null || echo '!')" '!'
# Nested shares: the deepest root wins; a sibling with the same prefix is not inside.
printf 'outer\t/s/\ninner\t/s/in\n' > "$work/nested"
check "nested inner" "$(WSMAC_SHARES=$work/nested run /s/in/x)" /Volumes/inner/x
check "nested outer" "$(WSMAC_SHARES=$work/nested run /s/inx)" /Volumes/outer/inx
check "nested back" "$(WSMAC_SHARES=$work/nested run -l /Volumes/outer/y)" /s/y
# L-215: a real macOS volume named like a share is not the share. -l refuses it (the share stays
# reachable as ~/Windows/<name>); -g gives the share's folder instead of the clashing /Volumes name.
export STUB_REAL_VOLUMES=data,Quince-share
out=$(run -l /Volumes/data/x 2>&1); rc=$?
check "clash -l exit" $rc 1
case $out in *"/Volumes/data is a macOS volume, not the Quince share; use ~/Windows/data"*) ;; *) echo "FAIL clash -l message [$out]"; fail=1 ;; esac
check "clash ~/Windows" "$(run -l '~/Windows/data/x')" /mnt/data/x
check "clash -g" "$(run -g /mnt/data/x)" /Users/wsm/Windows/data/x
check "clash -g other share" "$(run -g '/home/u/Code/proj b/y')" '/Volumes/proj b/y'
check "clash -l other share" "$(run -l '/Volumes/proj b/z')" '/home/u/Code/proj b/z'
export STUB_REAL_VOLUMES=
[ "$count" -ge 14 ] || { echo "only $count vectors read"; fail=1; }
[ $fail -eq 0 ] && echo "wsmacpath-tests: $count vectors ok"
exit $fail
