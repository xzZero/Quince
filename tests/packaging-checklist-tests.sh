#!/usr/bin/env bash
# P8 D1: the release notes keep the must-keep lines, and every limit they cite is an open entry of
# docs/limitations.md. (The release checklist moved to the private repo in 0.2.0; its checks went with it.)
set -u
root=${1:-.}
n=$root/docs/release/0.3.3-notes.md
rc=0
fail() { echo "FAIL $*"; rc=1; }
for s in 'SHA256SUMS' 'gpg --verify' 'F3C6 D46E 8E93 50E0 5D8F  7C4C 6E48 0CC9 AD6F DAF8' 'L-803' 'libwebkitgtk-6.0-4' 'libadwaita' 'libvulkan1' 'openssh-client' 'kernel' '7.2' 'L-801' 'L-804' \
         'Tahoe' 'Sequoia' 'Sonoma' 'L-340' 'L-403' '--appimage-extract-and-run' 'quince --update' 'L-811' 'iOS Simulator (experimental)' \
         '## What' '## Install' '## Known issues' '## Source'; do
  grep -qF -- "$s" "$n" || fail "notes lack '$s'"
done
# Every limit the notes cite is an open entry of limitations.md (not a resolved or missing number).
# release.yml needs the notes file of the full version (suffix included); catch its absence before the tag.
v=$(sed -n 's/^project(Quince VERSION \([0-9.]*\).*/\1/p' "$root/CMakeLists.txt")$(sed -n 's/^set(QUINCE_VERSION_SUFFIX "\([^"]*\)".*/\1/p' "$root/CMakeLists.txt")
[[ -f $root/docs/release/$v-notes.md ]] || fail "docs/release/$v-notes.md is missing (release.yml needs it)"
lim=$root/docs/limitations.md
[[ -s $lim ]] || fail "docs/limitations.md is missing"
for l in $(grep -ohE 'L-[0-9]{3}' "$n" | sort -u); do
  sed '/^## Resolved/q' "$lim" | grep -qF -- "**$l " || fail "$l is cited but is no open entry of limitations.md"
done
grep -q 'docs/roadmap/\|docs/superpowers/\|-checklist\.md' "$n" && fail "notes point at a private doc"
bad=$(awk '/^## /{s=$0} /TODO/ && s !~ /What.s new/ {print}' "$n")
[[ -z $bad ]] || fail "TODO outside What's new"
[[ $rc -eq 0 ]] && echo "packaging-checklist-tests: ok"
exit $rc
