#!/usr/bin/env bash
# P8 N1: stage the licence bundle. Usage: copy-notices.sh <stage> [version]
# Writes <stage>/usr/share/quince/licenses/. Fails, naming the library, if a bundled library's copyright file is missing.
# Environment: QUINCE_UBUNTU_LOCK (default packaging/ubuntu-sources.lock; lines "soname binpkg srcpkg version url sha256"),
#   QUINCE_DOC_DIR (default /usr/share/doc), QUINCE_CARGO_MANIFEST (Cargo.toml of the Rust build, e.g. reims-vgpu's),
#   QUINCE_CARGO_METADATA_JSON (a saved `cargo metadata` output; tests use it instead of running cargo).
set -euo pipefail
root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
stage=${1:?usage: copy-notices.sh <stage> [version]}
ver=${2:-${QUINCE_VERSION:?version missing}}
lock=${QUINCE_UBUNTU_LOCK:-$root/packaging/ubuntu-sources.lock}
docs=${QUINCE_DOC_DIR:-/usr/share/doc}
die() { echo "copy-notices: $*" >&2; exit 1; }
[[ -f $lock ]] || die "lock $lock missing"
d=$stage/usr/share/quince/licenses
mkdir -p "$d/ubuntu"
cp "$root/LICENSE" "$root/NOTICE" "$root/THIRD_PARTY_NOTICES.md" "$d/"
cp -r "$root/LICENSES" "$d/"

printf '| Library | Ubuntu package | Source package | Version |\n| --- | --- | --- | --- |\n' >"$d/ubuntu-libraries.md"
while read -r soname bin src sver _; do
  [[ -z $soname || $soname == \#* ]] && continue
  [[ -n ${bin:-} && -n ${src:-} && -n ${sver:-} ]] || die "bad lock line for $soname"
  [[ -f $docs/$bin/copyright ]] || die "no copyright file for $soname (package $bin): $docs/$bin/copyright"
  mkdir -p "$d/ubuntu/$bin"
  cp "$docs/$bin/copyright" "$d/ubuntu/$bin/copyright"
  echo "| $soname | $bin | $src | $sver |" >>"$d/ubuntu-libraries.md"
done <"$lock"

if [[ -n ${QUINCE_CARGO_METADATA_JSON:-} ]]; then meta=$(<"$QUINCE_CARGO_METADATA_JSON")
else meta=$(cargo metadata --locked --format-version 1 --filter-platform x86_64-unknown-linux-gnu \
  --manifest-path "${QUINCE_CARGO_MANIFEST:?QUINCE_CARGO_MANIFEST or QUINCE_CARGO_METADATA_JSON needed}"); fi
jq -r '.packages[] | "\(.name) \(.version) \(.license // "UNKNOWN")"' <<<"$meta" | LC_ALL=C sort >"$d/rust-crates.txt"

cat >"$d/GPL-SOURCES.txt" <<G
The corresponding source of the GPL and LGPL components in this release (QEMU and its patches, reims-vgpu,
metal2vulkan, the firmware sources, the Rust crates, the Ubuntu source packages of the bundled libraries)
is the release asset Quince-$ver-gpl-sources.tar.xz:
https://github.com/xzZero/Quince/releases/download/v$ver/Quince-$ver-gpl-sources.tar.xz
packaging/source-map.txt inside it maps every shipped file to its source.
G
