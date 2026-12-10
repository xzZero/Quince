#!/usr/bin/env bash
# Installs exactly the MSYS2 CLANG64 packages in scripts/msys2-clang64.lock (L-808): each file is
# downloaded from repo.msys2.org, checked against its SHA-256 and installed with pacman -U. It
# fails if any other CLANG64 package ends up installed, so the QEMU build cannot pick up a newer
# compiler or library than the pinned set. Used by .github/actions/build-qemu-reims on the
# runner; it changes the MSYS2 install it runs in. Run in MSYS2 (any environment).
set -euo pipefail

die() { echo "install-msys2-pinned: $*" >&2; exit 1; }

REPO="$(cd "$(dirname "$0")/.." && pwd)"
LOCK="$REPO/scripts/msys2-clang64.lock"
MIRROR="${MSYS2_MIRROR:-https://repo.msys2.org/mingw/clang64}"
DL="${PKG_DIR:-$REPO/build/msys2-pkgs}"

mkdir -p "$DL"
grep -v '^#' "$LOCK" | sed 's/\r$//' | grep . >"$DL/SHA256SUMS"
while read -r _ file; do
  [[ $file =~ ^mingw-w64-clang-x86_64-[A-Za-z0-9._+~-]+-any\.pkg\.tar\.zst$ ]] || die "bad lock entry: $file"
  [[ -f $DL/$file ]] || curl -fsSL --retry 3 -o "$DL/$file" "$MIRROR/$file" || die "download failed: $file"
done <"$DL/SHA256SUMS"
(cd "$DL" && sha256sum -c --quiet SHA256SUMS) || die "SHA-256 mismatch (see above)"

mapfile -t files < <(awk '{ print "'"$DL"'/" $2 }' "$DL/SHA256SUMS")
pacman -U --noconfirm --needed "${files[@]}"

# Installed CLANG64 packages must equal the lock, name and version (MSYS2 writes an epoch as ~
# in both).
want=$(awk '{ sub(/-any\.pkg\.tar\.zst$/, "", $2); print $2 }' "$DL/SHA256SUMS" | sort)
have=$(pacman -Q | awk '$1 ~ /^mingw-w64-clang-x86_64-/ { print $1 "-" $2 }' | sort)
[[ $want == "$have" ]] || { diff <(echo "$want") <(echo "$have") >&2 || true; die "installed CLANG64 packages differ from the lock"; }
echo "install-msys2-pinned: $(wc -l <"$DL/SHA256SUMS") CLANG64 packages as locked"
