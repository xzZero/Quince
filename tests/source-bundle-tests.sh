#!/usr/bin/env bash
# P8 G1: packaging/make-source-bundle.sh and packaging/lock-ubuntu-sources.sh, on a fake cache, a fake lock and
# fake dpkg/apt tools (no network: QUINCE_BUNDLE_OFFLINE=1).
# Usage: source-bundle-tests.sh REPO_ROOT   (TMPDIR must be set)
set -u
root=$(cd "${1:?repo root}" && pwd)
t=$(mktemp -d "${TMPDIR:?set TMPDIR}/srcbundle.XXXXXX") || exit 1
trap 'rm -rf "$t"' EXIT
rc=0
fail() { echo "FAIL $*"; rc=1; }
sha() { sha256sum "$1" | cut -d' ' -f1; }

# --- fixture repo: the real scripts and patches, a fake appimage script and lock
fx=$t/repo
mkdir -p "$fx/packaging/patches" "$fx/scripts" "$t/cache/ubuntu-sources" "$t/libs"
cp "$root"/packaging/{make-source-bundle.sh,lock-ubuntu-sources.sh,qemu-manifest.json,source-map.txt} "$fx/packaging/"
cp "$root"/packaging/patches/* "$fx/packaging/patches/"
cp "$root"/scripts/{reims-pins.env,build-qemu-reims.sh,cmake-sdl-wrapper.sh,build-deps-apt.txt} "$fx/scripts/"
echo '#!/bin/sh' >"$fx/packaging/build-appimage.sh"
mk=$fx/packaging/make-source-bundle.sh

# fake cache: one small file per pin, and the pin table with their hashes
bash "$mk" --print-pins >"$t/pins.real" || { fail "--print-pins"; exit 1; }
: >"$t/pins"
while read -r kind a b c d; do
  case $kind in
    archives|type2-runtime) echo "fake $a" >"$t/cache/$a"; echo "$kind $a $b $(sha "$t/cache/$a") $d" >>"$t/pins" ;;
    generated) echo "fake $a" >"$t/cache/$a"; echo "$kind $a $(sha "$t/cache/$a")" >>"$t/pins" ;;
    *) echo "$kind $a $b $c $d" >>"$t/pins" ;;
  esac
done <"$t/pins.real"
[[ -s $t/pins ]] || fail "empty pin table"

# fake Ubuntu source: libfoo.so.1 from foo 1.0-1
echo fakeorig >"$t/cache/ubuntu-sources/foo_1.0.orig.tar.xz"; echo fakedeb >"$t/cache/ubuntu-sources/foo_1.0-1.debian.tar.xz"
cat >"$t/cache/ubuntu-sources/foo_1.0-1.dsc" <<D
Format: 3.0 (quilt)
Source: foo
Checksums-Sha256:
 $(sha "$t/cache/ubuntu-sources/foo_1.0.orig.tar.xz") 8 foo_1.0.orig.tar.xz
 $(sha "$t/cache/ubuntu-sources/foo_1.0-1.debian.tar.xz") 8 foo_1.0-1.debian.tar.xz
D
echo "libfoo.so.1 libfoo1 foo 1.0-1 http://archive.invalid/pool/main/f/foo/foo_1.0-1.dsc $(sha "$t/cache/ubuntu-sources/foo_1.0-1.dsc")" >"$fx/packaging/ubuntu-sources.lock"
echo lib >"$t/libs/libfoo.so.1"

run() { # run OUTDIR [extra args]: prints stderr to $t/err
  local out=$1; shift
  QUINCE_BUNDLE_OFFLINE=1 QUINCE_BUNDLE_TEST_PINS=$t/pins bash "$mk" 9.9.9-test --cache "$t/cache" --out "$out" "$@" 2>"$t/err" >"$t/outlog"
}
tb() { echo "$1/Quince-9.9.9-test-gpl-sources.tar.xz"; }

# --- 1 build, determinism
run "$t/out1" --libs "$t/libs" || { fail "bundle build: $(cat "$t/err")"; exit 1; }
[[ -f $(tb "$t/out1") ]] || { fail "no tarball"; exit 1; }
find "$t/cache" -type f -exec touch -d '2001-01-01' {} +   # file times must not matter
run "$t/out2" --libs "$t/libs" || fail "second build: $(cat "$t/err")"
[[ $(sha "$(tb "$t/out1")") == "$(sha "$(tb "$t/out2")")" ]] || fail "two runs give different tarballs"

# --- 2 contents
x=$t/x; mkdir "$x"; tar -xJf "$(tb "$t/out1")" -C "$x" || fail "does not unpack"
(cd "$x" && sha256sum -c --quiet SHA256SUMS >/dev/null 2>&1) || fail "SHA256SUMS does not verify"
for f in source-map.txt SOURCES.txt qemu-subprojects.tar.xz cargo-vendor.tar.xz build/scripts/build-qemu-reims.sh build/scripts/reims-pins.env \
  build/scripts/cmake-sdl-wrapper.sh build/scripts/build-deps-apt.txt build/packaging/build-appimage.sh build/packaging/patches/QEMU-SOURCES.txt \
  ubuntu-sources/foo_1.0-1.dsc ubuntu-sources/foo_1.0.orig.tar.xz ubuntu-sources/foo_1.0-1.debian.tar.xz; do
  [[ -f $x/$f ]] || fail "bundle lacks $f"
done
# bundle_patches_match_manifest: exactly the manifest's patches, byte for byte
want=$(jq -r '.patches[].name' "$root/packaging/qemu-manifest.json" | sort)
have=$(cd "$x/patches" && ls | sort)
[[ -n $want && $want == "$have" ]] || fail "bundle_patches_match_manifest: lists differ"
for n in $want; do cmp -s "$root/packaging/patches/$n" "$x/patches/$n" || fail "bundle_patches_match_manifest: $n differs"; done
# SOURCES.txt names every pinned revision (the four repo revs of reims-pins.env, every archive rev, every subproject rev)
revs=$(sed -n 's/^[A-Z0-9_]*_REV=\([0-9a-f]\{40\}\)$/\1/p' "$root/scripts/reims-pins.env"; awk '$1 ~ /^(archives|type2-runtime)$/ {print $2}' "$t/pins" | grep -oE '[0-9a-f]{40}'; awk '$1=="subproject"{print $4}' "$t/pins")
(( $(wc -l <<<"$revs") >= 12 )) || fail "too few pinned revisions found ($(wc -l <<<"$revs"))"
for r in $revs; do grep -q "$r" "$x/SOURCES.txt" || fail "SOURCES.txt does not name $r"; done
grep -q 'foo_1.0-1.dsc' "$x/SOURCES.txt" || fail "SOURCES.txt does not name the Ubuntu sources"
tar -tvJf "$(tb "$t/out1")" | awk '{print $2}' | grep -qvx '0/0' && fail "tar entries are not owned by 0/0"

# --- 3 failures
cp "$t/cache/$(awk '$1=="archives"{print $2; exit}' "$t/pins")" "$t/keep"
first=$t/cache/$(awk '$1=="archives"{print $2; exit}' "$t/pins")
echo corrupt >>"$first"
run "$t/out3" --libs "$t/libs" && fail "a corrupt cached archive was accepted"
grep -q 'SHA-256 mismatch' "$t/err" || fail "no 'SHA-256 mismatch' for a corrupt archive: $(cat "$t/err")"
cp "$t/keep" "$first"
rm "$first"
run "$t/out3" --libs "$t/libs" && fail "a missing archive was accepted offline"
grep -qi 'offline' "$t/err" || fail "missing archive offline: no 'offline' in: $(cat "$t/err")"
cp "$t/keep" "$first"
echo lib >"$t/libs/libbar.so.2"
run "$t/out4" --libs "$t/libs" && fail "a library without a lock entry was accepted"
grep -q 'libbar.so.2' "$t/err" || fail "the missing lock entry does not name libbar.so.2: $(cat "$t/err")"
rm "$t/libs/libbar.so.2"
echo broken >"$t/cache/ubuntu-sources/foo_1.0.orig.tar.xz"
run "$t/out5" --libs "$t/libs" && fail "a corrupt Ubuntu source file was accepted"
grep -q 'SHA-256 mismatch' "$t/err" || fail "corrupt Ubuntu source: no SHA-256 mismatch"
echo fakeorig >"$t/cache/ubuntu-sources/foo_1.0.orig.tar.xz"

# --- 4 lock-ubuntu-sources.sh with fake dpkg, dpkg-query and apt-get
b=$t/bin; sysd=$t/sys; st=$t/staged; mkdir -p "$b" "$sysd/pulseaudio" "$st"
for f in libfoo.so.1.0.0 libaaa.so.0; do echo "lib $f" >"$sysd/$f"; cp "$sysd/$f" "$st/$f"; done
ln -s libfoo.so.1.0.0 "$sysd/libfoo.so.1"; ln -s libfoo.so.1.0.0 "$st/libfoo.so.1"
echo "lib pc" >"$sysd/pulseaudio/libpulsecommon-16.1.so"; cp "$sysd/pulseaudio/libpulsecommon-16.1.so" "$st/"
cat >"$b/dpkg" <<'F'
#!/bin/sh
[ "$1" = -S ] || exit 2
case $2 in
  */libfoo.so.1*) echo "libfoo1:amd64: $2" ;;
  */libaaa.so.0) echo "libaaa0t64:amd64: $2" ;;
  */libpulsecommon-16.1.so) echo "libpulse0:amd64: $2" ;;
  *) echo "dpkg-query: no path found matching pattern $2" >&2; exit 1 ;;
