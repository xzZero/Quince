#!/usr/bin/env bash
# Makes the GPL corresponding-source bundle of a release: <out>/Quince-<version>-gpl-sources.tar.xz.
#   packaging/make-source-bundle.sh <version> [--cache DIR] [--out DIR] [--libs DIR] [--print-pins]
# Holds the pinned GitHub archives of QEMU, reims-vgpu, metal2vulkan, reims-util and the QEMU roms/ submodules, the
# meson subprojects QEMU fetches, the vendored Rust crates, the Ubuntu source packages of every bundled library
# (packaging/ubuntu-sources.lock), the AppImage runtime's sources, exactly the manifest's patches, the build scripts,
# source-map.txt, SOURCES.txt and SHA256SUMS. The tarball is deterministic (sorted, owner 0, SOURCE_DATE_EPOCH).
#   --cache  default cache/gpl-sources: every download lands here once and is checked against its pin
#   --out    default dist
#   --libs   the staged usr/lib/quince/runtime/lib: each library in it needs a lock entry (W1 passes it)
# Environment: QUINCE_BUNDLE_OFFLINE=1 never downloads; CARGO_HOME (and cargo on PATH) for the first cargo-vendor;
#   QUINCE_BUNDLE_PARTIAL=1 allows what is not final yet (a missing packaging/build-appimage.sh, an unpinned generated
#   file); QUINCE_BUNDLE_TEST_PINS=FILE replaces the pin table (tests only).
set -euo pipefail

die() { echo "make-source-bundle: $*" >&2; exit 1; }
say() { echo "==> $*"; }
root=$(cd "$(dirname "$0")/.." && pwd)

