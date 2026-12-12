#!/usr/bin/env bash
# P8 B3: packaging/qemu-gate.sh on a fake QEMU tree, plus the checked-in manifest and workflow.
set -u
root=${1:-.}
gate=$root/packaging/qemu-gate.sh
rc=0
fail() { echo "FAIL $*"; rc=1; }
t=${TMPDIR:-$HOME/Working_2/.quince-dev/tmp}/qemu-gate.$$; rm -rf "$t"; mkdir -p "$t/patches" "$t/tree/bin" "$t/tree/share/qemu"
trap 'rm -rf "$t"' EXIT
echo one >"$t/patches/qemu-a.patch"; echo two >"$t/patches/metal2vulkan-b.patch"
pa=$(sha256sum "$t/patches/qemu-a.patch" | cut -d' ' -f1); pb=$(sha256sum "$t/patches/metal2vulkan-b.patch" | cut -d' ' -f1)
printf 'baseline\nqemu-a.patch %s\n  (text)\nmetal2vulkan-b.patch %s\n' "$pa" "$pb" >"$t/sources.txt"
echo qemu >"$t/tree/bin/qemu-system-x86_64"; echo img >"$t/tree/bin/qemu-img"; echo bios >"$t/tree/share/qemu/bios.bin"
echo ignored >"$t/tree/SHA256SUMS"
h() { sha256sum "$1" | cut -d' ' -f1; }
qs=$(h "$t/tree/bin/qemu-system-x86_64")
files=$(jq -n --arg a "$(h "$t/tree/bin/qemu-img")" --arg b "$(h "$t/tree/share/qemu/bios.bin")" '{"bin/qemu-img":$a,"share/qemu/bios.bin":$b}')
fh=$(h "$t/tree/SHA256SUMS")   # files_sha256 = SHA-256 of the build's SHA256SUMS file
# mk NAME JQ_EXPR: a manifest = the good runner one, edited by the jq expression.
mk() {
  jq -n --arg qs "$qs" --argjson f "$files" --arg pa "$pa" --arg pb "$pb" --arg fh "$fh" '{
    provenance:"runner", source_runs:["1","2"], sources:{"reims-vgpu":"a","metal2vulkan":"b","qemu-reims-vgpu":"c","reims-util":"d"},
    patches:[{name:"qemu-a.patch",sha256:$pa},{name:"metal2vulkan-b.patch",sha256:$pb}],
    stripped_sha256:$qs, files:$f, _fh:$fh}' | jq "$2" >"$t/$1.json"
}
run() { "$gate" --dir "${DIR:-$t/tree}" --manifest "$t/$1.json" --sources "$t/sources.txt" --patches "$t/patches" 2>&1; }
# expect NAME EXIT [TEXT]
expect() {
  out=$(run "$1"); code=$?
  [[ $code == "$2" ]] || fail "$1: exit $code, want $2: $out"
  [[ -z ${3:-} ]] || grep -q -- "$3" <<<"$out" || fail "$1: no '$3' in: $out"
}
[[ -x $gate ]] || { echo "FAIL $gate missing or not executable"; exit 1; }

mk good .;                                                        expect good 0
mk other_hash '.stripped_sha256="1"+.stripped_sha256[1:]';        expect other_hash 1 "stripped SHA-256"
mk placeholder '.stripped_sha256=("0"*64)';                       DIR=$t/tree expect placeholder 1 "placeholder"
mk one_run '.source_runs=["1"]';                                  expect one_run 1 "source_runs"
mk empty_run '.source_runs=["1",""]';                             expect empty_run 1 "source_runs"
mk dup_run '.source_runs=["1","1"]';                              expect dup_run 1 "source_runs"
mk local_empty_name '.provenance="local"|del(.source_runs)|.local_pin={builds:[{name:"",stripped_sha256:.stripped_sha256,files_sha256:._fh},{name:"b",stripped_sha256:.stripped_sha256,files_sha256:._fh}]}'; expect local_empty_name 1 "local_pin"
mk bad_patch '.patches[0].sha256=("f"*64)';                       expect bad_patch 1 "qemu-a.patch"
mk extra_patch '.patches+=[{name:"x.patch",sha256:("f"*64)}]';    expect extra_patch 1 "x.patch"
mk missing_patch '.patches=.patches[:1]';                         expect missing_patch 1 "metal2vulkan-b.patch"
mk bad_file '.files["bin/qemu-img"]=("f"*64)';                    expect bad_file 1 "bin/qemu-img"
mk gone '.files["bin/nope"]=("f"*64)';                            expect gone 1 "bin/nope"
mk local_ok '.provenance="local"|del(.source_runs)|.local_pin={builds:[{name:"a",stripped_sha256:.stripped_sha256,files_sha256:._fh},{name:"b",stripped_sha256:.stripped_sha256,files_sha256:._fh}]}'
expect local_ok 0
jq '.local_pin.builds[1].files_sha256=("e"*64)' "$t/local_ok.json" >"$t/local_diff.json"
expect local_diff 1 "files_sha256"
mk local_nonhex '.provenance="local"|del(.source_runs)|.local_pin={builds:[{name:"a",stripped_sha256:.stripped_sha256,files_sha256:"zz"},{name:"b",stripped_sha256:.stripped_sha256,files_sha256:"zz"}]}'; expect local_nonhex 1 "local_pin"
mk bogus '.provenance="x"';                                       expect bogus 1 "provenance"

