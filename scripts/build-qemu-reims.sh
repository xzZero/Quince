#!/usr/bin/env bash
# Builds, from the pinned sources in scripts/reims-pins.env, for Linux KVM:
#   qemu  QEMU with reims-vgpu's reims-graphics-pci, with exactly the patch list in
#         packaging/patches/QEMU-SOURCES.txt, plus reims-vgpu-compile
#   ctl   reims-ctl from the same reims-vgpu checkout
#   util  reims-util at the REV reims-ctl names (crates/reims-ctl/src/reims_util.rs)
# It follows reims-vgpu's Linux build (`cargo xtask dist --platform vulkan`, then QEMU's configure),
# the path P0 A3 used for ~/Working_2/.quince-dev/toolchains/reims, and never installs packages.
# Everything is written under build/ (gitignored, inside ~/Working_2): sources and objects in
# build/qemu-reims-src, the result in build/qemu-reims/{bin,SHA256SUMS}. RUSTUP_HOME and CARGO_HOME
# must be set and under ~/Working_2. The kernel-70 QEMU patch joins QEMU_PATCHES when P8 adds it to
# packaging/patches with its map row (ruling 19); until then T2 uses the local P0 A3 build.
# On exit it prints the LEDGER.tsv line for the caller to append.
set -euo pipefail

die() { echo "build-qemu-reims: $*" >&2; exit 1; }
say() { echo "==> $*"; }

REPO="$(cd "$(dirname "$0")/.." && pwd)"
PATCHES="$REPO/packaging/patches"
WORK="${WORK:-$REPO/build/qemu-reims-src}"
OUT="${OUT:-$REPO/build/qemu-reims}"
JOBS="${JOBS:-2}"
# Any of qemu, ctl and util, comma-separated; all three by default.
PARTS="${PARTS:-qemu,ctl,util}"
part() { [[ ,$PARTS, == *,$1,* ]]; }
for p in ${PARTS//,/ }; do [[ $p == qemu || $p == ctl || $p == util ]] || die "unknown part: $p"; done

# The patch lists come from QEMU-SOURCES.txt alone ("NAME.patch SHA-256" lines, in apply order):
# metal2vulkan-* go to metal2vulkan, reims-vgpu-* to reims-vgpu, the rest to QEMU.
QEMU_PATCHES=() M2V_PATCHES=() REIMS_PATCHES=()
# Every unindented line starting with a *.patch token is an entry and must be exactly
# "name.patch <64 lowercase hex>": a bad line dies instead of being skipped.
while IFS= read -r line; do
  [[ $line =~ ^([a-z0-9-]+\.patch)\ ([0-9a-f]{64})$ ]] || die "QEMU-SOURCES.txt: malformed patch line: $line"
  name=${BASH_REMATCH[1]} sum=${BASH_REMATCH[2]}
  [[ -f $PATCHES/$name ]] || die "$name is listed in QEMU-SOURCES.txt but missing"
  [[ $(sha256sum "$PATCHES/$name" | cut -d' ' -f1) == "$sum" ]] || die "$name does not match its SHA-256 in QEMU-SOURCES.txt"
  case $name in
    metal2vulkan-*) M2V_PATCHES+=("$name") ;;
    reims-vgpu-*) REIMS_PATCHES+=("$name") ;;
    *) QEMU_PATCHES+=("$name") ;;
  esac
