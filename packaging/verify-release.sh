#!/usr/bin/env bash
# Verifies a downloaded draft release (P8 V1; WSMac's verify-release.ps1 on Linux). Decision 8: no signing, SHA256SUMS only.
#   packaging/verify-release.sh --dir <asset folder> --tag v<version>
# Run from a checkout of the release commit: the pins (manifest, patches, lock, runtime hash) come from the repo.
# Prints PASS <name> or FAIL <name> with reasons (never a secret's match); any FAIL exits 1, bad usage 2.
# Test hook: QUINCE_VERIFY_EXTRACTED=1 skips --appimage-extract and reads the tree at <dir>.extracted; the
# "AppImage" is then taken to be the runtime in whole.
set -uo pipefail
here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
root=$(cd "$here/.." && pwd)
dir= tag=
while (( $# )); do
  case $1 in
    --dir) dir=${2:?}; shift 2 ;;
    --tag) tag=${2:?}; shift 2 ;;
    *) dir= ; break ;;
  esac
done
usage() { echo "usage: verify-release.sh --dir <asset folder> --tag v<version>" >&2; exit 2; }
[[ -n $dir && -d $dir && $tag =~ ^v[0-9][0-9A-Za-z.+-]*$ ]] || usage
dir=${dir%/}
v=${tag#v}
app=Quince-$v-x86_64.AppImage bun=Quince-$v-gpl-sources.tar.xz sums=SHA256SUMS-$v.txt
base=${TMPDIR:-$HOME/Working_2/.quince-dev/tmp}
mkdir -p "$base" && work=$(mktemp -d "$base/verify.XXXXXX") || { echo "verify-release: no temp dir" >&2; exit 2; }
trap 'rm -rf "$work"' EXIT
rc=0
reasons=()
no() { reasons+=("$*"); }
done_check() { # NAME: print the verdict for the reasons collected, then reset them
  if (( ${#reasons[@]} )); then echo "FAIL $1"; printf '  %s\n' "${reasons[@]}"; rc=1; else echo "PASS $1"; fi
  reasons=()
}
h() { sha256sum -- "$1" | cut -d' ' -f1; }
have_tree=1 tree=
# ELF files of the tree (magic bytes), NUL-separated reading into an array.
elfs=()
is_elf() { [[ $(head -c4 -- "$1" 2>/dev/null | od -An -tx1 | tr -d ' \n') == 7f454c46 ]]; }

# --- checksums
check_checksums() {
  local f n s line cnt=0 seen=() want=("$app" "$bun")
  [[ -f $dir/$sums && ! -L $dir/$sums ]] || { no "$sums is missing"; return; }
  while IFS= read -r line || [[ -n $line ]]; do
    if [[ ! $line =~ ^([0-9a-f]{64})\ \ ([^[:cntrl:]]+)$ ]]; then no "$sums: malformed line"; continue; fi
    s=${BASH_REMATCH[1]} n=${BASH_REMATCH[2]}
    if [[ $n == */* || $n == *..* ]]; then no "$sums: path in name '$n'"; continue; fi
    if [[ $n != "$app" && $n != "$bun" ]]; then no "$sums: lists unexpected '$n'"; continue; fi
    if [[ " ${seen[*]:-} " == *" $n "* ]]; then no "$sums: '$n' listed twice"; continue; fi
    seen+=("$n"); cnt=$((cnt + 1))
    [[ -f $dir/$n && ! -L $dir/$n ]] || { no "$n is missing"; continue; }
    [[ $(h "$dir/$n") == "$s" ]] || no "$n: SHA-256 differs from $sums"
  done <"$dir/$sums"
  for n in "${want[@]}"; do [[ " ${seen[*]:-} " == *" $n "* ]] || no "$sums does not list $n"; done
  while IFS= read -r -d '' f; do
    n=${f##*/}
    [[ $n == "$app" || $n == "$bun" || $n == "$sums" ]] || no "unexpected asset $n"
  done < <(find "$dir" -mindepth 1 -print0)
}
check_checksums; done_check checksums

# --- the unpacked AppImage
if [[ -n ${QUINCE_VERIFY_EXTRACTED:-} ]]; then
  tree=$dir.extracted; rtlen=$(wc -c <"$dir/$app" 2>/dev/null || echo 0)
  [[ -d $tree ]] || { no "no extracted tree at $tree"; have_tree=0; }
else
  if [[ -f $dir/$app ]]; then
    mkdir "$work/x" && cp -- "$dir/$app" "$work/x/app" && chmod +x "$work/x/app"
    if ( cd "$work/x" && ./app --appimage-extract >/dev/null 2>&1 ) && [[ -d $work/x/squashfs-root ]]; then
      tree=$work/x/squashfs-root; rtlen=$(cd "$work/x" && ./app --appimage-offset 2>/dev/null || echo 0)
    else no "$app does not extract (--appimage-extract)"; have_tree=0; fi
  else no "$app is missing"; have_tree=0; fi
fi
if (( have_tree )); then
  [[ -d $tree/usr && ! -L $tree ]] || { no "extracted tree has no usr/"; have_tree=0; }
fi
if (( have_tree )); then
  # only the runtime without lib/ is the gated tree; lib/ holds the Ubuntu libraries
  rt=$tree/usr/lib/quince/runtime
  if [[ -d $rt ]]; then
    mkdir "$work/gate" && ( cd "$rt" && find . -mindepth 1 -maxdepth 1 ! -name lib -exec cp -a -- {} "$work/gate/" \; )
    out=$("$root/packaging/qemu-gate.sh" --dir "$work/gate" 2>&1) || no "qemu-gate: ${out//$'\n'/; }"
  else no "usr/lib/quince/runtime is missing"; fi
  while IFS= read -r -d '' f; do is_elf "$f" && elfs+=("$f"); done < <(find "$tree" -type f -print0)
fi
done_check package

# --- update information: the .upd_info section of the runtime is empty or all zero
upd_info() { # FILE: reasons if it has update information
  local f=$1 dump
  readelf -S "$f" 2>/dev/null | grep -q '[.]upd_info' || return 0
  dump=$(readelf -x .upd_info "$f" 2>/dev/null | grep -E '^ +0x' | cut -c14-48 | tr -d ' ')
  [[ -z ${dump//0/} ]] || no "$app has update information (.upd_info)"
}

# --- runtime
check_runtime() {
  local pin
  pin=$(sed -n 's/^RUNTIME_SHA256=\([0-9a-f]\{64\}\)$/\1/p' "$root/packaging/build-appimage.sh" 2>/dev/null | head -1)
  [[ -n $pin ]] || { no "no pinned runtime SHA-256 (RUNTIME_SHA256 in packaging/build-appimage.sh)"; return; }
  (( have_tree )) || { no "no runtime to check"; return; }
  [[ ${rtlen:-0} =~ ^[0-9]+$ && $rtlen -gt 0 ]] || { no "runtime size unknown"; return; }
  [[ $(head -c "$rtlen" -- "$dir/$app" | sha256sum | cut -d' ' -f1) == "$pin" ]] || no "the runtime of $app is not the pinned type2-runtime"
  head -c "$rtlen" -- "$dir/$app" >"$work/runtime"
  upd_info "$work/runtime"
}
check_runtime; done_check runtime

# --- GPL source bundle
check_bundle() {
  local b=$work/bundle p n r s srcpkg sver lib soname found e m
  [[ -f $dir/$bun ]] || { no "$bun is missing"; return; }
  while IFS= read -r e; do
    [[ $e == /* || $e == ../* || $e == */../* || $e == .. ]] && { no "bundle entry '$e' escapes its directory"; return; }
  done < <(tar -tJf "$dir/$bun" 2>/dev/null)
  mkdir "$b" && tar -xJf "$dir/$bun" -C "$b" --no-same-owner 2>/dev/null || { no "$bun does not unpack"; return; }
  [[ -z $(find "$b" ! -type f ! -type d -print -quit) ]] || no "bundle holds a link or special file"
  for n in qemu-subprojects.tar.xz cargo-vendor.tar.xz source-map.txt SOURCES.txt SHA256SUMS; do [[ -f $b/$n ]] || no "bundle lacks $n"; done
  # pinned archives: the four repo revisions and WSMac's firmware submodules
  for r in $(sed -n 's/^[A-Z0-9_]*_REV=\([0-9a-f]\{7\}\)[0-9a-f]*$/\1/p' "$root/scripts/reims-pins.env") \
           b52ca86 4bd064d 8ca302e 2970e56; do # shortcut: ROM pins are copied from the plan, move to reims-pins.env when G1 pins them
    compgen -G "$b/archives/*$r*" >/dev/null || no "bundle has no archive for pinned revision $r"
  done
  # exactly the manifest's patches, byte for byte
  local want have
  want=$(jq -r '.patches[]?.name' "$root/packaging/qemu-manifest.json" | sort)
  have=$(find "$b/patches" -mindepth 1 -printf '%f\n' 2>/dev/null | sort)
  [[ -n $want && $want == "$have" ]] || no "bundle patches/ differs from the manifest's patch list"
  while IFS=' ' read -r n s; do
    [[ -f $b/patches/$n && $(h "$b/patches/$n") == "$s" ]] || no "bundle patch $n differs from the manifest"
  done < <(jq -r '.patches[]? | "\(.name) \(.sha256)"' "$root/packaging/qemu-manifest.json")
  # Ubuntu sources of every bundled library
  (( have_tree )) || { no "no tree to list the bundled libraries"; return; }
  while IFS= read -r -d '' lib; do
    n=${lib##*/}; found=
    while read -r soname _ srcpkg sver _; do
      [[ -n ${soname:-} && $soname != \#* ]] || continue
      [[ $n == "$soname" || $n == "$soname".* ]] || continue
      found=1; sver=${sver#*:}
      compgen -G "$b/ubuntu-sources/${srcpkg}_${sver}*.dsc" >/dev/null || no "bundle lacks the Ubuntu source ${srcpkg}_$sver for $n"
    done <"$root/packaging/ubuntu-sources.lock"
    [[ -n $found ]] || no "no ubuntu-sources.lock entry for the bundled library $n"
  done < <(find "$tree/usr/lib/quince/runtime/lib" \( -type f -o -type l \) -name '*.so*' -print0 2>/dev/null)
}
check_bundle; done_check "GPL source bundle"

# --- secrets: names the file and the pattern, never the match
check_secrets() {
  local f label pat
  (( have_tree )) || { no "no tree to scan"; return; }
  while IFS= read -r -d '' f; do no "${f#"$tree"/}: file name is a credential store"; done \
    < <(find "$tree" \( -name api-token -o -name known_hosts -o -name .quince-dev \) -print0)
  while IFS='|' read -r label pat; do
    while IFS= read -r -d '' f; do no "${f#"$tree"/}: $label"; done < <(grep -rlaZE -e "$pat" "$tree" 2>/dev/null)
  done <<'PATTERNS'
private key|-----BEGIN [A-Z ]*PRIVATE KEY-----
token|(ghp_|gho_|ghs_|github_pat_)[A-Za-z0-9_]{20,}|AKIA[0-9A-Z]{16}|xox[abprs]-[0-9A-Za-z-]{10,}
api-token|api-token
known_hosts|known_hosts
.quince-dev path|[.]quince-dev
/home/ path|/home/
PATTERNS
}
check_secrets; done_check secrets

# --- version
check_version() {
  local cm out
  cm=$(sed -n 's/^project(Quince VERSION \([0-9][0-9.]*\).*/\1/p' "$root/CMakeLists.txt" | head -1)
  [[ -n $cm ]] || { no "no project version in CMakeLists.txt"; return; }
  [[ $v == "$cm" || $v == "$cm"[-+]* ]] || no "version $v does not start with the CMake version $cm"
  (( have_tree )) && [[ -x $tree/usr/bin/quince ]] || { no "usr/bin/quince is missing"; return; }
  out=$(QUINCE_ROOT=$work "$tree/usr/bin/quince" --version 2>&1) || no "quince --version failed"
  [[ $out == "$v" || $out == *" $v" ]] || no "quince --version does not print $v"
}
check_version; done_check version

# --- notices
check_notices() {
  local l=$tree/usr/share/quince/licenses n bin
  (( have_tree )) || { no "no tree"; return; }
  for n in LICENSE NOTICE THIRD_PARTY_NOTICES.md GPL-SOURCES.txt rust-crates.txt; do [[ -s $l/$n ]] || no "licenses/$n is missing"; done
  while read -r _ bin _; do
    [[ -n ${bin:-} && $bin != \#* ]] || continue
    [[ -s $l/ubuntu/$bin/copyright ]] || no "no copyright file for the bundled package $bin"
  done <"$root/packaging/ubuntu-sources.lock"
}
check_notices; done_check notices

# --- glibc: nothing needs a symbol version above 2.39
check_glibc() {
  local f g
  (( have_tree )) || { no "no tree"; return; }
  for f in "${elfs[@]}"; do
    while IFS= read -r g; do
      [[ $(printf '%s\n' 2.39 "${g#GLIBC_}" | sort -V | tail -1) == 2.39 ]] || no "${f#"$tree"/}: needs $g"
    done < <(grep -aoE 'GLIBC_[0-9]+([.][0-9]+)+' -- "$f" | sort -uV)
  done
}
check_glibc; done_check glibc

# --- no updater
check_updater() {
  local f
  while IFS= read -r -d '' f; do no "update asset ${f##*/}"; done < <(find "$dir" -mindepth 1 -iname '*.zsync' -print0)
  (( have_tree )) || { no "no tree"; return; }
  [[ -f $work/runtime ]] && upd_info "$work/runtime"
  for f in "${elfs[@]}"; do
    grep -aqiE 'releases/latest|AppImageUpdate|gh-releases-zsync' -- "$f" && no "${f#"$tree"/}: update URL string"
  done
}
check_updater; done_check "no updater"
exit "$rc"