# Pin table. archives|type2-runtime: DIR FILE URL SHA256 WHAT (GitHub archives, as downloaded 2026-12-12);
# generated: FILE SHA256 ("-" = not pinned yet; QUINCE_BUNDLE_PARTIAL=1 pins it at first make);
# subproject: NAME URL REV (QEMU's .wrap files must say the same).
read -r -d '' PINS <<'PINS' || true
archives qemu-reims-vgpu-4571bc5fecb039e8cfd6837e077810fbe074e11b.tar.gz https://github.com/steelbrain/qemu-reims-vgpu/archive/4571bc5fecb039e8cfd6837e077810fbe074e11b.tar.gz a67da8a4415bfca2e321e10f1effce0d279af15b00783530e3183733cf82d2a8 QEMU 11.1.90 source, the reims-vgpu 3731afd submodule vendor/qemu. Base of the qemu-*.patch files.
archives reims-vgpu-3731afd9b13416a24f74ec27a90b3913aef2dcc0.tar.gz https://github.com/steelbrain/reims-vgpu/archive/3731afd9b13416a24f74ec27a90b3913aef2dcc0.tar.gz 20c329fd53854e12f4cab2c1cf21940a8c385fdf78e500dbd209cf1b0b8b5bad reims-vgpu (linked into QEMU) and reims-ctl. Base of the reims-*.patch files.
archives metal2vulkan-0b0ac58eb0f69ed3b37007fbdf3b135a46f90699.tar.gz https://github.com/steelbrain/metal2vulkan/archive/0b0ac58eb0f69ed3b37007fbdf3b135a46f90699.tar.gz 47ae4b2b6940304669550a47643743ff87a781f44cf91e0f13157ef575aaf3aa metal2vulkan (linked into QEMU through reims-vgpu). Base of metal2vulkan-vk-incomplete.patch, then metal2vulkan-pascal.patch.
archives reims-util-7867384c0ab703b4c6aae36cbbb1a35fcffc8321.tar.gz https://github.com/steelbrain/reims-util/archive/7867384c0ab703b4c6aae36cbbb1a35fcffc8321.tar.gz 1bd1b06708d76ef1d2b125fc8f7fe0a55acd4d11e54126427e5f778d3f15ce91 reims-util, the revision reims-ctl 3731afd installs. Unpatched.
archives seabios-b52ca86e094d19b58e2304417787e96b940e39c6.tar.gz https://github.com/qemu/seabios/archive/b52ca86e094d19b58e2304417787e96b940e39c6.tar.gz 8b7082d885be6f5e11fc6570c0913165649ddbec8aa9af254ab081735edca8e5 QEMU roms/seabios (SeaBIOS 1.17.0): bios*.bin, vgabios*.bin. Unpatched.
archives ipxe-4bd064de239dab2426b31c9789a1f4d78087dc63.tar.gz https://github.com/qemu/ipxe/archive/4bd064de239dab2426b31c9789a1f4d78087dc63.tar.gz 4850691d6f196eaf4d6210f2de01383251b3ea1b928141da9ce28c0b06a90938 QEMU roms/ipxe: pxe-*.rom, efi-*.rom. Unpatched.
archives qboot-8ca302e86d685fa05b16e2b208888243da319941.tar.gz https://github.com/qemu/qboot/archive/8ca302e86d685fa05b16e2b208888243da319941.tar.gz 4366905a722f49e24b0194d1bb0089ffeddb338023262ba50f2fab4f7f419681 QEMU roms/qboot: qboot.rom. Unpatched.
archives edk2-2970e5699ba6267f3384ffab20f96647578aebc8.tar.gz https://github.com/qemu/edk2/archive/2970e5699ba6267f3384ffab20f96647578aebc8.tar.gz d4956bf7c7dc65aec6c81e0e2346f8c49d196ba1ba1df62b79375467774c85ce QEMU roms/edk2 (edk2-stable202608): edk2-x86_64-code.fd, edk2-x86_64-secure-code.fd. Unpatched.
archives openssl-8cf17aaeb4599f8af87fefd810b5b5fee90fe69e.tar.gz https://github.com/openssl/openssl/archive/8cf17aaeb4599f8af87fefd810b5b5fee90fe69e.tar.gz 03154360ff8808ac38da7530cd69d211e105683e077e9835e48161493c3d0050 edk2's submodule CryptoPkg/Library/OpensslLib/openssl (OpenSSL 3.5.7), linked into OVMF. Unpatched.
type2-runtime type2-runtime-fedfad51acc2860b2916a1eef32ba4a500ff31ef.tar.gz https://github.com/AppImage/type2-runtime/archive/fedfad51acc2860b2916a1eef32ba4a500ff31ef.tar.gz e27ea3c837e9c660e1a9a2993b673ae93bbb53077330efba8654031e302d4e8e AppImage runtime source (the "continuous" runtime-x86_64 of 2026-10-19, sha256 617aa773...): MIT, plus its libfuse patch.
type2-runtime fuse-3.15.0.tar.xz https://github.com/libfuse/libfuse/releases/download/fuse-3.15.0/fuse-3.15.0.tar.xz 70589cfd5e1cff7ccd6ac91c86c01be340b227285c5e200baa284e401eea2ca0 libfuse 3.15.0 (LGPL-2.1), linked statically into the runtime; type2-runtime's patches/libfuse/mount.c.diff applies.
type2-runtime squashfuse-0.5.2.tar.gz https://github.com/vasi/squashfuse/archive/0.5.2.tar.gz db0238c5981dabbd80ee09ae15387f390091668ca060a7bc38047912491443d3 squashfuse 0.5.2 (BSD-2-Clause), linked statically into the runtime.
subproject dtc https://gitlab.com/qemu-project/dtc.git b6910bec11614980a21e46fbccc35934b671bd81
subproject keycodemapdb https://gitlab.com/qemu-project/keycodemapdb.git f5772a62ec52591ff6870b7e8ef32482371f22c6
subproject berkeley-softfloat-3 https://gitlab.com/qemu-project/berkeley-softfloat-3.git b64af41c3276f97f0e181920400ee056b9c88037
subproject berkeley-testfloat-3 https://gitlab.com/qemu-project/berkeley-testfloat-3.git e7af9751d9f9fd3b47911f51a5cfd08af256a9ab
generated qemu-subprojects.tar.xz c6892c00c07c6b4add266e7e49aa806e26927d6833c7b1f9b770111e747b4b0c
generated cargo-vendor.tar.xz 5fa159806ad7cbc83ed8440b2484e95eb569a812f30135afc034afdbc7af829e
PINS
[[ -z ${QUINCE_BUNDLE_TEST_PINS:-} ]] || { PINS=$(<"$QUINCE_BUNDLE_TEST_PINS"); echo "make-source-bundle: TEST PIN TABLE $QUINCE_BUNDLE_TEST_PINS" >&2; }

