#!/usr/bin/env bash
# P8 D1: the release checklist has gates 1-9 (each with an owner/agent and evidence); the notes template keeps the must-keep lines.
set -u
root=${1:-.}
c=$root/docs/release/alpha-checklist.md n=$root/docs/release/0.1.0-alpha.1-notes.md
rc=0
fail() { echo "FAIL $*"; rc=1; }
for i in 1 2 3 4 5 6 7 8 9; do
  blk=$(awk -v i="$i" '$0 ~ "^"i"\\. \\[" {on=1; print; next} on && /^[0-9]\. \[|^## / {exit} on {print}' "$c")
  [[ -n $blk ]] || { fail "gate $i missing"; continue; }
  grep -qE 'Owner|Agent' <<<"$blk" || fail "gate $i names no Owner or Agent"
  grep -q 'Evidence' <<<"$blk" || fail "gate $i has no Evidence"
done
for s in 'workflow_dispatch' 'musl' 'squashfuse' 'libfuse' 'zstd' 'notices-tests.sh' 'GPL-2' 'MainPID' '--appimage-extract' '.upd_info' 'file-prefix-map' 'vvfat' 'audible'; do
  grep -qF -- "$s" "$c" || fail "checklist lacks '$s'"
done
for s in 'SHA256SUMS' 'L-802' 'L-803' 'libwebkitgtk-6.0-4' 'libadwaita' 'libvulkan1' 'openssh-client' 'kernel' '7.2' 'L-801' 'L-804' \
         'Tahoe' 'Sequoia' 'Sonoma' 'L-312' 'L-403' '--appimage-extract-and-run' 'No automatic updates' 'iOS Simulator: not supported yet' \
         '## What' '## Install' '## Known issues' '## Source'; do
  grep -qF -- "$s" "$n" || fail "notes lack '$s'"
done
# TODO only in "What's new"
bad=$(awk '/^## /{s=$0} /TODO/ && s !~ /What.s new/ {print}' "$n")
[[ -z $bad ]] || fail "TODO outside What's new"
[[ $rc -eq 0 ]] && echo "packaging-checklist-tests: ok"
exit $rc
