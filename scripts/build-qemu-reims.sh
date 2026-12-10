#!/usr/bin/env bash
# Builds, from the pinned sources in scripts/reims-pins.env (P3 B1, TD-07, TD-08):
#   qemu  QEMU 11.1.90 with reims-vgpu's reims-graphics-pci for Windows (WHPX), with exactly the
#         patch set in packaging/patches/QEMU-SOURCES.txt (including metal2vulkan-pascal.patch,
#         P3 M3.6, L-01), and a copy of qemu-system-x86_64.exe stripped as packaging strips it
#   ctl   reims-ctl from the same reims-vgpu checkout, with reims-ctl-windows-arm64-tcg.patch
#   util  reims-util at the REV reims-ctl names (crates/reims-ctl/src/reims_util.rs)
# It follows reims-vgpu 3731afd's own Windows build (scripts/install-ctl.sh: `cargo xtask dist
# --platform vulkan`, then QEMU's configure with the Windows options there) without that
# script's installs and updates.
#
# Run in MSYS2's CLANG64 environment; scripts/build-qemu-reims.ps1 starts it. Everything is
# written under build/ (gitignored): sources and objects in build/qemu-reims-src, the result in
# build/qemu-reims (bin/, stripped/, SHA256SUMS). Rust is RUST_TOOLCHAIN (reims-pins.env) in
# RUSTUP_HOME/CARGO_HOME with the x86_64-pc-windows-gnullvm target; RUSTC_BOOTSTRAP=1 lets it read
# the trees' nightly-only Cargo settings (-Zthreads) instead of installing their pinned nightly.
# "Reproducible" here means the same pinned sources and patches with recorded output hashes; a
# rebuild with different hashes is recorded, not a failure (plan B1). Bit-identical output is
# the goal only on the release runner (.github/actions/build-qemu-reims: same paths, the
# CLANG64 packages in scripts/msys2-clang64.lock); a local build embeds its own source paths.
set -euo pipefail

die() { echo "build-qemu-reims: $*" >&2; exit 1; }
say() { echo "==> $*"; }

[[ ${MSYSTEM:-} == CLANG64 ]] || die "run this in MSYS2's CLANG64 environment"