version= cache=$root/cache/gpl-sources out=$root/dist libs=
while (( $# )); do
  case $1 in
    --print-pins) printf '%s\n' "$PINS"; exit 0 ;;
    --cache) cache=${2:?--cache DIR}; shift 2 ;;
    --out) out=${2:?--out DIR}; shift 2 ;;
    --libs) libs=${2:?--libs DIR}; shift 2 ;;
    -*) die "unknown option $1" ;;
    *) [[ -z $version ]] || die "one version only"; version=$1; shift ;;
  esac
done
[[ $version =~ ^[0-9A-Za-z][0-9A-Za-z._-]*$ ]] || die "usage: make-source-bundle.sh <version> [--cache DIR] [--out DIR] [--libs DIR]"
# shellcheck disable=SC1091
source "$root/scripts/reims-pins.env"
[[ ${SOURCE_DATE_EPOCH:-} =~ ^[0-9]+$ ]] || die "SOURCE_DATE_EPOCH missing in scripts/reims-pins.env"
export SOURCE_DATE_EPOCH
offline=${QUINCE_BUNDLE_OFFLINE:-} partial=${QUINCE_BUNDLE_PARTIAL:-}
mkdir -p "$cache/ubuntu-sources" "$out"
tmp=$(mktemp -d "${TMPDIR:-$root/build}/gpl-bundle.XXXXXX" 2>/dev/null) || die "cannot make a temp dir (set TMPDIR)"
trap 'rm -rf "$tmp"' EXIT

# The four repository pins must be the ones the build uses.
for v in REIMS_REV QEMU_REV M2V_REV UTIL_REV; do
  grep -q "^archives .*-${!v}\.tar\.gz " <<<"$PINS" || die "no archive pin for $v ${!v} (scripts/reims-pins.env)"
done

sha() { sha256sum "$1" | cut -d' ' -f1; }
# check FILE WANT: the pinned hash, or die
check() {
  local got; got=$(sha "$1")
  [[ $got == "$2" ]] || die "SHA-256 mismatch for ${1##*/}: expected $2, got $got. Delete the file to download it again; if it still differs the server changed it and the pin must be re-verified."
}
# fetch URL FILE: into the cache unless it is there
fetch() {
  [[ -f $2 ]] && return 0
  [[ -z $offline ]] || die "offline (QUINCE_BUNDLE_OFFLINE=1): ${2##*/} is not in the cache $cache"
  say "downloading $1"
  curl --fail --silent --show-error --location --proto '=https' --retry 3 --max-time 1800 -o "$2.part" "${1/#http:/https:}"
  mv "$2.part" "$2"
}
# dtar DIR OUT NAME...: a deterministic .tar.xz of the names under DIR
dtar() {
  tar --sort=name --mtime="@$SOURCE_DATE_EPOCH" --owner=0 --group=0 --numeric-owner --format=gnu --mode='u+rw,go+r,go-w' \
    -C "$1" -cf - "${@:3}" | xz -T1 >"$2"
}

# --- pinned archives
while read -r kind a b c _; do
  case $kind in archives|type2-runtime) ;; *) continue ;; esac
  [[ $c == - ]] && { [[ -n $partial ]] || die "$a has no pin (QUINCE_BUNDLE_PARTIAL=1 for the first make)"; }
  fetch "$b" "$cache/$a"
  [[ $c == - ]] && echo "make-source-bundle: UNPINNED $a sha256 $(sha "$cache/$a")" >&2 || check "$cache/$a" "$c"
