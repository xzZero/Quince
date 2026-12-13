#!/usr/bin/env bash
# P8 V1: packaging/verify-release.sh on fake drafts: a fake root (the script reads its pins from the checkout
# it lives in), an extracted AppImage-like tree (QUINCE_VERIFY_EXTRACTED=1 skips extraction) and a fake bundle.
set -u
root=$(cd "${1:-.}" && pwd)
shift; RB=("$@")   # built quince, quinced, quince-debug (CTest passes them)
rc=0
fail() { echo "FAIL $*"; rc=1; }
t=${TMPDIR:-$HOME/Working_2/.quince-dev/tmp}/verify-release.$$; rm -rf "$t"; mkdir -p "$t"
# The .asc cases need a key that signs the case's own SHA256SUMS: a throwaway one made here (the fixture key in
# tests/fixtures/update has no secret part). Its agent is stopped and its home deleted with $t.
G=$t/gnupg; mkdir -m 700 -p "$G"
trap 'gpgconf --homedir "$G" --kill gpg-agent 2>/dev/null; rm -rf "$t"' EXIT
GNUPGHOME=$G gpg --batch --quiet --passphrase '' --quick-gen-key 'Quince verify-release test <test@example.invalid>' ed25519 sign never 2>/dev/null \
  || { echo "FAIL gpg cannot make the test key"; exit 1; }
GNUPGHOME=$G gpg --batch --armor --export >"$t/signer.asc"
sign() { GNUPGHOME=$G gpg --batch --quiet --yes --armor --detach-sign -o "$2" "$1"; }   # sign FILE ASC
[[ -x $root/packaging/verify-release.sh ]] || { echo "FAIL packaging/verify-release.sh missing or not executable"; exit 1; }
h() { sha256sum "$1" | cut -d' ' -f1; }
V=0.1.0-alpha.1
APP=Quince-$V-x86_64.AppImage BUN=Quince-$V-gpl-sources.tar.xz SUMS=SHA256SUMS-$V.txt
revs=(4571bc5 3731afd 0b0ac58 7867384 b52ca86 4bd064d 8ca302e 2970e56 8cf17aa e230f47 cfff805)

