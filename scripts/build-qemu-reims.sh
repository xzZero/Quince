#!/usr/bin/env bash
# Reproducible Linux KVM build of reims QEMU, reims-ctl and reims-util from the pins in
# scripts/reims-pins.env, with exactly the patches in packaging/patches/QEMU-SOURCES.txt.
#   scripts/build-qemu-reims.sh [--jobs N] [--check-sources] [--sources-only]
#   --sources-only: fetch and patch only the Rust trees (reims-vgpu, metal2vulkan, reims-util) into WORK and stop: release.yml
#   reads their Cargo manifests for the GPL bundle and the lock while it uses the pinned QEMU build instead of rebuilding it.
# Inputs (environment): RUSTUP_HOME and CARGO_HOME (under ~/Working_2, anywhere with CI=true),
#   WORK (default build/qemu-reims-src; emptied at the start), OUT (default build/qemu-reims),
#   REIMS_SRC / M2V_SRC / UTIL_SRC / QEMU_SRC: local clones to fetch from instead of GitHub
#   (QEMU_SRC defaults to $REIMS_SRC/vendor/qemu), QUINCE_BUILD_DRY=1 to print the plan only.
# Output: $OUT/{bin/{qemu-system-x86_64,qemu-img,reims-vgpu-compile,reims-ctl,reims-util},share/qemu}
#   and $OUT/SHA256SUMS. Installs nothing, uses no sudo; with REIMS_SRC set (and CARGO_HOME holding the
#   crates) it needs no network but QEMU's own subprojects, which it copies from QEMU_SRC.
# WORK must be the same path for builds whose outputs are compared: Cargo hashes the absolute path of
#   path dependencies outside the workspace (metal2vulkan-wsm, reims-restore), so another WORK gives
#   different qemu-system-x86_64, reims-ctl and reims-vgpu-compile. With CI=true, WORK is CI_WORK of
#   scripts/reims-pins.env (the default there) and the build refuses any other.
# Features are pinned: QEMU is configured --without-default-features plus the explicit list below, and
#   reims-ctl is built without its arm64 Ambrosia module (clang is hidden from its build.rs), so the
#   output does not depend on what else the host has installed.
# Rerun: OUT must be empty, absent or made by this script (marker .build-qemu-reims-out); an older output
#   dir without the marker is refused until the owner removes it.
# Prints the LEDGER.tsv line for the caller to append.
set -euo pipefail

die() { echo "build-qemu-reims: $*" >&2; exit 1; }
say() { echo "==> $*"; }

REPO="$(cd "$(dirname "$0")/.." && pwd)"
PATCHES="$REPO/packaging/patches"
WORK_GIVEN="${WORK+1}"
WORK="${WORK:-$REPO/build/qemu-reims-src}"
OUT="${OUT:-$REPO/build/qemu-reims}"
JOBS="$(nproc)"
CHECK_ONLY= SOURCES_ONLY=
while (( $# )); do
  case $1 in
    --jobs) JOBS=${2:?--jobs N}; shift 2 ;;
    --check-sources) CHECK_ONLY=1; shift ;;
    --sources-only) SOURCES_ONLY=1; shift ;;
    *) die "usage: build-qemu-reims.sh [--jobs N] [--check-sources] [--sources-only]" ;;
  esac
done
[[ $JOBS =~ ^[1-9][0-9]*$ ]] || die "--jobs needs a positive number"