done <<<"$PINS"

# gen_pin FILE: the pinned hash of a generated file ("-" if none)
gen_pin() { awk -v f="$1" '$1=="generated" && $2==f {print $3}' <<<"$PINS"; }
# settle FILE: check the cached generated file against its pin, or say what to pin
settle() {
  local want; want=$(gen_pin "$1")
  [[ -n $want ]] || die "$1 has no row in the pin table"
  if [[ $want == - ]]; then
    [[ -n $partial ]] || die "$1 is not pinned (QUINCE_BUNDLE_PARTIAL=1 for the first make)"
    echo "make-source-bundle: UNPINNED $1 sha256 $(sha "$cache/$1"): add it to the pin table" >&2
  else check "$cache/$1" "$want"; fi
}
reims_archive() { echo "$cache/${1}-$2.tar.gz"; }
unpack() { mkdir -p "$2"; tar -xzf "$1" -C "$2" --strip-components=1; }

# --- QEMU's meson subprojects, at the .wrap revisions
if [[ ! -f $cache/qemu-subprojects.tar.xz ]]; then
  [[ -z $offline ]] || die "offline: qemu-subprojects.tar.xz is not in the cache"
  say "QEMU subprojects"
  w=$tmp/sp; mkdir -p "$w/subprojects"
  q=$(reims_archive qemu-reims-vgpu "$QEMU_REV")
  tar -xzf "$q" -C "$tmp" --strip-components=1 --wildcards '*/subprojects/*.wrap'
  while read -r kind name url rev; do
    [[ $kind == subproject ]] || continue
    grep -qx "url = $url" "$tmp/subprojects/$name.wrap" && grep -qx "revision = $rev" "$tmp/subprojects/$name.wrap" ||
      die "QEMU's $name.wrap does not name $url at $rev"
    d=$w/subprojects/$name; git init --quiet "$d"
    git -C "$d" fetch --quiet --depth 1 --no-tags "$url" "$rev"
    git -C "$d" checkout --quiet --detach "$rev"
    [[ $(git -C "$d" rev-parse HEAD) == "$rev" ]] || die "$name is not at $rev"
    rm -rf "$d/.git"
  done <<<"$PINS"
  dtar "$w" "$cache/qemu-subprojects.tar.xz.new" subprojects
  mv "$cache/qemu-subprojects.tar.xz.new" "$cache/qemu-subprojects.tar.xz"
fi
settle qemu-subprojects.tar.xz

