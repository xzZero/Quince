#!/bin/sh
# After WSMac made the macOS disk larger (qemu-img resize, docs/superpowers/specs/
# 2026-12-08-dynamic-resources-design.md 5.2): grow the APFS container that holds / into the new
# space. Runs inside macOS as the runtime user (passwordless sudo). Touches only the disk that
# holds the system's container: never OpenCore's or an installer's. Safe to run again.
set -u
info() { diskutil info -plist "$1" 2>/dev/null; }
key() { plutil -extract "$1" raw -o - - 2>/dev/null; }

container=$(info / | key APFSContainerReference) || container=
[ -n "$container" ] || { echo "no APFS container for /"; exit 1; }
store=$(diskutil apfs list -plist "$container" 2>/dev/null | key Containers.0.DesignatedPhysicalStore) || store=
[ -n "$store" ] || { echo "no physical store for $container"; exit 1; }
disk=$(info "$store" | key ParentWholeDisk) || disk=
[ -n "$disk" ] || { echo "no whole disk for $store"; exit 1; }
echo "growing $container on $store ($disk)"
# The disk grew, so its backup GPT header is no longer at the end; repairDisk moves it there.
yes | sudo -n diskutil repairDisk "$disk" || { echo "repairDisk $disk failed"; exit 1; }
sudo -n diskutil apfs resizeContainer "$store" 0 || { echo "resizeContainer $store failed"; exit 1; }
echo "grown"
