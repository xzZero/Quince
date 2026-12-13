#!/usr/bin/env bash
# P8 A1: build-appimage.sh --dry-run on fake inputs (no appimagetool). ldd, readelf and file are stubs.
# Usage: appimage-build-tests.sh <repo root> <build>/share/quince
set -u
root=${1:?repo root}
share=${2:?build share/quince}
rc=0
fail() { echo "FAIL $*"; rc=1; }
t=${TMPDIR:?TMPDIR}/appimage-build.$$; rm -rf "$t"; mkdir -p "$t"
trap 'rm -rf "$t"' EXIT
elf() { mkdir -p "${1%/*}"; printf '\177ELF %s\n' "$1" >"$1"; chmod 755 "$1"; }

# A fake build dir: the five tools and the real staged share/quince.
b=$t/build; mkdir -p "$b/share"
printf 'CMAKE_PROJECT_VERSION:STATIC=0.3.0\nQUINCE_VERSION_SUFFIX:STRING=-rc.3\n' >"$b/CMakeCache.txt"
for n in quince quinced quince-manager quince-launch quince-debug; do elf "$b/bin/$n"; done
cp -rL "$share" "$b/share/quince"

# A fake QEMU tree and a local-provenance manifest that pins it.
q=$t/qemu
for n in qemu-system-x86_64 qemu-img reims-ctl reims-util; do elf "$q/bin/$n"; done
mkdir -p "$q/share/qemu"; echo fw >"$q/share/qemu/edk2-licenses.txt"; echo bios >"$q/share/qemu/bios.bin"
h() { sha256sum "$1" | cut -d' ' -f1; }
files=$(cd "$q" && find . -type f ! -path ./bin/qemu-system-x86_64 | sed 's|^\./||' | while read -r p; do printf '{"%s":"%s"}\n' "$p" "$(h "$q/$p")"; done | jq -s add)
pin=$(h "$q/bin/qemu-system-x86_64")
jq --arg s "$pin" --argjson f "$files" '.provenance = "local" | .stripped_sha256 = $s | .files = $f
  | .local_pin.builds = [{name: "a", stripped_sha256: $s, files_sha256: ("1" * 64)}, {name: "b", stripped_sha256: $s, files_sha256: ("1" * 64)}]' \
  "$root/packaging/qemu-manifest.json" >"$t/manifest.json"

mkdir -p "$t/bundle"; echo src >"$t/bundle/SOURCES.txt"

# Stubs: ldd and readelf answer from fixtures named after the file; file answers for the runtime.
fx=$t/fx; s=$t/stub; mkdir -p "$fx" "$s" "$t/lib"
# The ldd stub honours LD_LIBRARY_PATH (its first entry) like the loader does, unless FAKE_NOLD is set.
cat >"$s/ldd" <<S
#!/bin/bash
l=\${LD_LIBRARY_PATH%%:*}
while read -r n a p rest; do
  [[ \$a == '=>' && -n \$l && -z \${FAKE_NOLD:-} && -e \$l/\$n ]] && p=\$l/\$n
  printf '\t%s %s %s %s\n' "\$n" "\$a" "\$p" "\$rest"