# --- Rust crates: cargo vendor of what the build compiles (patched like build-qemu-reims.sh)
if [[ ! -f $cache/cargo-vendor.tar.xz ]]; then
  [[ -z $offline ]] || die "offline: cargo-vendor.tar.xz is not in the cache"
  command -v cargo >/dev/null || die "cargo is needed to make cargo-vendor.tar.xz (CARGO_HOME, PATH)"
  say "cargo vendor"
  w=$tmp/cv; mkdir -p "$w/lf"
  unpack "$(reims_archive reims-vgpu "$REIMS_REV")" "$w/reims-vgpu"
  unpack "$(reims_archive metal2vulkan "$M2V_REV")" "$w/metal2vulkan-wsm"
  unpack "$(reims_archive reims-util "$UTIL_REV")" "$w/reims-util"
  # the same lists the build uses: metal2vulkan-*, then reims-vgpu-* and reims-ctl-*
  while IFS= read -r line; do
    [[ $line =~ ^\ *([a-z0-9-]+\.patch)\ [0-9a-f]{64}$ ]] || continue
    n=${BASH_REMATCH[1]}
    case $n in metal2vulkan-*) d=metal2vulkan-wsm ;; reims-vgpu-*|reims-ctl-*) d=reims-vgpu ;; *) continue ;; esac
    sed 's/\r$//' "$root/packaging/patches/$n" >"$w/lf/$n"
    patch -s -p1 -d "$w/$d" <"$w/lf/$n" || die "$n does not apply to $d"
  done <"$root/packaging/patches/QEMU-SOURCES.txt"
  export RUSTUP_TOOLCHAIN=$RUST_TOOLCHAIN
  (cd "$w/reims-vgpu" && cargo vendor --locked --manifest-path Cargo.toml \
     -s crates/reims-ctl/Cargo.toml -s "$w/reims-util/Cargo.toml" "$w/out/vendor" >"$w/cargo-config.toml") || die "cargo vendor failed"
  mkdir "$w/pack"; mv "$w/out/vendor" "$w/pack/vendor"
  printf '%s\n' '# Use with CARGO_HOME config or .cargo/config.toml next to the sources: builds offline from ./vendor.' \
    '[source.crates-io]' 'replace-with = "vendored-sources"' '[source.vendored-sources]' 'directory = "vendor"' >"$w/pack/cargo-config.toml"
  dtar "$w/pack" "$cache/cargo-vendor.tar.xz.new" cargo-config.toml vendor
  mv "$cache/cargo-vendor.tar.xz.new" "$cache/cargo-vendor.tar.xz"
fi
settle cargo-vendor.tar.xz

