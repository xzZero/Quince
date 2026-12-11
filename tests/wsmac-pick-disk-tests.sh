#!/bin/bash
# P3 R2 (TD-18): wsm-pick-disk.sh against a fake diskutil. MOCK_DISKS lists the internal physical
# disks as "name:bytes:volume" words (volume may be empty).
set -uo pipefail
export PATH="/usr/bin:$PATH"
script=$(realpath "$1")
base=$(mktemp -d "${TMPDIR:-/tmp}/wsm-pick-disk-tests.XXXXXXXX")
cleanup() {
    case "$base" in */wsm-pick-disk-tests.*) rm -rf -- "$base";; *) exit 1;; esac
}
trap cleanup EXIT
mkdir -p "$base/mock"
export PATH="$base/mock:$PATH"
export WSM_DISK_LOG="$base/disk.log"
cat > "$base/mock/diskutil" <<'MOCK'
#!/bin/sh
case "$1 $2" in
    "list internal")
        for w in $MOCK_DISKS; do echo "/dev/${w%%:*} (internal, physical):"; done ;;
    "list /dev/"*|"info /dev/"*)
        for w in $MOCK_DISKS; do
            name=${w%%:*}; rest=${w#*:}; bytes=${rest%%:*}; vol=${rest#*:}
            [ "/dev/$name" = "$2" ] || continue
            if [ "$1" = info ]; then
                echo "   Disk Size:                 1 GB ($bytes Bytes) (exactly 1 512-Byte-Units)"
            else
                echo "   0:      GUID_partition_scheme                        *$bytes   $name"
                [ -n "$vol" ] && echo "   1:                 Apple_HFS $vol                 $bytes   ${name}s1"
            fi
        done ;;
    *) exit 90 ;;
esac
MOCK
chmod +x "$base/mock/diskutil"

fail=0
check() {   # name expected_output expected_rc
    local out rc
    out=$(sh "$script" 137438953472); rc=$?
    if [ "$out" != "$2" ] || [ "$rc" != "$3" ]; then echo "FAIL $1: out='$out' rc=$rc"; fail=1; fi
}

export MOCK_DISKS="disk0:1073741824:OPENCORE disk1:17179869184:Installer disk2:137438953472: disk3:209715200:WSMPAYLOAD"
check one_match disk2 0
grep -q "chose /dev/disk2 (137438953472 bytes)" "$WSM_DISK_LOG" || { echo "FAIL log: no choice line"; fail=1; }
grep -q "^/dev/disk2 " "$WSM_DISK_LOG" || { echo "FAIL log: no diskutil line"; fail=1; }

export MOCK_DISKS="disk0:1073741824:OPENCORE disk2:137438953472: disk4:137438953472:"
check two_same_size "" 1

export MOCK_DISKS="disk0:1073741824:OPENCORE disk2:68719476736:"
check no_match "" 1

# The right size but an installer on it: never chosen.
export MOCK_DISKS="disk1:137438953472:Installer"
check installer_same_size "" 1

out=$(sh "$script" "12x"); rc=$?
[ "$rc" = 2 ] && [ -z "$out" ] || { echo "FAIL bad_argument: rc=$rc"; fail=1; }

[ "$fail" = 0 ] && echo "wsmac-pick-disk-tests passed"
exit "$fail"