REPO="$(cd "$(dirname "$0")/.." && pwd)"
PATCHES="$REPO/packaging/patches"
WORK="${WORK:-$REPO/build/qemu-reims-src}"
OUT="${OUT:-$REPO/build/qemu-reims}"
JOBS="${JOBS:-2}"
# Any of qemu, ctl and util, comma-separated; all three by default.
PARTS="${PARTS:-qemu,ctl,util}"
part() { [[ ,$PARTS, == *,$1,* ]]; }
for p in ${PARTS//,/ }; do [[ $p == qemu || $p == ctl || $p == util ]] || die "unknown part: $p"; done

REIMS_URL=https://github.com/steelbrain/reims-vgpu
M2V_URL=https://github.com/steelbrain/metal2vulkan
UTIL_URL=https://github.com/steelbrain/reims-util
# REIMS_REV, QEMU_REV, M2V_REV and UTIL_REV; tests/reims_pins_check.ps1 checks the file.
source <(sed 's/\r$//' "$REPO/scripts/reims-pins.env")
for v in REIMS_REV QEMU_REV M2V_REV UTIL_REV; do
  [[ ${!v:-} =~ ^[0-9a-f]{40}$ ]] || die "$v in scripts/reims-pins.env is not a commit"
done
# Reproducible output (L-808): an exact Rust release, and a fixed link time for the PE headers
# (lld reads SOURCE_DATE_EPOCH; nothing else in the build embeds a date).
[[ ${RUST_TOOLCHAIN:-} =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]] || die "RUST_TOOLCHAIN in scripts/reims-pins.env is not a release"
[[ ${SOURCE_DATE_EPOCH:-} =~ ^[0-9]+$ ]] || die "SOURCE_DATE_EPOCH in scripts/reims-pins.env is not a number"
export SOURCE_DATE_EPOCH
GNULLVM=x86_64-pc-windows-gnullvm

# QEMU-SOURCES.txt's order.
QEMU_PATCHES=(qemu-whpx-win10-compat.patch qemu-whpx-win10-startup-ipis.patch
  qemu-whpx-nested-virt-nonfatal.patch qemu-whpx-keep-vcpu0.patch qemu-whpx-win10-reset-state.patch
  qemu-usbdk-backend.patch qemu-vnc-60hz-refresh.patch
  qemu-display-latency.patch qemu-usb-kbd-1ms.patch)
M2V_PATCHES=(metal2vulkan-vk-incomplete.patch metal2vulkan-pascal.patch)
# The second touches only crates/reims-ctl; the library and QEMU do not build it.
REIMS_PATCHES=(reims-vgpu-use-patched-metal2vulkan.patch reims-ctl-windows-arm64-tcg.patch)

# rustup's proxies (CARGO_HOME, given by the launcher) before anything else on PATH.
[[ -n ${CARGO_HOME:-} ]] && PATH="$(cygpath -u "$CARGO_HOME")/bin:$PATH"
for tool in git cargo rustc clang x86_64-w64-mingw32-clang llvm-ar llvm-nm llvm-objcopy llvm-strip ninja meson make pkgconf; do
  command -v "$tool" >/dev/null || die "missing $tool"
done
export RUSTUP_TOOLCHAIN="$RUST_TOOLCHAIN" RUSTC_BOOTSTRAP=1 CARGO_BUILD_JOBS="$JOBS"
rustc --print target-list | grep -qx "$GNULLVM" || die "rustc lacks $GNULLVM"
rustc --version
[[ $(rustc --version) == "rustc $RUST_TOOLCHAIN "* ]] || die "rustc is not $RUST_TOOLCHAIN"
# The library's C and CMake builds (SDL3) use CLANG64's clang for the gnullvm target only; the
# host's build scripts and xtask build for the toolchain's MSVC host.
export CC_x86_64_pc_windows_gnullvm=clang CXX_x86_64_pc_windows_gnullvm=clang++ \
  AR_x86_64_pc_windows_gnullvm=llvm-ar CMAKE_GENERATOR_x86_64_pc_windows_gnullvm="MSYS Makefiles"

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

# copy_dlls BIN EXE...: the CLANG64 DLLs the programs load, beside them.
copy_dlls() {
  local bin=$1 exe
  shift
  for exe in "$@"; do ldd "$bin/$exe" | awk '$3 ~ "^/clang64/" { print $3 }'; done |
    sort -u | while read -r dll; do cp "$dll" "$bin/"; done
}

mkdir -p "$WORK"
REIMS="$WORK/reims-vgpu"
M2V="$WORK/metal2vulkan-wsm" # the path reims-vgpu-use-patched-metal2vulkan.patch names
checkout "$REIMS" "$REIMS_URL" "$REIMS_REV"
checkout "$M2V" "$M2V_URL" "$M2V_REV"
apply "$M2V" "${M2V_PATCHES[@]}"
apply "$REIMS" "${REIMS_PATCHES[@]}"
# reims-ctl installs reims-util at this REV; the pin must be the same commit.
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
  [[ -f $DIST/bin/reims-vgpu-compile.exe ]] || die "no $DIST/bin/reims-vgpu-compile.exe"

  BUILD="$WORK/qemu-build"
  STAGE="$WORK/qemu-stage"
  PREFIX=/reims-ctl-qemu
  # install-ctl.sh's Windows options, then its common ones.
  CONFIGURE=("$REIMS/vendor/qemu/configure" --prefix="$PREFIX"
    --target-list=x86_64-softmmu --enable-whpx --disable-sdl --enable-gtk --enable-slirp
    --enable-libusb --disable-guest-agent --bindir=bin
    --enable-reims-vgpu --disable-docs --disable-tests --disable-werror)
  if [[ ! -f $BUILD/build.ninja ]]; then
    say "configuring QEMU"
    mkdir -p "$BUILD"
    (cd "$BUILD" && CC=clang CXX=clang++ AR=llvm-ar PKG_CONFIG_PATH="$DIST/lib/pkgconfig" "${CONFIGURE[@]}")
  fi
  say "building QEMU (ninja -j$JOBS)"
  ninja -C "$BUILD" -j"$JOBS"

  say "staging"
  rm -rf "$STAGE"
  DESTDIR="$(cygpath -w "$STAGE")" ninja -C "$BUILD" install >/dev/null
  staged="$(find "$STAGE" -path '*/bin/qemu-system-x86_64.exe' -print -quit)"
  [[ -n $staged ]] || die "QEMU's install has no bin/qemu-system-x86_64.exe"
  bin="${staged%/*}"
  cp "$DIST/bin/reims-vgpu-compile.exe" "$bin/"
  # libva's DLLs with its vaon12 driver, as install-ctl.sh copies them.
  for dll in libva libva_win32 vaon12_drv_video; do cp "/clang64/bin/$dll.dll" "$bin/"; done
  copy_dlls "$bin" qemu-system-x86_64.exe qemu-img.exe reims-vgpu-compile.exe libva.dll libva_win32.dll vaon12_drv_video.dll
  "$bin/qemu-system-x86_64.exe" -device help 2>/dev/null | grep -q '"reims-graphics-pci"' ||
    die "the build has no reims-graphics-pci"

  # Keep a ctl or util build from an earlier run.
  keep="$WORK/keep-bin"
  rm -rf "$keep"; mkdir -p "$keep"
  for exe in reims-ctl.exe reims-util.exe; do [[ -f $OUT/bin/$exe ]] && cp "$OUT/bin/$exe" "$keep/"; done
  rm -rf "$OUT"
  mkdir -p "$(dirname "$OUT")"
  # A just-run qemu-system-x86_64.exe or a virus scan can hold the folder for a moment; the
  # runner once failed here with "Permission denied" (qemu-build run 48131518627).
  for try in 1 2 3 4 5; do
    mv "${bin%/bin}" "$OUT" && break
    [[ $try == 5 ]] && die "cannot move the staged QEMU to $OUT"
    sleep 10
  done
  cp "$keep"/*.exe "$OUT/bin/" 2>/dev/null || true
  rm -rf "$STAGE" "$keep"
  # The copy packaging ships: build-release.ps1 runs `llvm-strip --strip-debug` on it, and
  # packaging/qemu-manifest.json pins this file's SHA-256 (M3.6-F ship gate).
  mkdir -p "$OUT/stripped"
  llvm-strip --strip-debug -o "$OUT/stripped/qemu-system-x86_64.exe" "$OUT/bin/qemu-system-x86_64.exe"
  "$OUT/bin/qemu-system-x86_64.exe" --version | head -1
fi

# cargo_install NAME ARGS...: one crate into $OUT/bin for gnullvm, from an empty target folder
# (cargo reuses stale binaries across commits, reims_util.rs notes).
cargo_install() {
  local name=$1 root="$WORK/install-$1"
  shift
  rm -rf "$WORK/target-$name" "$root"
  say "building $name (cargo install, $JOBS jobs)"
  CARGO_TARGET_DIR="$WORK/target-$name" cargo install --locked --target "$GNULLVM" -j "$JOBS" --root "$root" "$@"
  mkdir -p "$OUT/bin"
  cp "$root/bin/$name.exe" "$OUT/bin/"
  copy_dlls "$OUT/bin" "$name.exe"
  "$OUT/bin/$name.exe" --version 2>/dev/null | head -1 || true
}
if part ctl; then cargo_install reims-ctl --path "$REIMS/crates/reims-ctl"; fi
if part util; then cargo_install reims-util --git "$UTIL_URL" --rev "$UTIL_REV"; fi

(cd "$OUT" && for f in bin/qemu-system-x86_64.exe stripped/qemu-system-x86_64.exe bin/qemu-img.exe \
  bin/reims-vgpu-compile.exe bin/reims-ctl.exe bin/reims-util.exe; do
  if [[ -f $f ]]; then sha256sum "$f"; fi
done) | tee "$OUT/SHA256SUMS"
say "done: $OUT"