# A changed byte in the binary, an unlisted file and a missing file in the tree.
cp -r "$t/tree" "$t/t2"; echo x >>"$t/t2/bin/qemu-system-x86_64"; DIR=$t/t2 expect good 1 "stripped SHA-256"
cp -r "$t/tree" "$t/t3"; echo x >"$t/t3/lib.so"; mkdir "$t/t3/lib"; echo x >"$t/t3/lib/libx.so"; DIR=$t/t3 expect good 1 "not listed"
cp -r "$t/tree" "$t/t4"; rm "$t/t4/share/qemu/bios.bin"; DIR=$t/t4 expect good 1 "bios.bin"
# M8: setuid, world-writable and a symlink that leaves the tree are refused.
cp -r "$t/tree" "$t/t5"; chmod u+s "$t/t5/bin/qemu-img"; DIR=$t/t5 expect good 1 "setuid"
cp -r "$t/tree" "$t/t6"; chmod o+w "$t/t6/share/qemu/bios.bin"; DIR=$t/t6 expect good 1 "world-writable"
cp -r "$t/tree" "$t/t7"; ln -s /etc "$t/t7/share/qemu/out"; DIR=$t/t7 expect good 1 "leaves the tree"

# R-2: --sums checks the pin release's SHA256SUMS (build-qemu-reims.sh's format) against the manifest before
# anything is unpacked; a planted wrong hash, a missing or an extra line fails closed.
(cd "$t/tree" && find bin share -type f -print0 | LC_ALL=C sort -z | xargs -0 sha256sum) >"$t/sums"
sums() { "$gate" --sums "$1" --manifest "$t/good.json" --sources "$t/sources.txt" --patches "$t/patches" 2>&1; }
out=$(sums "$t/sums") || fail "sums: the tree's own SHA256SUMS refused: $out"
sed '1s/^./0/; 1s/^00/11/' "$t/sums" >"$t/sums.bad"; out=$(sums "$t/sums.bad") && fail "sums: a planted wrong hash passed"
grep -q "differs from the manifest" <<<"$out" || fail "sums: no reason for the wrong hash: $out"
sed '$d' "$t/sums" >"$t/sums.short"; sums "$t/sums.short" >/dev/null && fail "sums: a missing line passed"
{ cat "$t/sums"; echo "$(printf 'a%.0s' {1..64})  bin/extra"; } >"$t/sums.extra"; sums "$t/sums.extra" >/dev/null && fail "sums: an extra line passed"
sums "$t/nope" >/dev/null && fail "sums: a missing SHA256SUMS passed"
mk placeholder_s '.stripped_sha256=("0"*64)'
"$gate" --sums "$t/sums" --manifest "$t/placeholder_s.json" --sources "$t/sources.txt" --patches "$t/patches" >/dev/null 2>&1 && fail "sums: a placeholder manifest passed"