esac
F
cat >"$b/dpkg-query" <<'F'
#!/bin/sh
case $4 in
  libfoo1*) echo "foo 1:1.0-1" ;;
  libaaa0t64*) echo "aaa 2.5-3ubuntu1" ;;
  libpulse0*) echo "pulseaudio 1:16.1+dfsg1-2" ;;
  *) exit 1 ;;
esac
F
cat >"$b/apt-get" <<'F'
#!/bin/sh
# apt-get source --print-uris SRC=VER
case $3 in
  foo=1:1.0-1) echo "'http://archive.invalid/pool/main/f/foo/foo_1.0-1.dsc' foo_1.0-1.dsc 1234 SHA256:aaaa$(printf '%060d' 1)"
               echo "'http://archive.invalid/pool/main/f/foo/foo_1.0.orig.tar.xz' foo_1.0.orig.tar.xz 99 SHA256:$(printf '%064d' 9)" ;;
  aaa=2.5-3ubuntu1) echo "'http://archive.invalid/pool/main/a/aaa/aaa_2.5-3ubuntu1.dsc' aaa_2.5-3ubuntu1.dsc 100 SHA256:$(printf '%064d' 2)" ;;
  pulseaudio=1:16.1+dfsg1-2) echo "'http://archive.invalid/pool/main/p/pulseaudio/pulseaudio_16.1+dfsg1-2.dsc' pulseaudio_16.1+dfsg1-2.dsc 100 SHA512:$(printf 'dsc-pulse\n' | sha512sum | cut -d' ' -f1)" ;;
  *) echo "E: Unable to find a source package for $3" >&2; exit 100 ;;