# The patch lists come from QEMU-SOURCES.txt alone ("NAME.patch SHA-256" lines, in apply order):
# metal2vulkan-* go to metal2vulkan, reims-vgpu-* to reims-vgpu, the rest to QEMU.
ALL_PATCHES=() QEMU_PATCHES=() M2V_PATCHES=() REIMS_PATCHES=()
# Every unindented line starting with a *.patch token is an entry and must be exactly
# "name.patch <64 lowercase hex>": a bad line dies instead of being skipped.
while IFS= read -r line; do
  [[ $line =~ ^([a-z0-9-]+\.patch)\ ([0-9a-f]{64})$ ]] || die "QEMU-SOURCES.txt: malformed patch line: $line"
  name=${BASH_REMATCH[1]} sum=${BASH_REMATCH[2]}
  [[ -f $PATCHES/$name ]] || die "$name is listed in QEMU-SOURCES.txt but missing"
  [[ $(sha256sum "$PATCHES/$name" | cut -d' ' -f1) == "$sum" ]] || die "$name does not match its SHA-256 in QEMU-SOURCES.txt"
  ALL_PATCHES+=("$name")
  case $name in
    metal2vulkan-*) M2V_PATCHES+=("$name") ;;
    reims-vgpu-*) REIMS_PATCHES+=("$name") ;;
    *) QEMU_PATCHES+=("$name") ;;
  esac