done < <(cat "$fx/\${1##*/}.ldd" 2>/dev/null)
S
printf '#!/bin/bash\ncat "%s/${2##*/}.dyn" 2>/dev/null; exit 0\n' "$fx" >"$s/readelf"
printf '#!/bin/bash\ncat "%s/runtime.file"\n' "$fx" >"$s/file"
chmod 755 "$s"/*
for l in libc.so.6 libvulkan.so.1 libfoo.so.1 libbaz.so.1 libonlyvk.so.1 libstdc++.so.6; do echo "$l" >"$t/lib/$l"; done
ldd_line() { printf '\t%s => %s (0x00007f0000000000)\n' "$1" "$t/lib/$1"; }
need() { local o=$1; shift; printf ' 0x0000000000000001 (NEEDED)             Shared library: [%s]\n' "$@" >>"$fx/$o.dyn"; }
# qemu-system-x86_64 -> libfoo (bundled) -> libbaz (bundled, indirect); libvulkan (excluded) -> libonlyvk (not bundled).
{ printf '\tlinux-vdso.so.1 (0x00007ffd00000000)\n'; for l in libc.so.6 libvulkan.so.1 libfoo.so.1 libbaz.so.1 libonlyvk.so.1; do ldd_line $l; done
  printf '\t/lib64/ld-linux-x86-64.so.2 (0x00007f0000000000)\n'; } >"$fx/qemu-system-x86_64.ldd"
echo ' 0x000000000000001d (RUNPATH)            Library runpath: [$ORIGIN/../lib]' >"$fx/qemu-system-x86_64.dyn"
need qemu-system-x86_64 libc.so.6 libvulkan.so.1 libfoo.so.1
need libfoo.so.1 libbaz.so.1 libc.so.6
need libvulkan.so.1 libonlyvk.so.1
ldd_line libc.so.6 >"$fx/reims-ctl.ldd"; need reims-ctl libc.so.6   # only excluded libraries: no RUNPATH, no wrapper
for n in quince quinced quince-launch quince-debug; do need $n libstdc++.so.6 libc.so.6; done
need quinced libxkbcommon.so.0   # P6 N2a: a system prerequisite (excludelist.local), listed for check
need qemu-system-x86_64 libusb-1.0.so.0   # U-1: QEMU usb-host takes the host's libusb (excludelist.local), listed for check
need quince-manager libwebkitgtk-6.0.so.4 libgtk-4.so.1 libglib-2.0.so.0
printf '# upstream excludelist\nlibc.so.6\n\nlibstdc++.so.6\n' >"$t/excludelist"

# Licence inputs for copy-notices.sh (as in notices-tests.sh).
mkdir -p "$t/doc/libfoo1" "$t/common"; echo "foo licence" >"$t/doc/libfoo1/copyright"
echo 'libfoo.so.1 libfoo1 foo 1.0-1 https://example.invalid/foo.dsc aaaa' >"$t/lock"
echo '{"packages":[{"name":"zeta","version":"1.0.0","license":"MIT"}]}' >"$t/meta.json"

d=$t/dist; st=$d/stage
run() { # extra args after the defaults; SOURCES, VER override
  QUINCE_LDD=$s/ldd QUINCE_READELF=$s/readelf QUINCE_FILE=$s/file QUINCE_EXCLUDELIST=$t/excludelist \
  QUINCE_UBUNTU_LOCK=$t/lock QUINCE_DOC_DIR=$t/doc QUINCE_COMMON_LICENSES=$t/common QUINCE_CARGO_METADATA_JSON=$t/meta.json \
    bash "$root/packaging/build-appimage.sh" "${VER:-0.3.0-rc.3}" --build "$b" --qemu "$q" --sources "${SOURCES:-$t/bundle}" \
    --qemu-manifest "$t/manifest.json" --dist "$d" --dry-run "$@" >"$t/out" 2>&1
}
expect() { # name, rc, needle
  local got=0; run "${@:4}" || got=$?
  [[ $got == "$2" ]] || fail "$1: exit $got, want $2: $(cat "$t/out")"
  [[ -z $3 ]] || grep -q -- "$3" "$t/out" || fail "$1: output lacks '$3': $(cat "$t/out")"
}

# The pin verify-release.sh reads.
[[ $(grep -cE '^RUNTIME_SHA256=[0-9a-f]{64}$' "$root/packaging/build-appimage.sh") == 1 ]] || fail "no single RUNTIME_SHA256=<64hex> line"

SOURCES=$t/nope expect no_bundle 1 "source bundle"
# Auto-update: the release key gpgv uses must be built in; a missing one stops the build.
QUINCE_RELEASE_KEY=$t/nope expect no_release_key 1 "release key"
[[ ! -e $st ]] || fail "no_release_key: a stage exists"
[[ ! -e $st ]] || fail "no_bundle: a stage exists"
mkdir -p "$t/nosrc"; SOURCES=$t/nosrc expect no_sources_txt 1 "SOURCES.txt"
VER=0.3.0 expect bad_version 1 "version"
VER=0.2.1-beta.1 expect extra_suffix 1 "version"
cp "$t/manifest.json" "$t/m.bak"; jq '.stripped_sha256 = ("0" * 64)' "$t/m.bak" >"$t/manifest.json"
expect gate_fails 1 "qemu-gate"; mv "$t/m.bak" "$t/manifest.json"

# appimage_runtime_is_static (checked before the SHA-256 pins)
mkdir -p "$t/tools"; for n in appimagetool-x86_64.AppImage runtime-x86_64 excludelist; do echo x >"$t/tools/$n"; done
echo 'ELF 64-bit LSB pie executable, x86-64, dynamically linked, interpreter /lib64/ld-linux-x86-64.so.2' >"$fx/runtime.file"
expect runtime_dynamic 1 "static" --tools "$t/tools"
echo 'ELF 64-bit LSB pie executable, x86-64, static-pie linked, stripped' >"$fx/runtime.file"
expect tool_sha 1 "SHA-256" --tools "$t/tools"

# A stage that is a symlink, or holds one pointing outside, is refused and left alone.
mkdir -p "$d" "$t/victim"; echo keep >"$t/victim/f"; ln -s "$t/victim" "$st"
expect stage_symlink 1 "symlink"
[[ -f $t/victim/f ]] || fail "stage_symlink: the target was deleted"
rm "$st"; mkdir -p "$st"; ln -s "$t/victim" "$st/out"
expect stage_link_outside 1 "outside"
[[ -f $t/victim/f ]] || fail "stage_link_outside: the target was deleted"
rm -rf "$st"

# The good dry run.
expect dry_ok 0 ""
for p in AppRun quince.desktop quince.png usr/bin/quince usr/bin/quinced usr/bin/quince-manager usr/bin/quince-launch usr/bin/quince-debug \
  usr/lib/quince/runtime/bin/qemu-system-x86_64 usr/lib/quince/runtime/bin/qemu-img usr/lib/quince/runtime/bin/reims-ctl \
  usr/lib/quince/runtime/bin/reims-util usr/lib/quince/runtime/share/qemu/bios.bin usr/lib/quince/runtime/lib \
  usr/share/quince/guest usr/share/quince/manager usr/share/quince/icons usr/share/quince/quinced.service.in \
  usr/share/quince/licenses/LICENSE usr/share/icons/hicolor/256x256/apps/quince.png usr/share/icons/hicolor/16x16/apps/quince.png; do
  [[ -e $st/$p ]] || fail "dry_ok: stage lacks $p"
done
[[ -x $st/AppRun ]] || fail "dry_ok: AppRun not executable"
# appimage_release_keyring: the dearmored packaging/release-key.asc, so gpgv reads it as a keyring.
cmp -s "$st/usr/share/quince/release-key.gpg" <(gpg --batch --dearmor <"$root/packaging/release-key.asc") || fail "dry_ok: release-key.gpg is not the dearmored release key"
# appimage_no_excluded_libs, and the walk: libbaz (through libfoo) is bundled, libonlyvk (only through libvulkan) is not.
for l in libfoo.so.1 libbaz.so.1; do [[ -f $st/usr/lib/quince/runtime/lib/$l ]] || fail "appimage_no_excluded_libs: $l not staged"; done
for l in libc.so.6 libvulkan.so.1 libonlyvk.so.1; do [[ ! -e $st/usr/lib/quince/runtime/lib/$l ]] || fail "appimage_no_excluded_libs: $l staged"; done
# appimage_host_libs (I1): the excluded libraries bundled ELFs need, for AppRun `check`; never a bundled one.
[[ $(cat "$st/usr/share/quince/host-libs.txt" 2>/dev/null | tr "\n" " ") == "libc.so.6 libglib-2.0.so.0 libgtk-4.so.1 libstdc++.so.6 libusb-1.0.so.0 libvulkan.so.1 libwebkitgtk-6.0.so.4 libxkbcommon.so.0 " ]] \
  || fail "appimage_host_libs: $(cat "$st/usr/share/quince/host-libs.txt" 2>/dev/null | tr "\n" " ")"
# appimage_lib_wrapper: QEMU's tools (qemu-img beside QEMU for reims-ctl) and any ELF loading bundled libraries get one; it adds runtime/lib and execs the real binary.
w=$st/usr/lib/quince/bin
[[ -x $w/qemu-system-x86_64 && -x $w/qemu-img && ! -e $w/reims-ctl && ! -e $w/reims-util ]] || fail "appimage_lib_wrapper: wrappers $(ls "$w" 2>/dev/null | tr '\n' ' ')"
grep -q LD_LIBRARY_PATH "$st/AppRun" && fail "appimage_lib_wrapper: AppRun mentions LD_LIBRARY_PATH"
if [[ -x $w/qemu-system-x86_64 ]]; then
  real=$st/usr/lib/quince/runtime/bin/qemu-system-x86_64; cp "$real" "$t/real.bak"
  printf '#!/bin/sh\necho "LD=$LD_LIBRARY_PATH ARGS=$*"\n' >"$real"
  got=$(LD_LIBRARY_PATH=/host/x sh "$w/qemu-system-x86_64" -a 'b c')
  [[ $got == "LD=$(readlink -f "$w")/../runtime/lib:/host/x ARGS=-a b c" ]] || fail "appimage_lib_wrapper: got '$got'"
  got=$(env -u LD_LIBRARY_PATH sh "$w/qemu-system-x86_64")
  [[ $got == "LD=$(readlink -f "$w")/../runtime/lib ARGS=" ]] || fail "appimage_lib_wrapper (no LD_LIBRARY_PATH): got '$got'"
  cp "$t/real.bak" "$real"
fi
# appimage_asset_tree
for sub in guest manager icons; do
  diff -r "$b/share/quince/$sub" "$st/usr/share/quince/$sub" >/dev/null || fail "appimage_asset_tree: $sub differs from the build"
done
! find "$st/usr/share/quince" -path '*/src/*' | grep -q . || fail "appimage_asset_tree: a src/ path is staged"
bash "$root/tests/quince-asset-tree-tests.sh" "$st/usr/share/quince" "$root/tests/fixtures/asset-tree.txt" >"$t/at" 2>&1 \
  || fail "appimage_asset_tree: quince-asset-tree-tests.sh: $(grep FAIL "$t/at")"

# appimage_runpath: a runtime ELF that pulls a bundled library without $ORIGIN/../lib, and a usr/bin stub
# that needs a library that is not excluded.
ldd_line libfoo.so.1 >"$fx/qemu-img.ldd"; need qemu-img libfoo.so.1
expect runpath_missing 1 "qemu-img"
rm "$fx/qemu-img.ldd" "$fx/qemu-img.dyn"
# appimage_libs_in_bundle: under the wrapper's LD_LIBRARY_PATH a bundled library still loads from the host -> 1.
FAKE_NOLD=1 expect libs_not_in_bundle 1 "not the bundle"
printf ' 0x0000000000000001 (NEEDED)             Shared library: [libfoo.so.1]\n' >>"$fx/quince-launch.dyn"
expect usr_bin_needs 1 "quince-launch.*libfoo.so.1"
exit $rc
