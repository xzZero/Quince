#!/usr/bin/env bash
# P8 A1: build the Quince AppImage.
#   packaging/build-appimage.sh <version> --build <cmake build dir> --qemu <qemu tree> --sources <GPL source bundle>
#       [--tools <dir with appimagetool-x86_64.AppImage, runtime-x86_64, excludelist>] [--qemu-manifest <f>]
#       [--dist <dir, default <repo>/dist>] [--dry-run]
# Refuses (exit 1, before staging) a missing bundle or SOURCES.txt, a QEMU tree qemu-gate.sh rejects, a version
# that does not start with the CMake version, and a tool whose SHA-256 differs from its pin below.
# --dry-run stages only; --tools is then optional and QUINCE_EXCLUDELIST stands in for the upstream list.
# Licence inputs (QUINCE_UBUNTU_LOCK, QUINCE_CARGO_MANIFEST, ...) pass through to copy-notices.sh.
# Test hooks: QUINCE_LDD, QUINCE_READELF, QUINCE_FILE.
set -euo pipefail
root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
APPIMAGETOOL_SHA256=e8c1169c4af66c3184d7ee110713d4be04befe671fa358e2c1591ee840553b03
RUNTIME_SHA256=617aa77314d57c8b8e4fae9c3f0b35af7b30d5529cb69e98f64f92510ed98a46
# AppImage project excludelist, pkg2appimage commit c6b215fdd8b3d4df8de5e78debbe34ebea454259
EXCLUDELIST_SHA256=50db0f894f34b169c47a5cbc0c17dbab61e9edebca5bc8269a1e6ac1bf4bdad9
LDD=${QUINCE_LDD:-ldd} READELF=${QUINCE_READELF:-readelf} FILE=${QUINCE_FILE:-file}
tools_list="quince quinced quince-manager quince-launch quince-debug"

die() { echo "build-appimage: $*" >&2; exit 1; }
usage() { echo "usage: build-appimage.sh <version> --build <dir> --qemu <dir> --sources <dir> [--tools <dir>] [--qemu-manifest <f>] [--dist <dir>] [--dry-run]" >&2; exit 2; }
ver=${1:-}; [[ -n $ver && $ver != -* ]] || usage; shift
build= qemu= sources= tools= manifest=$root/packaging/qemu-manifest.json dist=$root/dist dry=
while (( $# )); do
  case $1 in
    --build) build=${2:?}; shift 2 ;;
    --qemu) qemu=${2:?}; shift 2 ;;
    --sources) sources=${2:?}; shift 2 ;;
    --tools) tools=${2:?}; shift 2 ;;
    --qemu-manifest) manifest=${2:?}; shift 2 ;;
    --dist) dist=${2:?}; shift 2 ;;
    --dry-run) dry=1; shift ;;
    *) usage ;;
  esac
done
[[ -n $build && -n $qemu && -n $sources ]] || usage
[[ -n $dry || -n $tools ]] || die "--tools is required unless --dry-run"

# --- refusals, before anything is staged
[[ -d $sources ]] || die "GPL source bundle $sources is missing"
[[ -f $sources/SOURCES.txt ]] || die "GPL source bundle $sources lacks SOURCES.txt"
bash "$root/packaging/qemu-gate.sh" --dir "$qemu" --manifest "$manifest" >&2 || die "qemu-gate refused $qemu"
[[ $ver =~ ^[0-9][0-9A-Za-z.+-]*$ ]] || die "bad version '$ver'"
cmv=$(sed -n 's/^CMAKE_PROJECT_VERSION:STATIC=//p' "$build/CMakeCache.txt" 2>/dev/null)
[[ -n $cmv ]] || die "no CMAKE_PROJECT_VERSION in $build/CMakeCache.txt"
[[ $ver == "$cmv" || $ver == "$cmv"[-+]* ]] || die "version $ver does not start with the CMake version $cmv"
pinned() { [[ $(sha256sum "$1" 2>/dev/null | cut -d' ' -f1) == "$2" ]] || die "SHA-256 of $1 differs from its pin"; }
excludelist=${QUINCE_EXCLUDELIST:-}
if [[ -n $tools ]]; then
  "$FILE" -b "$tools/runtime-x86_64" | grep -q 'dynamically linked' && die "$tools/runtime-x86_64 is not a static runtime"
  pinned "$tools/appimagetool-x86_64.AppImage" "$APPIMAGETOOL_SHA256"
  pinned "$tools/runtime-x86_64" "$RUNTIME_SHA256"
  pinned "$tools/excludelist" "$EXCLUDELIST_SHA256"
  excludelist=$tools/excludelist
