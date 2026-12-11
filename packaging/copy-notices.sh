#!/usr/bin/env bash
# P8 N1: stage the licence bundle. Usage: copy-notices.sh <stage> [version]
# Writes <stage>/usr/share/quince/licenses/. Fails, naming the library, if a bundled library's copyright file is missing.
# Environment: QUINCE_UBUNTU_LOCK (default packaging/ubuntu-sources.lock; lines "soname binpkg srcpkg version url sha256"),
#   QUINCE_DOC_DIR (default /usr/share/doc), QUINCE_COMMON_LICENSES (default /usr/share/common-licenses),
#   QUINCE_CARGO_MANIFEST (space-separated Cargo.toml paths of the Rust builds: reims-vgpu's and reims-util's),
#   QUINCE_CARGO_METADATA_JSON (space-separated saved `cargo metadata` outputs; tests use them instead of running cargo),
#   QUINCE_NO_FIRMWARE=1 (tests only: the stage has no QEMU install with edk2-licenses.txt), QUINCE_VERSION.
set -euo pipefail
root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
stage=${1:?usage: copy-notices.sh <stage> [version]}
ver=${2:-${QUINCE_VERSION:?version missing}}
[[ $ver =~ ^[0-9][0-9A-Za-z.+-]*$ ]] || { echo "copy-notices: bad version '$ver'" >&2; exit 1; }
lock=${QUINCE_UBUNTU_LOCK:-$root/packaging/ubuntu-sources.lock}
docs=${QUINCE_DOC_DIR:-/usr/share/doc}
common=${QUINCE_COMMON_LICENSES:-/usr/share/common-licenses}
die() { echo "copy-notices: $*" >&2; exit 1; }
[[ -f $lock ]] || die "lock $lock missing"
d=$stage/usr/share/quince/licenses
mkdir -p "$d/ubuntu" "$d/common-licenses"
cp "$root/LICENSE" "$root/NOTICE" "$root/THIRD_PARTY_NOTICES.md" "$d/"
cp -r "$root/LICENSES" "$d/"

printf '| Library | Ubuntu package | Source package | Version |\n| --- | --- | --- | --- |\n' >"$d/ubuntu-libraries.md"
n=0
# "|| [[ -n ${soname:-} ]]": a last line without a newline is still processed.
while read -r soname bin src sver _ || [[ -n ${soname:-} ]]; do
  [[ -z $soname || $soname == \#* ]] && continue
  [[ -n ${bin:-} && -n ${src:-} && -n ${sver:-} ]] || die "bad lock line for $soname"
  [[ $bin =~ ^[a-z0-9][a-z0-9+.-]*$ ]] || die "bad package name '$bin' for $soname"
  [[ -f $docs/$bin/copyright ]] || die "no copyright file for $soname (package $bin): $docs/$bin/copyright"
  mkdir -p "$d/ubuntu/$bin"
  cp "$docs/$bin/copyright" "$d/ubuntu/$bin/copyright"
  # the common licences a copyright file points at (LGPL-2.1, GPL-2, ...) are copied too
  for c in $(grep -o 'common-licenses/[A-Za-z0-9.+-]*' "$docs/$bin/copyright" | cut -d/ -f2 | sed 's/[.]$//' | sort -u); do
    [[ -f $common/$c ]] || die "$bin ($soname) refers to common-licenses/$c, missing in $common"
    cp -L "$common/$c" "$d/common-licenses/$c"
  done
  echo "| $soname | $bin | $src | $sver |" >>"$d/ubuntu-libraries.md"
  n=$((n + 1))
  soname=
done <"$lock"
[[ $n -gt 0 ]] || die "lock $lock lists no libraries"

# The QEMU install's firmware notices (A1 stages it; the manifest lists share/edk2-licenses.txt).
if [[ -z ${QUINCE_NO_FIRMWARE:-} ]]; then
  fw=$(find "$stage" -name edk2-licenses.txt -not -path "$d/*" | head -n1)
  [[ -n $fw ]] || die "edk2-licenses.txt not found in the stage (the QEMU install's firmware notices)"
  mkdir -p "$d/firmware"; cp "$fw" "$d/firmware/edk2-licenses.txt"
fi

metas=()
if [[ -n ${QUINCE_CARGO_METADATA_JSON:-} ]]; then
  for j in $QUINCE_CARGO_METADATA_JSON; do metas+=("$(<"$j")"); done
else
  for m in ${QUINCE_CARGO_MANIFEST:?QUINCE_CARGO_MANIFEST or QUINCE_CARGO_METADATA_JSON needed}; do
    metas+=("$(cargo metadata --locked --format-version 1 --filter-platform x86_64-unknown-linux-gnu --manifest-path "$m")")
  done
fi
for m in "${metas[@]}"; do jq -r '.packages[] | "\(.name) \(.version) \(.license // "UNKNOWN")"' <<<"$m"; done | LC_ALL=C sort -u >"$d/rust-crates.txt"
[[ -s $d/rust-crates.txt ]] || die "no Rust crates listed"
u=$(grep -c ' UNKNOWN$' "$d/rust-crates.txt" || true)
[[ $u -eq 0 ]] || echo "copy-notices: warning: $u crate(s) with UNKNOWN licence in rust-crates.txt (release gate must review)" >&2

cat >"$d/GPL-SOURCES.txt" <<G
The corresponding source of the GPL and LGPL components in this release (QEMU and its patches, reims-vgpu,
metal2vulkan, the firmware sources, the Rust crates, the Ubuntu source packages of the bundled libraries,
and the AppImage runtime with the libfuse it links statically) is the release asset
Quince-$ver-gpl-sources.tar.xz:
https://github.com/xzZero/Quince/releases/download/v$ver/Quince-$ver-gpl-sources.tar.xz
packaging/source-map.txt inside it maps every shipped file to its source. The runtime sources (type2-runtime at
the pinned runtime build, libfuse and squashfuse as it links them) and the steps to rebuild the runtime and
relink libfuse are in its type2-runtime/ folder.
G
