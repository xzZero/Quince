#!/bin/bash
# Dynamic resources D2: wsm-grow-disk.sh against a fake diskutil, plutil and sudo. The fake
# layout: / is on container disk3, whose store is disk0s2 on disk0; disk1 (OpenCore) and disk2
# (an installer) must never be named.
set -uo pipefail
export PATH="/usr/bin:$PATH"
script=$(realpath "$1")
base=$(mktemp -d "${TMPDIR:-/tmp}/wsmac-grow-disk-tests.XXXXXXXX")
cleanup() {
    case "$base" in */wsmac-grow-disk-tests.*) rm -rf -- "$base";; *) exit 1;; esac
}
trap cleanup EXIT
mkdir -p "$base/mock"
export PATH="$base/mock:$PATH"
export LOG="$base/calls.log"
# plutil -extract KEY raw -o - -: the fake plists are "KEY=VALUE" lines.
cat > "$base/mock/plutil" <<'MOCK'
#!/bin/sh
k=$2
v=$(grep "^$k=" | head -n 1 | cut -d= -f2-)
[ -n "$v" ] || exit 1
printf '%s\n' "$v"
MOCK
cat > "$base/mock/diskutil" <<'MOCK'
#!/bin/sh
echo "diskutil $*" >> "$LOG"
case "$*" in
    "info -plist /") echo "APFSContainerReference=disk3" ;;
    "apfs list -plist disk3") echo "Containers.0.DesignatedPhysicalStore=disk0s2" ;;
    "info -plist disk0s2") echo "ParentWholeDisk=disk0" ;;
    "repairDisk disk0") read -r answer; [ "$answer" = y ] && [ -z "${FAIL_REPAIR:-}" ] ;;
    "apfs resizeContainer disk0s2 0") [ -z "${FAIL_RESIZE:-}" ] ;;
    *) exit 90 ;;
esac
MOCK
cat > "$base/mock/sudo" <<'MOCK'
#!/bin/sh
[ "$1" = "-n" ] || exit 91
shift
exec "$@"
MOCK
chmod +x "$base/mock/"*

fail=0
run() {   # name expected_rc
    : > "$LOG"
    sh "$script" > "$base/out" 2>&1; rc=$?
    [ "$rc" = "$2" ] || { echo "FAIL $1: rc=$rc"; cat "$base/out"; fail=1; }
}

run grows_container_of_root 0
grep -qx "diskutil repairDisk disk0" "$LOG" || { echo "FAIL repairDisk not on disk0"; fail=1; }
grep -qx "diskutil apfs resizeContainer disk0s2 0" "$LOG" || { echo "FAIL resizeContainer not on disk0s2"; fail=1; }
[ "$(grep -n repairDisk "$LOG" | cut -d: -f1)" -lt "$(grep -n resizeContainer "$LOG" | cut -d: -f1)" ] ||
    { echo "FAIL repairDisk must come first"; fail=1; }
grep -Eq "disk1|disk2" "$LOG" && { echo "FAIL never_touches_other_disks"; fail=1; }

FAIL_RESIZE=1 run fails_cleanly 1
grep -q "resizeContainer disk0s2 failed" "$base/out" || { echo "FAIL no failure text"; fail=1; }

FAIL_REPAIR=1 run repair_failure_stops 1
grep -q resizeContainer "$LOG" && { echo "FAIL resize after a failed repair"; fail=1; }

[ "$fail" = 0 ] && echo "wsmac_grow_disk_tests passed"
exit "$fail"
