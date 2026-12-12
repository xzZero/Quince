#!/usr/bin/env bash
# P8 B1: every patch in QEMU-SOURCES.txt exists, matches its SHA-256 and carries an SPDX line before its first diff.
set -u
root=${1:-.}
list=$root/packaging/patches/QEMU-SOURCES.txt
rc=0
fail() { echo "FAIL $*"; rc=1; }
declare -A seen
while read -r name sum; do
  seen[$name]=1
  f=$root/packaging/patches/$name
  [[ $name != qemu-whpx* && $name != qemu-usbdk* ]] || fail "windows patch listed: $name"
  [[ -f $f ]] || { fail "missing $name"; continue; }
  [[ $(sha256sum "$f" | cut -d' ' -f1) == "$sum" ]] || fail "sha256 $name"
  awk '/^diff --git/{exit} /SPDX-License-Identifier:/{found=1} END{exit !found}' "$f" || fail "no SPDX line before diff in $name"
done < <(grep -E '^\s*[a-z0-9-]+\.patch [0-9a-f]{64}$' "$list")
for p in qemu-reims-kernel70.patch reims-ctl-kernel70.patch; do [[ -n ${seen[$p]:-} ]] || fail "$p not listed"; done
grep -A2 "^Build helpers" "$list" | grep -q "scripts/cmake-sdl-wrapper.sh" || fail "cmake-sdl-wrapper.sh not listed under Build helpers"
bash -n "$root/scripts/cmake-sdl-wrapper.sh" || fail "cmake-sdl-wrapper.sh syntax"
# P8 B2: the pinned Rust toolchain is the one reims-vgpu's rust-toolchain.toml names.
pins=$root/scripts/reims-pins.env
want=$(sed -n 's/^channel *= *"\(.*\)"/\1/p' "$root/tests/fixtures/reims-rust-toolchain.toml")
have=$(sed -n 's/^RUST_TOOLCHAIN=//p' "$pins")
[[ -n $want && $have == "$want" ]] || fail "pins_rust_matches_toolchain: RUST_TOOLCHAIN '$have' != channel '$want'"
grep -q '^UBUNTU_SNAPSHOT=[0-9]\{8\}T[0-9]\{6\}Z$' "$pins" || fail "UBUNTU_SNAPSHOT missing in reims-pins.env"
# build_script_dry: the plan is printed in list order and nothing is written.
b=$root/scripts/build-qemu-reims.sh
! grep -qiE 'msys|whpx|\.exe' "$b" || fail "build script names msys, whpx or .exe"
dry=$(env -u CI -u GITHUB_ACTIONS WORK=$root/build/dry-should-not-exist QUINCE_BUILD_DRY=1 bash "$b" 2>&1) || fail "dry run exit"
grep -qF "CARGO_PROFILE_RELEASE_RUSTFLAGS=-Zthreads=1" <<<"$dry" && grep -qF "CARGO_PROFILE_RELEASE_CODEGEN_UNITS=1" <<<"$dry" || fail "dry run: deterministic rustc flags missing"
got=$(grep -o '^patch [a-z0-9-]*\.patch' <<<"$dry" | cut -d' ' -f2)
[[ $got == "$(grep -oE '^ *[a-z0-9-]+\.patch [0-9a-f]{64}$' "$list" | awk '{print $1}')" ]] || fail "dry run patch order differs from QEMU-SOURCES.txt"
for s in 'CMAKE=' '--remap-path-prefix=' '-ffile-prefix-map' '$ORIGIN/../lib' 'SOURCE_DATE_EPOCH='; do grep -qF -- "$s" <<<"$dry" || fail "dry run lacks $s"; done
[[ $(grep -o -- '--remap-path-prefix=' <<<"$dry" | wc -l) -ge 2 ]] || fail "dry run lacks both remap flags"
[[ ! -e $root/build/dry-should-not-exist ]] || fail "dry run created WORK"
[[ -s $root/scripts/build-deps-apt.txt ]] || fail "build-deps-apt.txt missing"
grep -qx libusb-1.0-0-dev "$root/scripts/build-deps-apt.txt" || fail "libusb-1.0-0-dev not in build-deps-apt.txt"
grep -qx libpulse-dev "$root/scripts/build-deps-apt.txt" || fail "libpulse-dev not in build-deps-apt.txt"
for s in --without-default-features --enable-slirp --enable-libusb --enable-vvfat --enable-pa --disable-guest-agent --enable-kvm --enable-vnc; do grep -qF -- "$s" <<<"$dry" || fail "dry run lacks QEMU flag $s"; done
# the flags the build passes to make are the printed ones (only $ORIGIN is escaped for make)
mk=$(sed -n "s/^make QEMU_CONFIGURE=//p" <<<"$dry"); pr=$(sed -n "s/^QEMU_CONFIGURE=//p" <<<"$dry")
q="'"; [[ $mk == "${pr//'$ORIGIN'/${q}\$\$ORIGIN${q}}" ]] || fail "make flags differ from QEMU_CONFIGURE"
# CI builds only at the pinned WORK
want=$(sed -n "s/^CI_WORK=//p" "$pins")
[[ -n $want ]] || fail "CI_WORK missing"
CI=true WORK=$root/build/other QUINCE_BUILD_DRY=1 bash "$b" >/dev/null 2>&1 && fail "CI=true accepted another WORK"
CI=true QUINCE_BUILD_DRY=1 bash "$b" 2>&1 | grep -qF "WORK=$want" || fail "CI=true does not default WORK to CI_WORK"
exit $rc