# mkcase NAME PRE POST: PRE (eval) edits $c/tree, $c/b (the bundle's content) or $c/root before packing; POST edits $c/dir after.
mkcase() {
  c=$t/$1; rm -rf "$c"
  mkdir -p "$c/root/packaging/patches" "$c/root/scripts" "$c/dir" "$c/tree/usr/bin" "$c/tree/usr/lib/quince/runtime/"{bin,lib} \
    "$c/tree/usr/share/quince/licenses/ubuntu/libfoo1" "$c/b/"{archives,ubuntu-sources,patches,type2-runtime,build/packaging}
  cp "$root/packaging/verify-release.sh" "$root/packaging/qemu-gate.sh" "$root/packaging/release-key.asc" "$c/root/packaging/"
  echo 'project(Quince VERSION 0.1.0 LANGUAGES C CXX)' >"$c/root/CMakeLists.txt"
  printf 'REIMS_REV=3731afd9b13416a24f74ec27a90b3913aef2dcc0\nQEMU_REV=4571bc5fecb039e8cfd6837e077810fbe074e11b\nM2V_REV=0b0ac58eb0f69ed3b37007fbdf3b135a46f90699\nUTIL_REV=7867384c0ab703b4c6aae36cbbb1a35fcffc8321\n' >"$c/root/scripts/reims-pins.env"
  echo "fake type2-runtime" >"$c/dir/$APP"
  echo "RUNTIME_SHA256=$(h "$c/dir/$APP")" >"$c/root/packaging/build-appimage.sh"
  # QEMU pin
  echo one >"$c/root/packaging/patches/qemu-a.patch"; echo two >"$c/root/packaging/patches/metal2vulkan-b.patch"
  cp "$c/root/packaging/patches/"*.patch "$c/b/patches/"
  pa=$(h "$c/root/packaging/patches/qemu-a.patch"); pb=$(h "$c/root/packaging/patches/metal2vulkan-b.patch")
  printf 'x\nqemu-a.patch %s\nmetal2vulkan-b.patch %s\n' "$pa" "$pb" >"$c/root/packaging/patches/QEMU-SOURCES.txt"
  R=$c/tree/usr/lib/quince/runtime
  echo qemu >"$R/bin/qemu-system-x86_64"; cp "$(type -P true)" "$R/bin/qemu-img"; echo "so" >"$R/lib/libfoo.so.1"
  # I4: a real ELF (NEEDED libc.so.6, an excluded library) with its wrapper; AppRun must parse.
  mkdir -p "$c/tree/usr/lib/quince/bin" "$c/root/packaging/appimage"
  printf '%s\n' '#!/bin/sh' 'here=$(dirname "$(readlink -f "$0")")' 'exec "$here/../runtime/bin/qemu-img" "$@"' >"$c/tree/usr/lib/quince/bin/qemu-img"
  chmod 755 "$c/tree/usr/lib/quince/bin/qemu-img"
  printf '#!/bin/bash\nexit 0\n' >"$c/tree/AppRun"; chmod 755 "$c/tree/AppRun"
  printf '# upstream\nlibc.so.6\n' >"$c/root/excl"; echo 'libvulkan.so.1  # local' >"$c/root/packaging/appimage/excludelist.local"
  jq -n --arg qs "$(h "$R/bin/qemu-system-x86_64")" --arg qi "$(h "$R/bin/qemu-img")" --arg pa "$pa" --arg pb "$pb" '{
    provenance:"runner", source_runs:["1","2"], sources:{"reims-vgpu":"a","metal2vulkan":"b","qemu-reims-vgpu":"c","reims-util":"d"},
    patches:[{name:"qemu-a.patch",sha256:$pa},{name:"metal2vulkan-b.patch",sha256:$pb}],
    stripped_sha256:$qs, files:{"bin/qemu-img":$qi}}' >"$c/root/packaging/qemu-manifest.json"
  # the tree
  printf '#!/bin/sh\necho "Quince version: %s"\n' "$V" >"$c/tree/usr/bin/quince"; chmod +x "$c/tree/usr/bin/quince"
  printf '\177ELF\0GLIBC_2.38\0GLIBC_2.2.5\0' >"$c/tree/usr/bin/fakeelf"
  # Auto-update: the release key gpgv uses, dearmored from the repo's packaging/release-key.asc (as build-appimage.sh does).
  gpg --batch --dearmor <"$root/packaging/release-key.asc" >"$c/tree/usr/share/quince/release-key.gpg"
  L=$c/tree/usr/share/quince/licenses
  for f in LICENSE NOTICE THIRD_PARTY_NOTICES.md GPL-SOURCES.txt rust-crates.txt ubuntu/libfoo1/copyright; do echo "$f" >"$L/$f"; done
  # the bundle
  for r in "${revs[@]}"; do echo "$r" >"$c/b/archives/src-$r.tar.gz"; done
  echo sub >"$c/b/qemu-subprojects.tar.xz"; echo vend >"$c/b/cargo-vendor.tar.xz"
  echo ba >"$c/b/build/packaging/build-appimage.sh"; echo rb >"$c/b/type2-runtime/REBUILD.txt"
  for f in type2-runtime-fedfad5.tar.gz fuse-3.15.0.tar.xz squashfuse-0.5.2.tar.gz; do echo "$f" >"$c/b/type2-runtime/$f"; done
  U=$c/b/ubuntu-sources
  echo orig >"$U/foo_1.2.orig.tar.xz"; echo deb >"$U/foo_1.2-3.debian.tar.xz"
  printf 'Source: foo\nChecksums-Sha256:\n %s 5 foo_1.2.orig.tar.xz\n %s 4 foo_1.2-3.debian.tar.xz\nFiles:\n x 1 y\n' "$(h "$U/foo_1.2.orig.tar.xz")" "$(h "$U/foo_1.2-3.debian.tar.xz")" >"$U/foo_1.2-3.dsc"
  echo "libfoo.so.1 libfoo1 foo 1:1.2-3 https://example.invalid/foo.dsc $(h "$U/foo_1.2-3.dsc")" >"$c/root/packaging/ubuntu-sources.lock"
  echo map >"$c/b/source-map.txt"; echo src >"$c/b/SOURCES.txt"; echo sums >"$c/b/SHA256SUMS"
  eval "${2:-:}"
  xpin
  tar --sort=name --owner=0 --group=0 -C "$c/b" -cJf "$c/dir/$BUN" .
  rm -rf "$c/dir.extracted"; cp -a "$c/tree" "$c/dir.extracted"
  ( cd "$c/dir" && sha256sum "$APP" "$BUN" >"$SUMS" )
  eval "${3:-:}"
}
xpin() { echo "EXCLUDELIST_SHA256=$(h "$c/root/excl")" >>"$c/root/packaging/build-appimage.sh"; }
# expect NAME EXIT [TEXT...]: run the script on the case; each TEXT must appear in the output.
run() { local x=(--excludelist "$c/root/excl"); [[ -z ${NOEXL:-} ]] || x=(); mkdir -p "$t/tmp"; ( cd "$c/root" && env TMPDIR=$t/tmp ${XPATH:+PATH=$XPATH} QUINCE_VERIFY_EXTRACTED=1 packaging/verify-release.sh --dir "$c/dir" --tag "${TAG:-v$V}" "${x[@]}" 2>&1 ); }
expect() {
  local n=$1 want=$2 out code; shift 2
  out=$(run); code=$?
  [[ $code == "$want" ]] || fail "$n: exit $code, want $want: $out"
  for s in "$@"; do grep -q -- "$s" <<<"$out" || fail "$n: no '$s' in: $out"; done
  last=$out
}