esac
F
cat >"$b/curl" <<'F'
#!/bin/sh
# fake curl: -o FILE URL
while [ "$1" != -o ]; do shift; done
printf 'dsc-pulse\n' >"$2"
F
chmod +x "$b"/*
lk() { PATH=$b:$PATH QUINCE_LOCK_LIBDIRS=$sysd bash "$fx/packaging/lock-ubuntu-sources.sh" "$1" 2>"$t/err" >"$t/lock.out"; }
lk "$st" || fail "lock script: $(cat "$t/err")"
want=$(printf '%s\n' \
  "libaaa.so.0 libaaa0t64 aaa 2.5-3ubuntu1 http://archive.invalid/pool/main/a/aaa/aaa_2.5-3ubuntu1.dsc $(printf '%064d' 2)" \
  "libfoo.so.1 libfoo1 foo 1:1.0-1 http://archive.invalid/pool/main/f/foo/foo_1.0-1.dsc aaaa$(printf '%060d' 1)" \
  "libfoo.so.1.0.0 libfoo1 foo 1:1.0-1 http://archive.invalid/pool/main/f/foo/foo_1.0-1.dsc aaaa$(printf '%060d' 1)" \
  "libpulsecommon-16.1.so libpulse0 pulseaudio 1:16.1+dfsg1-2 http://archive.invalid/pool/main/p/pulseaudio/pulseaudio_16.1+dfsg1-2.dsc $(printf 'dsc-pulse\n' | sha256sum | cut -d' ' -f1)")
[[ $(cat "$t/lock.out") == "$want" ]] || { fail "lock output differs:"; diff <(echo "$want") "$t/lock.out" | head; }
echo lib >"$st/libzzz.so.9"
lk "$st" && fail "lock script accepted a library no package owns"
grep -q 'libzzz.so.9' "$t/err" || fail "lock script does not name libzzz.so.9"
rm "$st/libzzz.so.9"
echo changed >"$st/libaaa.so.0"
lk "$st" && fail "lock script accepted a staged library that differs from the system's"
grep -q 'libaaa.so.0' "$t/err" || fail "lock script does not name libaaa.so.0"
[[ $(grep -c . "$t/err") -gt 0 ]] || fail "no error text"
# a lock line the bundle script cannot parse as the verifier reads it: no spaces in fields, 6 columns
awk 'NF != 6' "$t/lock.out" | grep -q . && fail "a lock line does not have 6 columns"

[[ $rc == 0 ]] && echo PASS
exit $rc