fi
[[ -f $excludelist ]] || die "no excludelist: --tools, or QUINCE_EXCLUDELIST with --dry-run"

# --- the stage (a symlinked stage, or one holding a link that leaves it, is refused, not deleted: WSMac L-13)
stage=$dist/stage
[[ -L $stage ]] && die "refusing: $stage is a symlink"
if [[ -e $stage ]]; then
  real=$(readlink -f "$stage")
  while IFS= read -r -d '' l; do
    case $(readlink -f "$l") in "$real"/*) ;; *) die "refusing: $l points outside the stage" ;; esac
  done < <(find "$stage" -type l -print0)
  rm -rf "$stage"
fi
rt=$stage/usr/lib/quince/runtime
sq=$stage/usr/share/quince
mkdir -p "$stage/usr/bin" "$rt/lib" "$sq" "$stage/usr/share/icons"
install -m 755 "$root/packaging/appimage/AppRun" "$stage/AppRun"
cp "$root/packaging/appimage/quince.desktop" "$stage/"
cp "$root/assets/icons/hicolor/256x256/apps/quince.png" "$stage/quince.png"
cp -r "$root/assets/icons/hicolor" "$stage/usr/share/icons/"
for t in $tools_list; do [[ -f $build/bin/$t ]] || die "$build/bin/$t is missing"; cp "$build/bin/$t" "$stage/usr/bin/"; done
cp -a "$qemu/bin" "$qemu/share" "$rt/"
for s in guest manager icons; do cp -rL "$build/share/quince/$s" "$sq/"; done
cp "$root/packaging/systemd/quinced.service.in" "$sq/"

# --- library closure: system prerequisites (excludelists) stay out, the rest goes to runtime/lib
excl=()
while read -r n _; do [[ -z $n || $n == \#* ]] || excl+=("$n"); done < <(cat "$excludelist" "$root/packaging/appimage/excludelist.local")
excluded() { local p; for p in "${excl[@]}"; do [[ $1 == $p ]] && return 0; done; return 1; }   # local entries are globs
is_elf() { [[ $(head -c4 "$1" | od -An -c | tr -d ' \n') == 177ELF ]]; }
dyn() { "$READELF" -d "$1" | sed -n "s/.*($2).*\[\(.*\)\]/\1/p"; }
for f in "$stage"/usr/bin/*; do
  for n in $(dyn "$f" NEEDED); do excluded "$n" || die "usr/bin/${f##*/} needs $n, which is neither excluded nor a system prerequisite"; done
done
for f in "$rt"/bin/*; do
  is_elf "$f" || continue
  out=$("$LDD" "$f") || die "ldd ${f#"$stage"/} failed"
  bundled=
  while read -r n arrow p _; do
    [[ $arrow == '=>' ]] || continue
    [[ $p == not ]] && die "${f#"$stage"/} needs $n: not found"
    excluded "$n" && continue
    [[ -e $rt/lib/$n ]] || cp -L "$p" "$rt/lib/$n"
    bundled=1
  done <<<"$out"
  # Only an ELF that loads bundled libraries needs the RUNPATH (the Rust tools link only excluded ones).
  [[ -z $bundled ]] || [[ ":$(dyn "$f" RUNPATH):" == *':$ORIGIN/../lib:'* ]] \
    || die "${f#"$stage"/} loads bundled libraries but its RUNPATH lacks \$ORIGIN/../lib"
done

bash "$root/packaging/copy-notices.sh" "$stage" "$ver"
if [[ -n $dry ]]; then echo "build-appimage: staged $stage (dry run)"; exit 0; fi

# --- pack: no update information (no -u), so appimagetool must not guess one from CI variables
export SOURCE_DATE_EPOCH=${SOURCE_DATE_EPOCH:-$(git -C "$root" log -1 --format=%ct)}
work=$dist/appimagetool; rm -rf "$work"; mkdir -p "$work"
install -m 755 "$tools/appimagetool-x86_64.AppImage" "$work/"
(cd "$work" && ./appimagetool-x86_64.AppImage --appimage-extract >/dev/null)
out=$dist/Quince-$ver-x86_64.AppImage
rm -f "$out"
env -u GITHUB_ACTIONS -u GITHUB_TOKEN -u GITHUB_REPOSITORY -u GITHUB_REPOSITORY_OWNER -u GITHUB_REF \
  -u TRAVIS_REPO_SLUG -u TRAVIS_TAG -u TRAVIS_PULL_REQUEST -u UPDATE_INFORMATION ARCH=x86_64 \
  "$work/squashfs-root/AppRun" --runtime-file "$tools/runtime-x86_64" --no-appstream "$stage" "$out"
rm -rf "$work"
echo "build-appimage: $out"