# check-apt-snapshot.sh: the lists allowlist and the policy parser.
chk=$root/scripts/check-apt-snapshot.sh; L=$t/lists; mkdir -p $L/partial; touch $L/lock $L/archive.ubuntu.com_ubuntu_dists_noble_InRelease $L/archive.ubuntu.com_ubuntu_dists_noble-security_main_binary-amd64_Packages
LISTS=$L bash $chk lists ID1 >/dev/null || fail "apt lists: real-named set rejected"
touch $L/packages.microsoft.com_x; LISTS=$L bash $chk lists ID1 >/dev/null && fail "apt lists: foreign list accepted"; rm $L/packages.microsoft.com_x
touch $L/azure.archive.ubuntu.com_ubuntu_dists_noble_InRelease; LISTS=$L bash $chk lists ID1 >/dev/null && fail "apt lists: azure mirror list accepted"; rm $L/azure.archive.ubuntu.com_ubuntu_dists_noble_InRelease
touch $L/archive.ubuntu.com_ubuntu_dists_jammy_InRelease; LISTS=$L bash $chk lists ID1 >/dev/null && fail "apt lists: other suite accepted"; rm $L/archive.ubuntu.com_ubuntu_dists_jammy_InRelease
rm $L/archive.ubuntu.com_ubuntu_dists_noble_InRelease; LISTS=$L bash $chk lists ID1 >/dev/null && fail "apt lists: no noble InRelease accepted"
# update-log: lines copied from a real run (qemu-build.yml, 2026-12-11).
ul=$t/update.log
printf '%s\n' 'Get:1 http://archive.ubuntu.com/ubuntu noble InRelease [256 kB]' 'Get:2 http://archive.ubuntu.com/ubuntu noble-updates InRelease [126 kB]' \
  'Get:6 https://snapshot.ubuntu.com/ubuntu/20261211T000000Z noble InRelease [256 kB]' 'Get:10 https://snapshot.ubuntu.com/ubuntu/20261211T000000Z noble-updates InRelease [126 kB]' 'Fetched 73.7 MB in 16s (4519 kB/s)' >$ul
bash $chk update-log $ul 20261211T000000Z >/dev/null || fail "update-log: real lines rejected"
bash $chk update-log $ul 20261211T000001Z >/dev/null && fail "update-log: other snapshot id accepted"
grep -v snapshot.ubuntu.com $ul >$t/u2.log; bash $chk update-log $t/u2.log 20261211T000000Z >/dev/null && fail "update-log: archive-only log accepted"
{ cat $ul; echo 'Get:11 http://archive.ubuntu.com/ubuntu noble/main amd64 Packages [1401 kB]'; } >$t/u3.log; bash $chk update-log $t/u3.log 20261211T000000Z >/dev/null && fail "update-log: unpaired archive line accepted"
{ cat $ul; echo 'Get:11 http://azure.archive.ubuntu.com/ubuntu noble InRelease [256 kB]'; } >$t/u4.log; bash $chk update-log $t/u4.log 20261211T000000Z >/dev/null && fail "update-log: azure mirror line accepted"
: >$t/u5.log; bash $chk update-log $t/u5.log 20261211T000000Z >/dev/null && fail "update-log: empty log accepted"
for e in "Err:12 https://snapshot.ubuntu.com/ubuntu/20261211T000000Z noble-updates InRelease" "W: Failed to fetch https://snapshot.ubuntu.com/x" "E: Some index files failed to download."; do
  { cat $ul; echo "$e"; } >$t/u6.log; bash $chk update-log $t/u6.log 20261211T000000Z >/dev/null && fail "update-log: failure line accepted: $e"
done
src=$(printf "x:\n  Installed: 2\n  Candidate: 2\n  Version table:\n *** 2 100\n        100 /var/lib/dpkg/status\n     1 500\n        500 http://a/ noble/main amd64 Packages\n")
bash $chk policy-ok <<<"$src" && fail "policy: dpkg-status-only version accepted"
bash $chk policy-ok <<<"${src/Candidate: 2/Candidate: 3}" && fail "policy: installed != candidate accepted"
printf "x:\n  Installed: 2\n  Candidate: 2\n  Version table:\n *** 2 100\n        100 /var/lib/dpkg/status\n        500 http://s/ noble/main amd64 Packages\n" | bash $chk policy-ok || fail "policy: snapshot-sourced version rejected"

# closure: only packages dpkg reports installed (an uninstalled alternative such as make must not be installed beside make-guile).
printf '#!/bin/sh\nshift 3; for p; do case $p in make) echo "un \t$p";; *) echo "ii \t$p";; esac; done\n' >$t/fake-dpkg-query; chmod +x $t/fake-dpkg-query
echo build-essential >$t/pkgs
c=$(DPKG_QUERY=$t/fake-dpkg-query bash $chk closure $t/pkgs) || fail "closure: failed"
grep -qx gcc <<<"$c" || fail "closure: an installed package is missing"
grep -qx make <<<"$c" && fail "closure: a package dpkg does not have installed is kept"