mkcase good : :
expect good 0 "PASS checksums" "PASS package" "PASS layout" "PASS runtime" "PASS GPL source bundle" "PASS secrets" "PASS version" "PASS notices" "PASS glibc" "PASS updater"
! grep -q '^FAIL' <<<"$last" || fail "good: a FAIL line"
[[ -d $t/tmp && -z $(ls -A "$t/tmp") ]] || fail "good: temp dir left behind: $(ls -A "$t/tmp")"
! grep -qE '^(PASS|FAIL).*(/home/|\.quince-dev)' <<<"$last" || fail "good: output leaks a path"

mkcase wrong_sum : 'sed -i "s/^./0/" "$c/dir/$SUMS"';       expect wrong_sum 1 "FAIL checksums"
mkcase sums_missing : 'rm "$c/dir/$SUMS"';                   expect sums_missing 1 "FAIL checksums"
mkcase traversal : 'echo "$(h "$c/dir/$APP")  ../$APP" >>"$c/dir/$SUMS"'; expect traversal 1 "FAIL checksums"
mkcase malformed : 'echo "not a sum line" >>"$c/dir/$SUMS"'; expect malformed 1 "FAIL checksums"
mkcase dup_line : 'head -1 "$c/dir/$SUMS" >>"$c/dir/$SUMS"'; expect dup_line 1 "FAIL checksums"
mkcase extra_asset : 'echo x >"$c/dir/extra.bin"';       expect extra_asset 1 "FAIL checksums"
mkcase zsync : 'echo x >"$c/dir/$APP.zsync"';            expect zsync 1 "FAIL updater"
mkcase missing_asset : 'rm "$c/dir/$BUN"';               expect missing_asset 1 "FAIL checksums"
mkcase missing_patch 'rm "$c/b/patches/qemu-a.patch"';     expect missing_patch 1 "FAIL GPL source bundle"
mkcase extra_patch 'echo x >"$c/b/patches/extra.patch"';   expect extra_patch 1 "FAIL GPL source bundle"
mkcase altered_patch 'echo x >>"$c/b/patches/qemu-a.patch"'; expect altered_patch 1 "FAIL GPL source bundle"
mkcase no_sources_txt 'rm "$c/b/SOURCES.txt"';             expect no_sources_txt 1 "FAIL GPL source bundle"
mkcase no_archive 'rm "$c/b/archives/src-4571bc5.tar.gz"'; expect no_archive 1 "FAIL GPL source bundle"
mkcase no_ubuntu_src 'rm "$c/b/ubuntu-sources/foo_1.2-3.dsc"'; expect no_ubuntu_src 1 "FAIL GPL source bundle"
mkcase unlocked_lib 'echo so >"$c/tree/usr/lib/quince/runtime/lib/libbar.so.2"'; expect unlocked_lib 1 "FAIL GPL source bundle" "libbar.so.2"
mkcase bundle_symlink 'ln -s /etc/passwd "$c/b/ln"'; expect bundle_symlink 1 "FAIL GPL source bundle"
mkcase partial_marker 'echo "QUINCE_BUNDLE_PARTIAL=1" >"$c/b/PARTIAL"'; expect partial_marker 1 "FAIL GPL source bundle" "PARTIAL"
mkcase no_build_appimage 'rm "$c/b/build/packaging/build-appimage.sh"'; expect no_build_appimage 1 "FAIL GPL source bundle" "build-appimage.sh"
mkcase no_rebuild_txt 'rm "$c/b/type2-runtime/REBUILD.txt"'; expect no_rebuild_txt 1 "FAIL GPL source bundle" "REBUILD.txt"
mkcase no_fuse_src 'rm "$c/b/type2-runtime/fuse-3.15.0.tar.xz"'; expect no_fuse_src 1 "FAIL GPL source bundle" "fuse-"
mkcase key 'printf -- "-----BEGIN OPENSSH PRIVATE KEY-----\nabc\n" >"$c/tree/usr/share/quince/k.txt"'; expect key 1 "FAIL secrets" "k.txt"
! grep -q 'abc' <<<"$last" || fail "key: output shows the match"
mkcase token 'echo "ghp_0123456789abcdefghijklmnopqrstuvwxyz" >"$c/tree/usr/share/quince/t.txt"'; expect token 1 "FAIL secrets"
mkcase home_in_elf 'printf "\177ELF\0/home/someone/x\0" >"$c/tree/usr/bin/h"'; expect home_in_elf 1 "FAIL secrets"
mkcase known_hosts 'touch "$c/tree/usr/share/quince/known_hosts"'; expect known_hosts 1 "FAIL secrets"
mkcase glibc 'printf "\177ELF\0GLIBC_2.40\0" >"$c/tree/usr/bin/bad"'; expect glibc 1 "FAIL glibc" "bad"
mkcase glibc_ok 'printf "\177ELF\0GLIBC_2.39\0" >"$c/tree/usr/bin/ok"'; expect glibc_ok 0
mkcase no_copyright 'rm "$c/tree/usr/share/quince/licenses/ubuntu/libfoo1/copyright"'; expect no_copyright 1 "FAIL notices" "libfoo1"
mkcase no_notice 'rm "$c/tree/usr/share/quince/licenses/NOTICE"'; expect no_notice 1 "FAIL notices"
mkcase updater 'printf "\177ELF\0https://api.github.com/repos/x/y/releases/latest\0" >"$c/tree/usr/bin/u"'; expect updater 1 "FAIL updater"
# Auto-update: the keyring must be there and hold exactly the release key; an update URL names only the two allowed hosts.
mkcase no_keyring 'rm "$c/tree/usr/share/quince/release-key.gpg"'; expect no_keyring 1 "FAIL updater" "release-key.gpg"
mkcase other_key 'gpg --batch --dearmor <"$root/tests/fixtures/update/test-key.asc" >"$c/tree/usr/share/quince/release-key.gpg"'
expect other_key 1 "FAIL updater" "fingerprint"
mkcase two_keys 'gpg --batch --dearmor <"$root/tests/fixtures/update/test-key.asc" >>"$c/tree/usr/share/quince/release-key.gpg"'
expect two_keys 1 "FAIL updater" "fingerprint"
mkcase foreign_url 'printf "\177ELF\0https://evil.example/xzZero/Quince/releases/download/v\0" >"$c/tree/usr/bin/u"'; expect foreign_url 1 "FAIL updater" "usr/bin/u"
mkcase foreign_url_apprun 'printf "#!/bin/bash\nu=https://github.com/someone/Quince/releases/download\n" >"$c/tree/AppRun"'; expect foreign_url_apprun 1 "FAIL updater" "AppRun"
mkcase foreign_api 'printf "\177ELF\0https://api.github.com/repos/other/Quince/releases\0" >"$c/tree/usr/bin/u"'; expect foreign_api 1 "FAIL updater"
mkcase other_project 'printf "\177ELF\0https://github.com/macports/macports-base/releases/download/v2.12.7/x.pkg\0" >"$c/tree/usr/bin/u"'; expect other_project 0 "PASS updater"
mkcase merged_literal 'printf "\177ELF\0https://github.com/xzZero/Quince/releases/downloe/releases\0" >"$c/tree/usr/bin/u"'; expect merged_literal 0 "PASS updater"
mkcase lookalike_repo 'printf "\177ELF\0https://github.com/xzZero/Quince-evil/releases/download/v\0" >"$c/tree/usr/bin/u"'; expect lookalike_repo 1 "FAIL updater" "usr/bin/u"
mkcase allowed_urls 'printf "\177ELF\0https://api.github.com/repos/xzZero/Quince/releases\0https://github.com/xzZero/Quince/releases/tag/v\0" >"$c/tree/usr/bin/u"; printf "#!/bin/bash\nu=https://github.com/xzZero/Quince/releases/download\n" >"$c/tree/AppRun"'
expect allowed_urls 0 "PASS updater"
# SHA256SUMS-<v>.txt.asc, when uploaded, must verify (gpgv) against the checkout's packaging/release-key.asc.
mkcase signed 'cp "$t/signer.asc" "$c/root/packaging/release-key.asc"' 'sign "$c/dir/$SUMS" "$c/dir/$SUMS.asc"'; expect signed 0 "PASS checksums"
mkcase signed_foreign : 'sign "$c/dir/$SUMS" "$c/dir/$SUMS.asc"'; expect signed_foreign 1 "FAIL checksums" "signature does not verify"
mkcase signed_garbage 'cp "$t/signer.asc" "$c/root/packaging/release-key.asc"' 'echo sig >"$c/dir/$SUMS.asc"'; expect signed_garbage 1 "FAIL checksums" "signature does not verify"
mkcase signed_other 'cp "$t/signer.asc" "$c/root/packaging/release-key.asc"' 'echo other >"$t/other"; sign "$t/other" "$c/dir/$SUMS.asc"'
expect signed_other 1 "FAIL checksums" "signature does not verify"
mkcase signed_no_key 'rm "$c/root/packaging/release-key.asc"' 'sign "$c/dir/$SUMS" "$c/dir/$SUMS.asc"'; expect signed_no_key 1 "FAIL checksums" "release-key.asc"
mkcase bad_runtime : 'echo other >"$c/dir/$APP"; ( cd "$c/dir" && sha256sum "$APP" "$BUN" >"$SUMS" )'; expect bad_runtime 1 "FAIL runtime"
# appimagetool_runtime: a real-shaped runtime (ELF with .digest_md5 and .upd_info). appimagetool fills .digest_md5,
# so the pin is compared with it zeroed; an all-zero .upd_info (several dump lines) is no update information.
rtpost() { # UPD: .upd_info content file
  head -c 16 /dev/zero >"$t/d0"; printf '0123456789abcdef' >"$t/d1"; head -c 1024 /dev/zero >"$t/u0"
  objcopy --add-section .digest_md5="$t/d0" --add-section .upd_info="${UPD:-$t/u0}" "$(type -P true)" "$t/rt"
  echo "RUNTIME_SHA256=$(h "$t/rt")" >"$c/root/packaging/build-appimage.sh"
  xpin
  objcopy --update-section .digest_md5="$t/d1" "$t/rt" "$c/dir/$APP"
  ( cd "$c/dir" && sha256sum "$APP" "$BUN" >"$SUMS" )
}
mkcase appimagetool_runtime : rtpost; expect appimagetool_runtime 0 "PASS runtime" "PASS updater"
{ printf 'https://x/y.zsync'; head -c 1007 /dev/zero; } >"$t/u1"
UPD=$t/u1 mkcase runtime_upd_info : rtpost; expect runtime_upd_info 1 "FAIL updater"
mkcase version_mismatch 'sed -i "s/alpha.1/alpha.2/" "$c/tree/usr/bin/quince"'; expect version_mismatch 1 "FAIL version"
mkcase cmake_mismatch 'echo "project(Quince VERSION 0.2.0 LANGUAGES C)" >"$c/root/CMakeLists.txt"'; expect cmake_mismatch 1 "FAIL version"
mkcase gate_fail 'echo changed >"$c/tree/usr/lib/quince/runtime/bin/qemu-img"'; expect gate_fail 1 "FAIL package"
# fail closed on missing inputs and tools
mkcase no_lock 'rm "$c/root/packaging/ubuntu-sources.lock"'; expect no_lock 1 "FAIL notices" "ubuntu-sources.lock"
mkcase empty_lock ': >"$c/root/packaging/ubuntu-sources.lock"'; expect empty_lock 1 "FAIL notices" "no entries"
mkcase bad_lock 'echo "libfoo.so.1 libfoo1 foo 1:1.2-3 u zz" >"$c/root/packaging/ubuntu-sources.lock"'; expect bad_lock 1 "FAIL notices" "malformed"
mkcase empty_pins ': >"$c/root/scripts/reims-pins.env"'; expect empty_pins 1 "FAIL GPL source bundle" "reims-pins.env"
# a PATH without readelf (or jq): the script says so and fails instead of passing the checks that need them
mkdir -p "$t/nobin"; for x in /usr/bin/*; do [[ ${x##*/} == readelf ]] || ln -sf "$x" "$t/nobin/"; done
mkcase no_readelf; XPATH=$t/nobin expect no_readelf 1 "FAIL tools" "readelf"
rm -f "$t/nobin/jq"; XPATH=$t/nobin expect no_jq 1 "FAIL tools" "jq"
# Ubuntu sources: exact version, every file the .dsc lists, hashes
mkcase ubuntu_prefix_version 'mv "$c/b/ubuntu-sources/foo_1.2-3.dsc" "$c/b/ubuntu-sources/foo_1.2-3.1.dsc"'; expect ubuntu_prefix_version 1 "FAIL GPL source bundle" "foo_1.2-3.dsc"
mkcase ubuntu_no_orig 'rm "$c/b/ubuntu-sources/foo_1.2.orig.tar.xz"'; expect ubuntu_no_orig 1 "FAIL GPL source bundle" "orig"
mkcase ubuntu_no_debian 'rm "$c/b/ubuntu-sources/foo_1.2-3.debian.tar.xz"'; expect ubuntu_no_debian 1 "FAIL GPL source bundle" "debian"
mkcase ubuntu_bad_orig 'echo x >>"$c/b/ubuntu-sources/foo_1.2.orig.tar.xz"'; expect ubuntu_bad_orig 1 "FAIL GPL source bundle" "orig"
mkcase ubuntu_bad_dsc 'echo "# x" >>"$c/b/ubuntu-sources/foo_1.2-3.dsc"'; expect ubuntu_bad_dsc 1 "FAIL GPL source bundle" "differs from ubuntu-sources.lock"
# the runtime pin line: A1 may indent, quote or export it, or comment it
pinfile() { printf '%s\n' "$1" >"$c/root/packaging/build-appimage.sh"; xpin; }
for form in '  RUNTIME_SHA256="@"' "export RUNTIME_SHA256='@' # pin" 'RUNTIME_SHA256=@   ' '	RUNTIME_SHA256=@'; do
  mkcase pin_form ':'; pinfile "${form//@/$(h "$c/dir/$APP")}"; expect pin_form 0 "PASS runtime"
