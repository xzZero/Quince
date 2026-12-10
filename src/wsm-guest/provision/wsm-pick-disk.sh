#!/bin/sh
# wsm-pick-disk.sh <expected_bytes> (P3 R2, TD-18): prints the one internal physical whole disk
# whose size is exactly <expected_bytes> (the host's qemu-img virtual-size of disk.qcow2) and that
# holds no OPENCORE, Installer or WSMPAYLOAD volume. Zero or several matches: prints nothing and
# exits 1. The erase runs only on this output, so a wrong guess can never erase another disk.
# Runs in macOS Recovery's /bin/sh; logs its choice to $WSM_DISK_LOG (default /tmp/wsm-disk.log).
want=$1
log=${WSM_DISK_LOG:-/tmp/wsm-disk.log}
case "$want" in ''|*[!0-9]*) echo "wsm-pick-disk: expected size in bytes" >&2; exit 2 ;; esac
found=
count=0
for d in $(diskutil list internal physical | grep '^/dev/disk' | cut -d' ' -f1); do
    size=$(diskutil info "$d" | sed -n 's/.*Disk Size:.*(\([0-9]*\) Bytes).*/\1/p' | head -n 1)
    [ "$size" = "$want" ] || continue
    diskutil list "$d" | grep -qE 'OPENCORE|Installer|WSMPAYLOAD' && continue
    found=$d
    count=$((count + 1))
done
if [ "$count" -ne 1 ]; then
    echo "wsm-pick-disk: $count disks of $want bytes; nothing chosen" >> "$log"
    exit 1
fi
{
    echo "wsm-pick-disk: chose $found ($want bytes)"
    diskutil list internal physical | grep "^$found "
} >> "$log"
echo "${found#/dev/}"