# pins: a runner package newer than the snapshot candidate (git from a PPA) is pinned to the candidate; equal or absent ones are not.
# The candidate apt reports can be the installed version (a runner preference or PPA pin): pins and policy-ok must agree.
gitp=$(printf 'git:\n  Installed: 1:2.56.1-0ppa1\n  Candidate: 1:2.56.1-0ppa1\n  Version table:\n *** 1:2.56.1-0ppa1 1001\n        100 /var/lib/dpkg/status\n     1:2.43.0-1 500\n        500 http://s/ noble/main amd64 Packages\n\ncurl:\n  Installed: 1\n  Candidate: 1\n  Version table:\n *** 1 500\n        500 http://s/ noble/main amd64 Packages\n        100 /var/lib/dpkg/status\n\nnew:\n  Installed: (none)\n  Candidate: 3\n  Version table:\n     3 500\n        500 http://s/ noble/main amd64 Packages\n')
out=$(bash $chk policy-pins <<<"$gitp") || fail "pins: failed on a pinnable package"
[[ $out == "git=1:2.43.0-1" ]] || fail "pins: wrong pins: $out"
out=$(bash $chk policy-ok <<<"$gitp") && fail "policy-ok accepted what pins would pin"; grep -qx "bad: git" <<<"$out" || fail "policy-ok: git not named: $out"
nosnap=$(printf 'git:\n  Installed: 1:2.56.1\n  Candidate: 1:2.56.1\n  Version table:\n *** 1:2.56.1 100\n        100 /var/lib/dpkg/status\n')
err=$(bash $chk policy-pins <<<"$nosnap" 2>&1) && fail "pins: printed success for a package with no snapshot version"; grep -q "no snapshot version of git" <<<"$err" || fail "pins: not loud: $err"

# Batched policy: two packages in one output, the second one bad, is named; both good passes.
good=$(printf "a:\n  Installed: 1\n  Candidate: 1\n  Version table:\n *** 1 500\n        500 http://s/ noble/main amd64 Packages\n        100 /var/lib/dpkg/status\n")
badp=$(printf "b:\n  Installed: 2\n  Candidate: 2\n  Version table:\n *** 2 100\n        100 /var/lib/dpkg/status\n     1 500\n        500 http://s/ noble/main amd64 Packages\n")
bash $chk policy-ok <<<"$good"$'\n'"${good/a:/c:}" >/dev/null || fail "policy: two good packages rejected"
out=$(bash $chk policy-ok <<<"$good"$'\n'"$badp") && fail "policy: bad second package accepted"; grep -qx "bad: b" <<<"$out" || fail "policy: the bad package is not named: $out"

# SDL: every backend the wrapper turns on has its dev packages in build-deps-apt.txt (CI has only that list).
wr=$root/scripts/cmake-sdl-wrapper.sh; deps=$root/scripts/build-deps-apt.txt
mapfile -t _on < <(grep -o "\-DSDL_[A-Z0-9_]*=ON" "$wr" | sed "s/^-DSDL_//; s/=ON$//" | sort -u)
[[ ${#_on[@]} -ge 6 ]] || fail "sdl wrapper: backends not pinned"
for b in "${_on[@]}"; do
  case $b in
    X11) need="libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxi-dev libxss-dev libxfixes-dev libgl-dev" ;;
    WAYLAND) need="libwayland-dev wayland-protocols libxkbcommon-dev libegl-dev libgles-dev" ;;
    WAYLAND_LIBDECOR) need="libdecor-0-dev" ;;
    KMSDRM) need="libdrm-dev libgbm-dev" ;;
    DBUS) need="libdbus-1-dev" ;;
    IBUS) need="libibus-1.0-dev" ;;
    *) fail "sdl wrapper: backend $b has no package mapping in the test"; continue ;;
  esac
  for p in $need; do grep -qx "$p" "$deps" || fail "sdl backend $b: $p missing from build-deps-apt.txt"; done
done

