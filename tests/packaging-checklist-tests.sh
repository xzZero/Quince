#!/usr/bin/env bash
# P8 D1: the release checklist has an ordered owner-steps section and gates 1-9 (each with an owner/agent and evidence);
# parked items sit in their gates; the notes template keeps the must-keep lines.
set -u
root=${1:-.}
c=$root/docs/release/0.1.0-beta.1-checklist.md n=$root/docs/release/0.1.0-beta.1-notes.md
rc=0
fail() { echo "FAIL $*"; rc=1; }
gate() { awk -v i="$1" '$0 ~ "^"i"\\. \\[" {on=1; print; next} on && /^[0-9]\. \[|^## / {exit} on {print}' "$c"; }
has() { grep -qF -- "$2" <<<"$1"; }   # has <text> <token>
for i in 1 2 3 4 5 6 7 8 9; do
  blk=$(gate "$i")
  [[ -n $blk ]] || { fail "gate $i missing"; continue; }
  grep -qE 'Owner|Agent' <<<"$blk" || fail "gate $i names no Owner or Agent"
  has "$blk" Evidence || fail "gate $i has no Evidence"
done
# the ordered owner steps: numbered 1-7 in this order inside their section
sec=$(awk '/^## Owner steps, in order/ {on=1; next} on && /^## / {exit} on {print}' "$c")
[[ -n $sec ]] || fail "no 'Owner steps, in order' section"
prev=0
for k in 'Merge' 'Dispatch `qemu-build.yml` twice' 'Merge the pin' 'Tag' '`release.yml` makes the draft' 'Agent gates on the draft' 'Owner reviews and publishes'; do
  ln=$(grep -nE "^[0-9]\. \*\*$k" <<<"$sec" | head -1 | cut -d: -f1)
  [[ -n $ln ]] || { fail "owner step '$k' missing"; continue; }
  (( ln > prev )) || fail "owner step '$k' out of order"
  prev=$ln
done
for k in 1 2 3 4 5 6 7; do grep -qE "^$k\. \*\*" <<<"$sec" || fail "owner step number $k missing"; done
has "$sec" workflow_dispatch || fail "owner steps lack workflow_dispatch"
has "$sec" 'qemu-gate: ok' || fail "owner steps lack the gate check"
grep -q 'task-.*report' "$c" && fail "checklist points at a gitignored task report"
want() { has "$(gate "$1")" "$2" || fail "gate $1 lacks '$2'"; }
want 1 notices-tests.sh; want 1 GPL-2; want 1 file-prefix-map
for t in musl squashfuse libfuse zstd --appimage-extract .upd_info RUNTIME_SHA256 ubuntu-sources.lock; do want 3 "$t"; done
want 4 vvfat; want 4 audible; want 5 MainPID; want 6 --appimage-extract-and-run; want 9 'step 7'
g8=$(gate 8)
for t in SHA256SUMS L-802 L-803 L-801 L-804 L-340 L-403 --appimage-extract-and-run 'no automatic updates'; do has "${g8,,}" "${t,,}" || fail "gate 8 lacks '$t'"; done
for s in 'SHA256SUMS' 'L-802' 'L-803' 'libwebkitgtk-6.0-4' 'libadwaita' 'libvulkan1' 'openssh-client' 'kernel' '7.2' 'L-801' 'L-804' \
         'Tahoe' 'Sequoia' 'Sonoma' 'L-340' 'L-403' '--appimage-extract-and-run' 'No automatic updates' 'iOS Simulator: not supported yet' \
         '## What' '## Install' '## Known issues' '## Source'; do
  grep -qF -- "$s" "$n" || fail "notes lack '$s'"
done
# Every limit the notes and the checklist cite is an open entry of limitation.md (not a resolved or missing number).
lim=$root/docs/roadmap/limitation.md
for l in $(grep -ohE 'L-[0-9]{3}' "$n" "$c" | sort -u); do
  sed '/^## Resolved/q' "$lim" | grep -qF -- "**$l " || fail "$l is cited but is no open entry of limitation.md"
done
bad=$(awk '/^## /{s=$0} /TODO/ && s !~ /What.s new/ {print}' "$n")
[[ -z $bad ]] || fail "TODO outside What's new"
[[ $rc -eq 0 ]] && echo "packaging-checklist-tests: ok"
exit $rc