done < <(grep -iE '^[^ ]*\.patch' "$PATCHES/QEMU-SOURCES.txt" || true)
(( ${#QEMU_PATCHES[@]} && ${#M2V_PATCHES[@]} && ${#REIMS_PATCHES[@]} )) || die "QEMU-SOURCES.txt lists no patches for one of QEMU, metal2vulkan, reims-vgpu"

[[ ${1:-} == --check-sources ]] && { say "QEMU-SOURCES.txt ok: ${#QEMU_PATCHES[@]} qemu, ${#M2V_PATCHES[@]} metal2vulkan, ${#REIMS_PATCHES[@]} reims-vgpu"; exit 0; }

HOME_W="$(cd ~ && pwd)/Working_2"
for v in RUSTUP_HOME CARGO_HOME; do
  [[ -n ${!v:-} ]] || die "set $v (under $HOME_W)"
  [[ ${!v} == "$HOME_W"/* ]] || die "$v must be under $HOME_W"
done
for d in "$WORK" "$OUT"; do [[ $d == "$HOME_W"/* ]] || die "$d must be under $HOME_W"; done

REIMS_URL=https://github.com/steelbrain/reims-vgpu
M2V_URL=https://github.com/steelbrain/metal2vulkan
UTIL_URL=https://github.com/steelbrain/reims-util
source "$REPO/scripts/reims-pins.env"
for v in REIMS_REV QEMU_REV M2V_REV UTIL_REV; do
  [[ ${!v:-} =~ ^[0-9a-f]{40}$ ]] || die "$v in scripts/reims-pins.env is not a commit"
done
[[ ${RUST_TOOLCHAIN:-} =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]] || die "RUST_TOOLCHAIN in scripts/reims-pins.env is not a release"
[[ ${SOURCE_DATE_EPOCH:-} =~ ^[0-9]+$ ]] || die "SOURCE_DATE_EPOCH in scripts/reims-pins.env is not a number"
export SOURCE_DATE_EPOCH

PATH="$CARGO_HOME/bin:$PATH"
for tool in git cargo rustc cc c++ ninja meson make pkg-config sha256sum; do
  command -v "$tool" >/dev/null || die "missing $tool (this script installs nothing)"
done
export RUSTUP_TOOLCHAIN="$RUST_TOOLCHAIN" RUSTC_BOOTSTRAP=1 CARGO_BUILD_JOBS="$JOBS"
[[ $(rustc --version) == "rustc $RUST_TOOLCHAIN "* ]] || die "rustc is not $RUST_TOOLCHAIN"

# checkout DIR URL REV: DIR at REV, cloned where missing.
checkout() {
  [[ -d $1/.git ]] || git clone --quiet --filter=blob:none -c core.autocrlf=false "$2" "$1"
  git -C "$1" checkout --quiet --detach "$3"
  [[ $(git -C "$1" rev-parse HEAD) == "$3" ]] || die "$1 is not at $3"
}

# apply DIR PATCH...: each patch once, in order; a tree that has them all already is kept.
# packaging/patches holds the patches byte for byte (`-text`), some with CRLF lines, while the
# sources are LF: each is applied as an LF copy.
apply() {
  local dir=$1 p
  shift
  mkdir -p "$WORK/patches-lf"
  for p in "$@"; do sed 's/\r$//' "$PATCHES/$p" >"$WORK/patches-lf/$p"; done
  if git -C "$dir" diff --quiet; then
    for p in "$@"; do
      say "applying $p to ${dir##*/}"
      git -C "$dir" apply --whitespace=nowarn "$WORK/patches-lf/$p"
    done
  else
    for p in "$@"; do
      git -C "$dir" apply --reverse --check "$WORK/patches-lf/$p" 2>/dev/null ||
        die "$dir has changes other than its patches; remove it to start again"
    done
  fi
}

mkdir -p "$WORK"
REIMS="$WORK/reims-vgpu"
M2V="$WORK/metal2vulkan-wsm" # the path the reims-vgpu Cargo [patch] names
checkout "$REIMS" "$REIMS_URL" "$REIMS_REV"
checkout "$M2V" "$M2V_URL" "$M2V_REV"
apply "$M2V" "${M2V_PATCHES[@]}"
apply "$REIMS" "${REIMS_PATCHES[@]}"
ctl_util_rev=$(sed -n 's/^pub const REV: &str = "\([0-9a-f]*\)";.*/\1/p' "$REIMS/crates/reims-ctl/src/reims_util.rs")
[[ $ctl_util_rev == "$UTIL_REV" ]] || die "UTIL_REV $UTIL_REV differs from reims-ctl's reims_util::REV $ctl_util_rev"

if part qemu; then
  if [[ ! -f $REIMS/vendor/qemu/configure ]]; then
    git -C "$REIMS" -c core.autocrlf=false submodule update --init --depth 1 vendor/qemu ||
      git -C "$REIMS" -c core.autocrlf=false submodule update --init vendor/qemu
  fi
  [[ $(git -C "$REIMS/vendor/qemu" rev-parse HEAD) == "$QEMU_REV" ]] || die "vendor/qemu is not at $QEMU_REV"
  apply "$REIMS/vendor/qemu" "${QEMU_PATCHES[@]}"

  TARGET="$WORK/target"
  DIST="$TARGET/dist-vulkan"
  say "building the library (cargo xtask dist --platform vulkan, $JOBS jobs)"
  (cd "$REIMS" && CARGO_TARGET_DIR="$TARGET" cargo xtask dist --platform vulkan)
  [[ -f $DIST/lib/pkgconfig/reims-vgpu.pc ]] || die "no $DIST/lib/pkgconfig/reims-vgpu.pc"
  [[ -x $DIST/bin/reims-vgpu-compile ]] || die "no $DIST/bin/reims-vgpu-compile"

  BUILD="$WORK/qemu-build"
  STAGE="$WORK/qemu-stage"
  if [[ ! -f $BUILD/build.ninja ]]; then
    say "configuring QEMU"
    mkdir -p "$BUILD"
    (cd "$BUILD" && PKG_CONFIG_PATH="$DIST/lib/pkgconfig" "$REIMS/vendor/qemu/configure" --prefix=/reims-ctl-qemu \
      --target-list=x86_64-softmmu --enable-kvm --enable-slirp --enable-libusb --disable-guest-agent \
      --bindir=bin --enable-reims-vgpu --disable-docs --disable-tests --disable-werror)
  fi
  say "building QEMU (ninja -j$JOBS)"
  ninja -C "$BUILD" -j"$JOBS"

  say "staging"
  rm -rf "$STAGE"
  DESTDIR="$STAGE" ninja -C "$BUILD" install >/dev/null
  bin="$STAGE/reims-ctl-qemu/bin"
  [[ -x $bin/qemu-system-x86_64 ]] || die "QEMU's install has no bin/qemu-system-x86_64"
  cp "$DIST/bin/reims-vgpu-compile" "$bin/"
  "$bin/qemu-system-x86_64" -device help 2>/dev/null | grep -q '"reims-graphics-pci"' ||
    die "the build has no reims-graphics-pci"

  # Keep a ctl or util build from an earlier run.
  keep="$WORK/keep-bin"
  rm -rf "$keep"; mkdir -p "$keep"
  for exe in reims-ctl reims-util; do [[ -f $OUT/bin/$exe ]] && cp "$OUT/bin/$exe" "$keep/"; done
  rm -rf "$OUT"
  mkdir -p "$(dirname "$OUT")"
  mv "$STAGE/reims-ctl-qemu" "$OUT"
  cp "$keep"/* "$OUT/bin/" 2>/dev/null || true
  rm -rf "$STAGE" "$keep"
  "$OUT/bin/qemu-system-x86_64" --version | head -1
fi

# cargo_install NAME ARGS...: one crate into $OUT/bin, from an empty target folder
# (cargo reuses stale binaries across commits, reims_util.rs notes).
cargo_install() {
  local name=$1 root="$WORK/install-$1"
  shift
  rm -rf "$WORK/target-$name" "$root"
  say "building $name (cargo install, $JOBS jobs)"
  CARGO_TARGET_DIR="$WORK/target-$name" cargo install --locked -j "$JOBS" --root "$root" "$@"
  mkdir -p "$OUT/bin"
  cp "$root/bin/$name" "$OUT/bin/"
  "$OUT/bin/$name" --version 2>/dev/null | head -1 || true
}
if part ctl; then cargo_install reims-ctl --path "$REIMS/crates/reims-ctl"; fi
if part util; then cargo_install reims-util --git "$UTIL_URL" --rev "$UTIL_REV"; fi

(cd "$OUT" && for f in bin/qemu-system-x86_64 bin/qemu-img bin/reims-vgpu-compile bin/reims-ctl bin/reims-util; do
  if [[ -f $f ]]; then sha256sum "$f"; fi
done) | tee "$OUT/SHA256SUMS"
say "done: $OUT"
echo "LEDGER line to append to ~/Working_2/.quince-dev/LEDGER.tsv:"
printf '%s\tbuild\treims QEMU + tools (build-qemu-reims.sh)\t%s %s\t%s\trm -rf %s %s\n' \
  "$(date +%F)" "${WORK#$HOME_W/}" "${OUT#$HOME_W/}" "$(du -sh "$WORK" "$OUT" | awk '{s=s" "$1} END{print s}')" "$WORK" "$OUT"