# --- Ubuntu sources from the lock
lock=${QUINCE_UBUNTU_LOCK:-$root/packaging/ubuntu-sources.lock}
[[ -s $lock ]] || die "$lock is missing or empty"
declare -A seen=() lk_so=()
srcs=()
while read -r so bin src ver url dsha extra || [[ -n ${so:-} ]]; do
  [[ -n ${so:-} && $so != \#* ]] || continue
  [[ -z ${extra:-} && $dsha =~ ^[0-9a-f]{64}$ && $url == http*.dsc ]] || die "malformed lock line for ${so:-?}"
  lk_so[$so]=1
  [[ -z ${seen[$url]:-} ]] || continue
  seen[$url]=1; srcs+=("$url $dsha")
done <"$lock"
(( ${#lk_so[@]} )) || die "$lock has no entries"
if [[ -n $libs ]]; then
  [[ -d $libs ]] || die "--libs $libs is not a directory"
  n=0
  while IFS= read -r -d '' f; do
    f=${f##*/}; n=$((n + 1)); ok=
    for so in "${!lk_so[@]}"; do [[ $f == "$so" || $f == "$so".* ]] && { ok=1; break; }; done
    [[ -n $ok ]] || die "no ubuntu-sources.lock entry for the bundled library $f"
  done < <(find "$libs" \( -type f -o -type l \) -name '*.so*' -print0)
  (( n )) || die "no libraries under $libs"
else
  echo "make-source-bundle: no --libs: the lock is not checked against the staged libraries" >&2
fi
ubuntu_files=()
for e in "${srcs[@]}"; do
  read -r url dsha <<<"$e"
  dsc=${url##*/}; dir=${url%/*}
  dsc=$(printf "%b" "${dsc//%/\\x}")   # apt prints %2b for +; the bundle names (and verify-release) use the plain name
  fetch "$dir/$dsc" "$cache/ubuntu-sources/$dsc"; check "$cache/ubuntu-sources/$dsc" "$dsha"
  ubuntu_files+=("$dsc")
  inblk=
  while IFS= read -r line || [[ -n $line ]]; do
    if [[ $line == Checksums-Sha256:* ]]; then inblk=1; continue; fi
    [[ -n $inblk ]] || continue
    [[ $line == " "* ]] || { inblk=; continue; }
    read -r hh _ fn <<<"$line"
    [[ $hh =~ ^[0-9a-f]{64}$ && $fn =~ ^[A-Za-z0-9+._~-]+$ ]] || die "$dsc: malformed Checksums-Sha256 entry"
    fetch "$dir/$fn" "$cache/ubuntu-sources/$fn"; check "$cache/ubuntu-sources/$fn" "$hh"
    ubuntu_files+=("$fn")
  done <"$cache/ubuntu-sources/$dsc"
done

# --- stage
name=Quince-$version-gpl-sources
st=$tmp/stage; mkdir -p "$st/archives" "$st/type2-runtime" "$st/ubuntu-sources" "$st/patches" "$st/build/scripts" "$st/build/packaging/patches"
while read -r kind a _; do
  case $kind in archives) cp "$cache/$a" "$st/archives/" ;; type2-runtime) cp "$cache/$a" "$st/type2-runtime/" ;; esac
done <<<"$PINS"
cp "$cache/qemu-subprojects.tar.xz" "$cache/cargo-vendor.tar.xz" "$st/"
for f in "${ubuntu_files[@]}"; do cp "$cache/ubuntu-sources/$f" "$st/ubuntu-sources/"; done
# exactly the manifest's patches, each at its manifest hash
while read -r n s; do
  [[ $n =~ ^[a-z0-9-]+\.patch$ ]] || die "manifest patch name $n"
  [[ $(sha "$root/packaging/patches/$n") == "$s" ]] || die "SHA-256 mismatch for patch $n: the manifest says $s"
  cp "$root/packaging/patches/$n" "$st/patches/"
done < <(jq -r '.patches[] | "\(.name) \(.sha256)"' "$root/packaging/qemu-manifest.json")
[[ -n $(ls "$st/patches") ]] || die "the manifest lists no patches"
cp "$root"/scripts/{build-qemu-reims.sh,reims-pins.env,cmake-sdl-wrapper.sh,build-deps-apt.txt} "$st/build/scripts/"
cp "$root/packaging/patches/QEMU-SOURCES.txt" "$st/build/packaging/patches/"
if [[ -f $root/packaging/build-appimage.sh ]]; then cp "$root/packaging/build-appimage.sh" "$st/build/packaging/"
else [[ -n $partial ]] || die "packaging/build-appimage.sh is missing (A1); QUINCE_BUNDLE_PARTIAL=1 to go on"; fi

{ cat "$root/packaging/source-map.txt"
  echo; echo "# Bundled Ubuntu libraries (from packaging/ubuntu-sources.lock): <file>  ubuntu-sources/<source package>.dsc"
  while read -r so bin src ver url _ || [[ -n ${so:-} ]]; do
    [[ -n ${so:-} && $so != \#* ]] || continue
    echo "usr/lib/quince/runtime/lib/$so  ubuntu-sources/${url##*/}"
  done <"$lock"; } >"$st/source-map.txt"

cat >"$st/type2-runtime/REBUILD.txt" <<'R'
Rebuilding the AppImage runtime and relinking libfuse (libfuse is LGPL-2.1 and linked statically into the runtime).
The runtime in the AppImage is type2-runtime at the commit in the archive name, built with libfuse 3.15.0
(patched by patches/libfuse/mount.c.diff of the type2-runtime archive) and squashfuse 0.5.2, all in this folder.
1. Unpack type2-runtime-<commit>.tar.gz. Its scripts/docker/build-with-docker.sh builds in Alpine Linux (musl);
   scripts/common/install-dependencies.sh shows the steps: unpack fuse-3.15.0.tar.xz, apply patches/libfuse/mount.c.diff,
   meson setup --prefix=/usr, meson configure --default-library static, ninja install; then build squashfuse 0.5.2
   (autogen.sh, ./configure LDFLAGS=-static, make install).
2. scripts/build-runtime.sh then links src/runtime/runtime.c with those static libraries into runtime-x86_64.
To relink with another libfuse, replace the libfuse archive in step 1 and run step 2. Alpine's musl, zlib and zstd
packages (MIT, zlib, BSD-3-Clause/GPL-2.0 dual) are the other parts of the runtime.
R

{
  echo "Quince $version - corresponding source for the GPL/LGPL components of the Quince AppImage"
  echo
  echo "archives/ and type2-runtime/ hold GitHub (and libfuse release) archives of these revisions. Each is pinned by SHA-256 in packaging/make-source-bundle.sh."
  echo
  while read -r kind a b c d; do
    case $kind in archives|type2-runtime) printf '%s/%s\n  %s\n  SHA-256 %s\n  %s\n' "$kind" "$a" "$b" "$(sha "$cache/$a")" "$d" ;; esac
  done <<<"$PINS"
  cat <<'T'

GitHub archives do not include git submodules, so the QEMU roms/ submodules the packaged firmware comes from
(seabios, ipxe, qboot, edk2) and edk2's openssl submodule are archived on their own, at the revisions QEMU 4571bc5
and edk2 2970e56 record.

qemu-subprojects.tar.xz holds the meson subprojects QEMU's configure fetches, at the revisions of QEMU's .wrap files:
T
  while read -r kind a b c; do [[ $kind == subproject ]] && printf '  %s %s %s\n' "$a" "$b" "$c"; done <<<"$PINS"
  printf '  SHA-256 of qemu-subprojects.tar.xz %s\n' "$(sha "$cache/qemu-subprojects.tar.xz")"
  cat <<T

cargo-vendor.tar.xz holds the Rust crates (cargo vendor --locked) of reims-vgpu's workspace, reims-ctl, metal2vulkan
(through the [patch] of reims-vgpu-use-patched-metal2vulkan.patch) and reims-util. Toolchain $RUST_TOOLCHAIN.
  SHA-256 of cargo-vendor.tar.xz $(sha "$cache/cargo-vendor.tar.xz")

ubuntu-sources/ holds the Ubuntu source packages (.dsc, orig and debian tarballs) of every library in the AppImage's
usr/lib/quince/runtime/lib, as listed in packaging/ubuntu-sources.lock (the lock's hash is of the .dsc; the .dsc lists the rest):
T
  for f in "${ubuntu_files[@]}"; do [[ $f == *.dsc ]] && echo "  $f"; done
  cat <<'T'

patches/ holds every patch applied to the archives above, exactly the list in packaging/qemu-manifest.json.
build/packaging/patches/QEMU-SOURCES.txt gives the order and the target of each.

type2-runtime/ holds the AppImage runtime source and the libfuse and squashfuse it links; REBUILD.txt gives the steps.

source-map.txt maps every file under usr/lib/quince/ in the AppImage to its source above.

Build: the QEMU tree (qemu-system-x86_64, qemu-img, reims-vgpu-compile, reims-ctl, reims-util) is built from these
archives and patches by build/scripts/build-qemu-reims.sh (pins in build/scripts/reims-pins.env; apt packages in
build/scripts/build-deps-apt.txt) on a GitHub runner, .github/workflows/qemu-build.yml; packaging/qemu-manifest.json
pins the result. build/packaging/build-appimage.sh packs it.
T
  [[ -z $partial ]] || echo "PARTIAL BUNDLE: made with QUINCE_BUNDLE_PARTIAL=1, not a release."
} >"$st/SOURCES.txt"

find "$st" -type d -exec chmod 755 {} +
find "$st" -type f -exec chmod 644 {} +
find "$st/build" -name '*.sh' -exec chmod 755 {} +
(cd "$st" && find . -type f ! -name SHA256SUMS -printf '%P\n' | LC_ALL=C sort | xargs -d '\n' sha256sum >SHA256SUMS)

tops=(); while IFS= read -r f; do tops+=("$f"); done < <(cd "$st" && ls -A | LC_ALL=C sort)
dtar "$st" "$tmp/$name.tar.xz" "${tops[@]}"
mv "$tmp/$name.tar.xz" "$out/$name.tar.xz"
say "$out/$name.tar.xz ($(du -h "$out/$name.tar.xz" | cut -f1), sha256 $(sha "$out/$name.tar.xz"))"