done
mkcase pin_two ':'; echo "RUNTIME_SHA256=$(printf '1%.0s' {1..64})" >>"$c/root/packaging/build-appimage.sh"; expect pin_two 1 "FAIL runtime" "exactly one"
mkcase pin_none ':'; pinfile "# nothing"; expect pin_none 1 "FAIL runtime" "exactly one"
mkcase pin_short ':'; pinfile "RUNTIME_SHA256=abc"; expect pin_short 1 "FAIL runtime" "exactly one"
# secrets: real material fails, the literal names in Quince's own binaries do not
mkcase literal_names 'printf "\177ELF\0api-token\0[api-token]\0known_hosts\0UserKnownHostsFile\0" >"$c/tree/usr/bin/lit"'; expect literal_names 0 "PASS secrets"
mkcase api_token_value 'echo "api-token=0123456789abcdef0123456789abcdef0123" >"$c/tree/usr/share/quince/a.cfg"'; expect api_token_value 1 "FAIL secrets" "a.cfg"
mkcase host_key_line 'echo "host.example ssh-ed25519 AAAAC3NzaC1lZDI1NTE5AAAAIOMqqnkVzrm0SdG6UOoqKLsabgH5C9okWi0dh2l9GKJl" >"$c/tree/usr/share/quince/kh"'; expect host_key_line 1 "FAIL secrets" "kh"
# the real built binaries pass the secrets check: no compiled-in literal names, no build paths
if (( ${#RB[@]} == 3 )); then
  mkcase real_bins 'mkdir -p "$c/tree/usr/lib/quince/real"; cp "${RB[@]}" "$c/tree/usr/lib/quince/real/"'
  out=$(run); grep -q "^PASS secrets" <<<"$out" || fail "real_bins: $out"
  # In usr/bin, as in the AppImage: quinced's update URLs pass, and its MacPorts downloads are not update URLs.
  mkcase real_bins_updater 'cp "${RB[@]}" "$c/tree/usr/bin/"'
  out=$(run); grep -q "^PASS updater" <<<"$out" || fail "real_bins_updater: $out"
else fail "real_bins: pass the built quince, quinced and quince-debug as arguments 2-4"; fi
# third-party libs and QEMU may carry /home/ and PEM header strings; Quince's own files may not
mkcase thirdparty_strings 'printf "\177ELF\0/home/x/a.svg\0-----BEGIN RSA PRIVATE KEY-----\0" >"$c/tree/usr/lib/quince/runtime/lib/libfoo.so.1"'; expect thirdparty_strings 0 "PASS secrets"
mkcase planted_in_own_elf 'printf "\177ELF\0-----BEGIN RSA PRIVATE KEY-----\0" >"$c/tree/usr/bin/own"'; expect planted_in_own_elf 1 "FAIL secrets" "usr/bin/own"
mkcase planted_token_beside_lib 'echo "ghp_0123456789abcdefghijklmnopqrstuvwxyz" >>"$c/tree/usr/lib/quince/runtime/lib/x.txt"; printf "ghp_0123456789abcdefghijklmnopqrstuvwxyz" >"$c/tree/usr/share/quince/t"'; expect planted_token_beside_lib 1 "FAIL secrets" "share/quince/t"
# /home/: upstream firmware blobs in runtime/share/qemu are skipped; Quince's own files anywhere else still fail
mkcase firmware_home 'mkdir -p "$c/tree/usr/lib/quince/runtime/share/qemu"; printf "OVMF\0/home/kraxel/Build/SecMain.dll\0" >"$c/tree/usr/lib/quince/runtime/share/qemu/edk2-x86_64-code.fd"'
expect firmware_home 1 "FAIL package"; grep -q "^PASS secrets" <<<"$last" || fail "firmware_home: secrets did not pass: $last"
mkcase home_in_own_script 'mkdir -p "$c/tree/usr/share/quince/guest/agent"; printf "#!/bin/sh\n# e.g. /home/u/Quince-share/a\n" >"$c/tree/usr/share/quince/guest/agent/x.sh"'
expect home_in_own_script 1 "FAIL secrets" "guest/agent/x.sh"
mkcase home_beside_firmware 'mkdir -p "$c/tree/usr/lib/quince/runtime/share/quince-own"; echo "/home/x" >"$c/tree/usr/lib/quince/runtime/share/quince-own/f"'
expect home_beside_firmware 1 "FAIL secrets" "share/quince-own/f"
mkcase tag_bad : ':'; TAG=v0.1.0-alpha.2 expect tag_bad 1 "FAIL"
mkcase tag_syntax : ':'; TAG='../x' expect tag_syntax 2
# the ROM/submodule revisions verify-release.sh requires are the archives make-source-bundle.sh pins (G1 had 8cf17ae for 8cf17aa)
rv=$(sed -n 's/.*for r in "\${revs\[@\]}" \([0-9a-f ]*\);.*/\1/p' "$root/packaging/verify-release.sh"); [[ -n $rv ]] || fail "no ROM revision list found in verify-release.sh"
for r in $rv; do
  grep -qE "^archives [A-Za-z0-9-]+-$r[0-9a-f]*\.tar" "$root/packaging/make-source-bundle.sh" || fail "verify-release.sh revision $r is no archive pinned in make-source-bundle.sh"
done
# I4 layout: AppRun parses, safe modes and links, NEEDED within the bundle or the excludelists, wrappers.
mkcase no_excl : :; NOEXL=1 expect no_excl 1 "FAIL layout" "excludelist"
mkcase excl_unpinned : 'echo libz.so.1 >>"$c/root/excl"'; expect excl_unpinned 1 "FAIL layout" "EXCLUDELIST_SHA256"
mkcase need_unexcluded 'printf "libz.so.1\n" >"$c/root/excl"'; expect need_unexcluded 1 "FAIL layout" "needs libc.so.6"
mkcase apprun_syntax 'printf "#!/bin/bash\nif then\n" >"$c/tree/AppRun"'; expect apprun_syntax 1 "FAIL layout" "AppRun"
mkcase setuid 'chmod u+s "$c/tree/usr/bin/quince"'; expect setuid 1 "FAIL layout" "usr/bin/quince: setuid"
mkcase world_writable 'chmod o+w "$c/tree/usr/share/quince/licenses/NOTICE"'; expect world_writable 1 "FAIL layout" "world-writable"
mkcase link_escape 'ln -s /etc "$c/tree/usr/share/quince/etc"'; expect link_escape 1 "FAIL layout" "leaves the tree"
mkcase link_inside 'ln -s licenses/NOTICE "$c/tree/usr/share/quince/n"'; expect link_inside 0 "PASS layout"
mkcase no_wrapper 'rm "$c/tree/usr/lib/quince/bin/qemu-img"'; expect no_wrapper 1 "FAIL layout" "wrapper"
mkcase wrapper_target 'sed -i "s|runtime/bin/qemu-img|runtime/bin/other|" "$c/tree/usr/lib/quince/bin/qemu-img"'; expect wrapper_target 1 "FAIL layout" "does not exec"
# M1: GLIBCXX floor 3.4.32
mkcase glibcxx 'printf "\177ELF\0GLIBCXX_3.4.33\0" >"$c/tree/usr/bin/cxx"'; expect glibcxx 1 "FAIL glibc" "GLIBCXX_3.4.33"
mkcase glibcxx_ok 'printf "\177ELF\0GLIBCXX_3.4.32\0" >"$c/tree/usr/bin/cxx"'; expect glibcxx_ok 0 "PASS glibc"
# I5: the first line is quince's own; a quinced line after it is the host's service
mkcase version_quinced_line 'printf "#!/bin/sh\necho \"Quince version: %s\"\necho \"quinced: 0.0.9\"\n" "$V" >"$c/tree/usr/bin/quince"'; expect version_quinced_line 0 "PASS version"
mkcase version_only_quinced 'printf "#!/bin/sh\necho \"Quince version: 9\"\necho \"quinced: %s\"\n" "$V" >"$c/tree/usr/bin/quince"'; expect version_only_quinced 1 "FAIL version"
# M10: the temp dir follows RUNNER_TEMP
mkdir -p "$t/rtmp"; mkcase runner_temp : :
out=$(cd "$c/root" && RUNNER_TEMP=$t/rtmp TMPDIR=/nonexistent QUINCE_VERIFY_EXTRACTED=1 packaging/verify-release.sh --dir "$c/dir" --tag "v$V" --excludelist "$c/root/excl" 2>&1) || fail "runner_temp: $out"
exit $rc