done < <(grep -iE '^[^ ]*\.patch' "$PATCHES/QEMU-SOURCES.txt" || true)
(( ${#QEMU_PATCHES[@]} && ${#M2V_PATCHES[@]} && ${#REIMS_PATCHES[@]} )) || die "QEMU-SOURCES.txt lists no patches for one of QEMU, metal2vulkan, reims-vgpu"
# reims-ctl's patch is listed indented (QEMU-SOURCES.txt, "reims-ctl (built from ...)"): it goes to the reims-vgpu tree after the others.
CTL_PATCHES=()
while IFS= read -r line; do
  [[ $line =~ ^\ +(reims-ctl-[a-z0-9-]+\.patch)\ ([0-9a-f]{64})$ ]] || continue
  name=${BASH_REMATCH[1]}
  [[ $(sha256sum "$PATCHES/$name" | cut -d' ' -f1) == "${BASH_REMATCH[2]}" ]] || die "$name does not match its SHA-256 in QEMU-SOURCES.txt"
  CTL_PATCHES+=("$name") ALL_PATCHES+=("$name")
done <"$PATCHES/QEMU-SOURCES.txt"

if [[ -n $CHECK_ONLY ]]; then
  say "QEMU-SOURCES.txt ok: ${#QEMU_PATCHES[@]} qemu, ${#M2V_PATCHES[@]} metal2vulkan, ${#REIMS_PATCHES[@]} reims-vgpu, ${#CTL_PATCHES[@]} reims-ctl"
  exit 0
fi

REIMS_URL=https://github.com/steelbrain/reims-vgpu
M2V_URL=https://github.com/steelbrain/metal2vulkan
UTIL_URL=https://github.com/steelbrain/reims-util
source "$REPO/scripts/reims-pins.env"
for v in REIMS_REV QEMU_REV M2V_REV UTIL_REV; do
  [[ ${!v:-} =~ ^[0-9a-f]{40}$ ]] || die "$v in scripts/reims-pins.env is not a commit"
done
[[ ${RUST_TOOLCHAIN:-} =~ ^(nightly-[0-9]{4}-[0-9]{2}-[0-9]{2}|[0-9]+\.[0-9]+\.[0-9]+)$ ]] || die "RUST_TOOLCHAIN in scripts/reims-pins.env is not a toolchain name"
[[ ${SOURCE_DATE_EPOCH:-} =~ ^[0-9]+$ ]] || die "SOURCE_DATE_EPOCH in scripts/reims-pins.env is not a number"
export SOURCE_DATE_EPOCH
# On CI the work path is part of the build (see the header): it is CI_WORK and nothing else.
if [[ -n ${CI:-} ]]; then
  [[ -n ${CI_WORK:-} ]] || die "CI_WORK in scripts/reims-pins.env is empty"
  [[ -n $WORK_GIVEN ]] || WORK=$CI_WORK
  [[ $WORK == "$CI_WORK" ]] || die "with CI=true WORK must be $CI_WORK (Cargo hashes it into the binaries), not $WORK"
fi

# The environment of every build step: paths inside WORK and CARGO_HOME do not reach the binaries.
CARGO_HOME_V=${CARGO_HOME:-"<CARGO_HOME>"}
CMAKE="$REPO/scripts/cmake-sdl-wrapper.sh"
RUSTFLAGS="--remap-path-prefix=$WORK=/quince-src --remap-path-prefix=$CARGO_HOME_V=/cargo"
# Deterministic codegen: the crate's .cargo/config.toml sets rustflags -Zthreads=0 (parallel front end, as many threads as cores) for the
# release profile, which gave different code in ~30 functions from two runs of one commit (P8 B3). One front-end thread and one codegen
# unit, through the profile's own environment overrides, so RUSTFLAGS (the path maps) and the crate's other settings stay as they are.
PROFILE_ENV="CARGO_PROFILE_RELEASE_RUSTFLAGS=-Zthreads=1 CARGO_PROFILE_RELEASE_CODEGEN_UNITS=1"
# QEMU's features: exactly what Quince runs (q35 + KVM, usb-host passthrough, user networking, VNC and
# qemu-img), nothing the host happens to have. reims-vgpu's own Makefile adds the target list and
# --enable-reims-vgpu. vvfat (setup's payload stick) and PulseAudio (-audiodev pa; PipeWire hosts run
# pipewire-pulse); no GUI toolkit.
QEMU_FEATURES="--without-default-features --enable-kvm --enable-tcg --enable-slirp --enable-libusb --enable-vnc --enable-vvfat --enable-pa --enable-pixman --enable-tools --disable-guest-agent"
QEMU_CONFIGURE="$QEMU_FEATURES --extra-cflags=-ffile-prefix-map=$WORK=/quince-src --extra-ldflags=-Wl,-rpath,\$ORIGIN/../lib"
# The same value as make takes it: its $ is doubled and the word quoted for the recipe's shell.
QEMU_CONFIGURE_MAKE=${QEMU_CONFIGURE//'$ORIGIN'/"'\$\$ORIGIN'"}

if [[ ${QUINCE_BUILD_DRY:-} == 1 ]]; then
  say "dry run: nothing is fetched, built or written"
  for p in "${ALL_PATCHES[@]}"; do echo "patch $p"; done
  echo "SOURCE_DATE_EPOCH=$SOURCE_DATE_EPOCH"
  echo "CMAKE=$CMAKE"
  echo "RUSTFLAGS=$RUSTFLAGS"
  echo "$PROFILE_ENV"
  echo "QEMU_CONFIGURE=$QEMU_CONFIGURE"
  echo "make QEMU_CONFIGURE=$QEMU_CONFIGURE_MAKE"
  echo "reims-ctl: no clang (no arm64 Ambrosia module)"
  echo "WORK=$WORK OUT=$OUT RUST_TOOLCHAIN=$RUST_TOOLCHAIN jobs=$JOBS"
  exit 0
fi

HOME_W="$(cd ~ && pwd)/Working_2"
for v in RUSTUP_HOME CARGO_HOME; do
  [[ -n ${!v:-} ]] || die "set $v (under $HOME_W)"
  [[ -n ${CI:-} || ${!v} == "$HOME_W"/* ]] || die "$v must be under $HOME_W (or set CI=true)"
done
[[ -n ${CI:-} ]] || for d in "$WORK" "$OUT"; do [[ $d == "$HOME_W"/* ]] || die "$d must be under $HOME_W"; done
# Offline unless on CI: a local build must not fetch crates.
[[ -n ${CI:-} ]] || export CARGO_NET_OFFLINE=true

PATH="$CARGO_HOME/bin:$PATH"
for tool in git cargo rustc cc c++ ninja meson make pkg-config sha256sum strip cmake; do
  command -v "$tool" >/dev/null || die "missing $tool (this script installs nothing)"
done
# The features above need their -dev packages: fail now, not after the Rust build.
for lib in libusb-1.0 libpulse slirp pixman-1 glib-2.0; do
  pkg-config --exists $lib || die "missing $lib development files (scripts/build-deps-apt.txt)"
done
# OUT is replaced at the end: only an empty folder, a folder this script made, or nothing, and never the repo.
[[ -z $(ls -A "$OUT" 2>/dev/null) || -f $OUT/.build-qemu-reims-out ]] || die "$OUT exists and is not a build-qemu-reims output dir"
case $REPO/ in "$OUT"/*) die "OUT $OUT contains the repository" ;; esac
export RUSTUP_TOOLCHAIN="$RUST_TOOLCHAIN" CARGO_BUILD_JOBS="$JOBS" CMAKE RUSTFLAGS

# WORK starts empty: a reproducible build is a clean build.
if [[ -e $WORK ]]; then
  [[ -f $WORK/.build-qemu-reims || -z $(ls -A "$WORK") ]] || die "$WORK exists and is not a build-qemu-reims work dir"
  rm -rf "$WORK"
fi
mkdir -p "$WORK"
touch "$WORK/.build-qemu-reims"
start=$(date +%s)

# checkout DIR URL REV: a repository at REV, fetched by id from URL (a URL or a local path; objects are copied).
checkout() {
  git init --quiet "$1"
  git -C "$1" -c core.autocrlf=false fetch --quiet --no-tags "$2" "$3"
  git -C "$1" -c core.autocrlf=false checkout --quiet --detach "$3"
  git -C "$1" config core.autocrlf false
  [[ $(git -C "$1" rev-parse HEAD) == "$3" ]] || die "$1 is not at $3"
}

# apply DIR PATCH...: each patch in order. packaging/patches holds the patches byte for byte
# (`-text`), some with CRLF lines, while the sources are LF: each is applied as an LF copy.
apply() {
  local dir=$1 p
  shift
  mkdir -p "$WORK/patches-lf"
  for p in "$@"; do
    sed 's/\r$//' "$PATCHES/$p" >"$WORK/patches-lf/$p"
    say "applying $p to ${dir##*/}"
    git -C "$dir" apply --whitespace=nowarn "$WORK/patches-lf/$p"
  done
}

REIMS="$WORK/reims-vgpu"
M2V="$WORK/metal2vulkan-wsm" # the path the reims-vgpu Cargo [patch] names
say "fetching the pinned trees"
checkout "$REIMS" "${REIMS_SRC:-$REIMS_URL}" "$REIMS_REV"
checkout "$M2V" "${M2V_SRC:-$M2V_URL}" "$M2V_REV"
apply "$M2V" "${M2V_PATCHES[@]}"
apply "$REIMS" "${REIMS_PATCHES[@]}" "${CTL_PATCHES[@]}"
[[ $(sed -n 's/^channel *= *"\(.*\)"/\1/p' "$REIMS/rust-toolchain.toml") == "$RUST_TOOLCHAIN" ]] ||
  die "RUST_TOOLCHAIN differs from the channel in reims-vgpu's rust-toolchain.toml"
ctl_util_rev=$(sed -n 's/^pub const REV: &str = "\([0-9a-f]*\)";.*/\1/p' "$REIMS/crates/reims-ctl/src/reims_util.rs")
[[ $ctl_util_rev == "$UTIL_REV" ]] || die "UTIL_REV $UTIL_REV differs from reims-ctl's reims_util::REV $ctl_util_rev"

if [[ -n $SOURCES_ONLY ]]; then
  checkout "$WORK/reims-util" "${UTIL_SRC:-$UTIL_URL}" "$UTIL_REV"
  say "sources only: $WORK"
  exit 0
fi

# vendor/qemu: a clone of QEMU_SRC at QEMU_REV, or the submodule.
QEMU="$REIMS/vendor/qemu"
if [[ -n ${QEMU_SRC:-${REIMS_SRC:+$REIMS_SRC/vendor/qemu}} ]]; then
  qsrc=${QEMU_SRC:-$REIMS_SRC/vendor/qemu}
  rmdir "$QEMU" 2>/dev/null || true
  # a shallow local source cannot be fetched into by id: clone it
  git clone --quiet --no-local --no-checkout "$qsrc" "$QEMU"
  git -C "$QEMU" -c core.autocrlf=false checkout --quiet --detach "$QEMU_REV"
  git -C "$QEMU" config core.autocrlf false
  # QEMU's meson subprojects come from gitlab.com; a local source tree has them already.
  for sp in dtc keycodemapdb berkeley-softfloat-3 berkeley-testfloat-3; do
    [[ -d $qsrc/subprojects/$sp ]] && cp -a "$qsrc/subprojects/$sp" "$QEMU/subprojects/$sp"
  done
else
  git -C "$REIMS" -c core.autocrlf=false submodule update --init vendor/qemu
fi
[[ $(git -C "$QEMU" rev-parse HEAD) == "$QEMU_REV" ]] || die "vendor/qemu is not at $QEMU_REV"
apply "$QEMU" "${QEMU_PATCHES[@]}"

say "building QEMU (make qemu, $JOBS jobs)"
(cd "$REIMS" && env $PROFILE_ENV make -j"$JOBS" qemu CARGO_TARGET_DIR="$REIMS/target" \
  QEMU_CONFIGURE="$QEMU_CONFIGURE_MAKE")
BUILD="$REIMS/build/qemu"
[[ -x $BUILD/qemu-system-x86_64 && -x $BUILD/reims-vgpu-compile ]] || die "make qemu left no qemu-system-x86_64 and reims-vgpu-compile"
"$BUILD/qemu-system-x86_64" -device help 2>/dev/null | grep -q '"reims-graphics-pci"' || die "the build has no reims-graphics-pci"

say "staging"
STAGE="$WORK/stage"
DESTDIR="$STAGE" ninja -C "$BUILD" install >/dev/null
rm -rf "$OUT"
mkdir -p "$OUT/bin" "$OUT/share"
touch "$OUT/.build-qemu-reims-out"
cp "$BUILD/qemu-system-x86_64" "$BUILD/qemu-img" "$BUILD/reims-vgpu-compile" "$OUT/bin/"
cp -a "$(find "$STAGE" -type d -path '*/share/qemu' | head -1)" "$OUT/share/qemu"

# cargo_install NAME PATH: one crate into $OUT/bin, from an empty target folder
# (cargo reuses stale binaries across commits, reims_util.rs notes).
cargo_install() {
  local name=$1 root="$WORK/install-$1"
  shift
  say "building $name (cargo install --locked, $JOBS jobs)"
  CARGO_TARGET_DIR="$WORK/target-$name" cargo install --locked -j "$JOBS" --root "$root" "$@"
  cp "$root/bin/$name" "$OUT/bin/"
}
# reims-ctl's build.rs embeds the arm64 Ambrosia module only where clang builds it; Quince runs x86_64 guests,
# so clang is hidden: the same reims-ctl on every host.
mkdir -p "$WORK/no-clang"
printf '#!/bin/sh\nexit 1\n' >"$WORK/no-clang/clang"
chmod +x "$WORK/no-clang/clang"
PATH="$WORK/no-clang:$PATH" cargo_install reims-ctl --path "$REIMS/crates/reims-ctl"
UTIL="$WORK/reims-util"
checkout "$UTIL" "${UTIL_SRC:-$UTIL_URL}" "$UTIL_REV"
cargo_install reims-util --path "$UTIL"

for exe in "$OUT"/bin/*; do strip --strip-all "$exe"; done
"$OUT/bin/qemu-system-x86_64" --version | head -1
(cd "$OUT" && find bin share \( -type f -o -type l \) -print0 | LC_ALL=C sort -z | xargs -0 sha256sum) >"$OUT/SHA256SUMS"
say "done in $(( $(date +%s) - start )) s: $OUT"
echo "LEDGER line to append to ~/Working_2/.quince-dev/LEDGER.tsv:"
printf '%s\tbuild\treims QEMU + tools (build-qemu-reims.sh)\t%s %s\t%s\trm -rf %s %s\n' \
  "$(date +%F)" "$WORK" "$OUT" "$(du -sh "$WORK" "$OUT" | awk '{s=s" "$1} END{print s}')" "$WORK" "$OUT"