# The checked-in files.
m=$root/packaging/qemu-manifest.json
jq -e . "$m" >/dev/null || fail "qemu-manifest.json is not JSON"
for k in reims-vgpu:REIMS_REV metal2vulkan:M2V_REV qemu-reims-vgpu:QEMU_REV reims-util:UTIL_REV; do
  want=$(sed -n "s/^${k#*:}=//p" "$root/scripts/reims-pins.env")
  [[ $(jq -r --arg k "${k%%:*}" '.sources[$k]' "$m") == "$want" ]] || fail "manifest source ${k%%:*} differs from reims-pins.env"
done
"$gate" --check-manifest-only --manifest "$m" --sources "$root/packaging/patches/QEMU-SOURCES.txt" --patches "$root/packaging/patches" >/dev/null 2>&1 \
  || fail "the checked-in manifest's patches differ from QEMU-SOURCES.txt"
w=$root/.github/workflows/qemu-build.yml
grep -q "tee apt-update.log" "$w" && grep -q "check-apt-snapshot.sh update-log" "$w" || fail "workflow: no update-log proof"
grep -q "check-apt-snapshot.sh closure" "$w" && grep -q "install --snapshot \"\$UBUNTU_SNAPSHOT\" -y --no-install-recommends" "$w" || fail "workflow: no closure upgrade to the snapshot"
grep -q -- "--allow-downgrades \$pins" "$w" && [[ $(grep -c -- --allow-downgrades "$w") == 1 ]] || fail "workflow: downgrades only for the pins"
grep -q "check-apt-snapshot.sh pins" "$w" || fail "workflow: no pins step"
grep -q "rm -rf /etc/apt/preferences.d" "$w" && grep -q "apt-mark unhold" "$w" || fail "workflow: apt preferences and holds stay"
grep -q 'runs-on: ubuntu-24.04' "$w" || fail "workflow: runs-on"
grep -q '^  workflow_dispatch:' "$w" || fail "workflow: workflow_dispatch"
grep -q '^  contents: read$' "$w" || fail "workflow: contents: read"
! grep -qE '^  (push|pull_request|pull_request_target|release|schedule):|concurrency:' "$w" || fail "workflow: extra trigger or concurrency"
grep -qE '^ +Snapshot: enable' "$w" || fail "workflow: no Snapshot: enable source"
grep -q 'apt-get update --snapshot "$UBUNTU_SNAPSHOT"' "$w" || fail "workflow: apt-get update without --snapshot"
grep -q 'apt-get install --snapshot "$UBUNTU_SNAPSHOT"' "$w" || fail "workflow: apt-get install without --snapshot"
grep -qF "check-apt-snapshot.sh lists" "$w" && grep -qF "check-apt-snapshot.sh packages" "$w" || fail "workflow: no check that apt used the snapshot"
grep -q "rm -f /etc/apt/sources.list.d/\*" "$w" || fail "workflow: other apt sources stay"
grep -q 'set -o pipefail' "$w" || fail "workflow: curl | sh without pipefail"
grep -q 'tar .*qemu-reims' "$w" || fail "workflow: artifact is not tarred (modes and symlinks)"
! grep -E 'uses:' "$w" | grep -vqE '@[0-9a-f]{40}( |$)' || fail "workflow: action not pinned by SHA"
# R-1 (L-807): an owner-chosen input also uploads the unstripped qemu-system-x86_64 (symbol diffs between runs). It is
# off by default, packed after the build from the CI_WORK tree, and named so release.yml's qemu-reims-* never matches it.
grep -A3 '^      unstripped:$' "$w" | grep -qx '        type: boolean' && grep -A3 '^      unstripped:$' "$w" | grep -qx '        default: false' \
  || fail "workflow: no boolean unstripped input defaulting to false"
[[ $(grep -c '^        if: inputs.unstripped$' "$w") == 2 ]] || fail "workflow: the unstripped pack and upload are not both gated on the input"
grep -q '^          name: qemu-unstripped-${{ github.sha }}$' "$w" || fail "workflow: unstripped artifact name"
grep -q 'CI_WORK=' "$w" && grep -q 'reims-vgpu/build/qemu/qemu-system-x86_64' "$w" || fail "workflow: unstripped binary not taken from the CI_WORK build tree"
bl=$(grep -n 'run: scripts/build-qemu-reims.sh --jobs' "$w" | cut -d: -f1) ul=$(grep -n 'if: inputs.unstripped' "$w" | head -1 | cut -d: -f1)
[[ -n $bl && -n $ul ]] && (( bl < ul )) || fail "workflow: the unstripped steps do not follow the build"
exit $rc
