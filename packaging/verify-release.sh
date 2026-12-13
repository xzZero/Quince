#!/usr/bin/env bash
# Verifies a downloaded draft release (P8 V1; WSMac's verify-release.ps1 on Linux). SHA256SUMS, and the owner's
# SHA256SUMS-<v>.txt.asc when it is already uploaded (D-7; the updater installs only signed releases).
#   packaging/verify-release.sh --dir <asset folder> --tag v<version> --excludelist <AppImage project excludelist>
# The excludelist is pkg2appimage's (build-appimage.sh pins its SHA-256 and names the URL); with excludelist.local
# it says which libraries the host must provide.
# Run from a checkout of the release commit: the pins (manifest, patches, lock, runtime hash) come from the repo.
# Prints PASS <name> or FAIL <name> with reasons (never a secret's match); any FAIL exits 1, bad usage 2.
# Test hook: QUINCE_VERIFY_EXTRACTED=1 skips --appimage-extract and reads the tree at <dir>.extracted; the
# "AppImage" is then taken to be the runtime in whole.
set -uo pipefail
here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
root=$(cd "$here/.." && pwd)
dir= tag= exl=
usage() { echo "usage: verify-release.sh --dir <asset folder> --tag v<version> --excludelist <file>" >&2; exit 2; }
while (( $# )); do
  case $1 in
    --dir) [[ $# -ge 2 ]] || usage; dir=$2; shift 2 ;;
    --tag) [[ $# -ge 2 ]] || usage; tag=$2; shift 2 ;;
    --excludelist) [[ $# -ge 2 ]] || usage; exl=$2; shift 2 ;;
    *) dir= ; break ;;
  esac
done
[[ -n $dir && -d $dir && $tag =~ ^v[0-9][0-9A-Za-z.+-]*$ ]] || usage
dir=${dir%/}
v=${tag#v}
app=Quince-$v-x86_64.AppImage bun=Quince-$v-gpl-sources.tar.xz sums=SHA256SUMS-$v.txt
work=$(mktemp -d "${RUNNER_TEMP:-${TMPDIR:-/tmp}}/verify.XXXXXX") || { echo "verify-release: no temp dir" >&2; exit 2; }
trap 'rm -rf "$work"' EXIT
rc=0
reasons=()
no() { reasons+=("$*"); }
done_check() { # NAME: print the verdict for the reasons collected, then reset them
  if (( ${#reasons[@]} )); then echo "FAIL $1"; printf "  %s\n" "${reasons[@]}" | tr -d "\000-\010\013-\037\177"; rc=1; else echo "PASS $1"; fi
  reasons=()
}
h() { sha256sum -- "$1" | cut -d' ' -f1; }
missing=()
for x in readelf jq tar xz sha256sum od find grep sort gpg gpgv; do command -v "$x" >/dev/null || missing+=("$x"); done
if (( ${#missing[@]} )); then echo "FAIL tools"; echo "  missing: ${missing[*]}"; exit 1; fi
# ubuntu-sources.lock lines: "soname binpkg srcpkg version url sha256" (sha256 = of the .dsc). Missing, empty or malformed fails closed.
lk_so=() lk_bin=() lk_src=() lk_ver=() lk_sha=() lock_err=
load_lock() {
  local f=$root/packaging/ubuntu-sources.lock so bin src ver url sha extra
  [[ -f $f ]] || { lock_err="packaging/ubuntu-sources.lock is missing"; return; }
  while read -r so bin src ver url sha extra || [[ -n ${so:-} ]]; do
    [[ -n ${so:-} && $so != \#* ]] || continue
    if [[ -z ${sha:-} || -n ${extra:-} || ! $sha =~ ^[0-9a-f]{64}$ || ! $so =~ ^[A-Za-z0-9+._-]+$ || ! $bin =~ ^[a-z0-9][a-z0-9+.-]*$ ||
          ! $src =~ ^[a-z0-9][a-z0-9+.-]*$ || ! $ver =~ ^([0-9]+:)?[0-9][A-Za-z0-9.+~-]*$ ]]; then lock_err="ubuntu-sources.lock has a malformed line for ${so:-?}"; return; fi
    lk_so+=("$so"); lk_bin+=("$bin"); lk_src+=("$src"); lk_ver+=("${ver#*:}"); lk_sha+=("$sha")
  done <"$f"
  (( ${#lk_so[@]} )) || lock_err="ubuntu-sources.lock has no entries"
}
load_lock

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
    [[ $n == "$app" || $n == "$bun" || $n == "$sums" || $n == "$sums.asc" ]] || no "unexpected asset $n"
  done < <(find "$dir" -mindepth 1 -print0)
  # The owner's signature, when uploaded, must verify against this checkout's release key (the key the AppImage
  # builds in): the updater refuses a release whose .asc does not.
  if [[ -e $dir/$sums.asc || -L $dir/$sums.asc ]]; then
    local key=$root/packaging/release-key.asc
    if [[ ! -f $dir/$sums.asc || -L $dir/$sums.asc ]]; then no "$sums.asc is not a regular file"
    elif [[ ! -s $key ]]; then no "packaging/release-key.asc is missing: $sums.asc cannot be checked"
    elif ! gpg --batch --dearmor <"$key" >"$work/release-key.gpg" 2>/dev/null; then no "packaging/release-key.asc cannot be read"
    elif ! gpgv --keyring "$work/release-key.gpg" "$dir/$sums.asc" "$dir/$sums" >/dev/null 2>&1; then
      no "$sums.asc: the signature does not verify against packaging/release-key.asc"
    fi
  fi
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

# --- layout: AppRun parses; modes and links stay safe; every runtime ELF's libraries are bundled or host
# prerequisites (both excludelists); every runtime/bin ELF that loads bundled libraries has its wrapper (A1).
check_layout() {
  local f n p real pin wrap rt=$tree/usr/lib/quince/runtime excl=() bundled
  (( have_tree )) || { no "no tree"; return; }
  [[ -f $tree/AppRun ]] && bash -n "$tree/AppRun" 2>/dev/null || no "AppRun is missing or does not parse (bash -n)"
  while IFS= read -r -d '' f; do no "${f#"$tree"/}: setuid, setgid or world-writable"; done \
    < <(find "$tree" ! -type l \( -perm /6000 -o -perm -0002 \) -print0)
  real=$(realpath "$tree")
  while IFS= read -r -d '' f; do
    case $(realpath -m -- "$f") in "$real"/*) ;; *) no "${f#"$tree"/}: symlink leaves the tree" ;; esac
  done < <(find "$tree" -type l -print0)
  pin=$(sed -n 's/^EXCLUDELIST_SHA256=\([0-9a-f]\{64\}\)$/\1/p' "$root/packaging/build-appimage.sh" 2>/dev/null)
  [[ -n $exl ]] || { no "--excludelist not given: the host libraries cannot be checked"; return; }
  [[ -f $exl && -n $pin && $(h "$exl") == "$pin" ]] || { no "the excludelist is not the one build-appimage.sh pins (EXCLUDELIST_SHA256)"; return; }
  while read -r n _; do [[ -z $n || $n == \#* ]] || excl+=("$n"); done < <(cat "$exl" "$root/packaging/appimage/excludelist.local" 2>/dev/null)
  excluded() { local x; for x in "${excl[@]}"; do [[ $1 == $x ]] && return 0; done; return 1; }   # excludelist.local holds globs
  needed() { readelf -d -- "$1" 2>/dev/null | sed -n 's/.*(NEEDED).*\[\(.*\)\]/\1/p'; }
  for f in "${elfs[@]}"; do
    p=${f#"$tree"/}
    case $p in usr/lib/quince/runtime/bin/*|usr/lib/quince/runtime/lib/*) ;; usr/bin/*) ;; *) continue ;; esac
    bundled=
    for n in $(needed "$f"); do
      if [[ $p != usr/bin/* && -e $rt/lib/$n ]]; then bundled=1
      elif ! excluded "$n"; then no "$p needs $n: neither bundled nor in an excludelist"; fi
    done
    [[ $p == usr/lib/quince/runtime/bin/* ]] || continue
    n=${p##*/}
    [[ -n $bundled || $n == qemu-* ]] || continue
    wrap=$tree/usr/lib/quince/bin/$n
    [[ -f $wrap && -x $wrap ]] || { no "$p loads bundled libraries but usr/lib/quince/bin/$n (its wrapper) is missing"; continue; }
    grep -qxF "exec \"\$here/../runtime/bin/$n\" \"\$@\"" "$wrap" || no "usr/lib/quince/bin/$n does not exec ../runtime/bin/$n"
  done
}
check_layout; done_check layout

# --- update information: the .upd_info section of the runtime is empty or all zero
upd_info() { # FILE: reasons if it has update information
  local f=$1 dump
  readelf -S "$f" 2>/dev/null | grep -q '[.]upd_info' || return 0
  dump=$(readelf -x .upd_info "$f" 2>/dev/null | grep -E '^ +0x' | cut -c14-48 | tr -d ' \n')
  [[ -z ${dump//0/} ]] || no "$app has update information (.upd_info)"
}

# --- runtime
check_runtime() {
  local pin
  # Contract with A1: packaging/build-appimage.sh holds exactly one line  RUNTIME_SHA256=<64 lowercase hex>
  # (leading blanks, `export `, single or double quotes and a trailing # comment are tolerated).
  local pins
  mapfile -t pins < <(sed -nE 's/^[[:space:]]*(export[[:space:]]+)?RUNTIME_SHA256=["'"'"']?([0-9a-f]{64})["'"'"']?[[:space:]]*(#.*)?$/\2/p' "$root/packaging/build-appimage.sh" 2>/dev/null | sort -u)
  (( ${#pins[@]} == 1 )) || { no "packaging/build-appimage.sh must hold exactly one RUNTIME_SHA256=<64 hex> line (found ${#pins[@]} distinct)"; return; }
  pin=${pins[0]}
  (( have_tree )) || { no "no runtime to check"; return; }
  [[ ${rtlen:-0} =~ ^[0-9]+$ && $rtlen -gt 0 ]] || { no "runtime size unknown"; return; }
  head -c "$rtlen" -- "$dir/$app" >"$work/runtime"
  # appimagetool writes the image's MD5 into the runtime's .digest_md5 section: zero it before comparing with the pin.
  local off size
  read -r off size < <(readelf -S -W "$work/runtime" 2>/dev/null | sed -nE 's/.*[.]digest_md5 +[A-Z]+ +[0-9a-f]+ +([0-9a-f]+) +([0-9a-f]+) .*/\1 \2/p')
  [[ -z ${off:-} ]] || head -c $((16#$size)) /dev/zero | dd of="$work/runtime" bs=1 seek=$((16#$off)) conv=notrunc status=none
  [[ $(sha256sum <"$work/runtime" | cut -d' ' -f1) == "$pin" ]] || no "the runtime of $app is not the pinned type2-runtime"
  upd_info "$work/runtime"
}
check_runtime; done_check runtime

# --- GPL source bundle
check_bundle() {
  local b=$work/bundle n r s lib found e line
  [[ -f $dir/$bun ]] || { no "$bun is missing"; return; }
  while IFS= read -r e; do
    [[ $e == /* || $e == ../* || $e == */../* || $e == .. ]] && { no "bundle entry '$e' escapes its directory"; return; }
  done < <(tar -tJf "$dir/$bun" 2>/dev/null)
  # links and special files are refused before anything is unpacked
  [[ -z $(tar -tvJf "$dir/$bun" 2>/dev/null | grep -v '^[-d]' | head -1) ]] || { no "bundle holds a link or special file"; return; }
  mkdir "$b" && tar -xJf "$dir/$bun" -C "$b" --no-same-owner 2>/dev/null || { no "$bun does not unpack"; return; }
  [[ -z $(find "$b" ! -type f ! -type d -print -quit) ]] || no "bundle holds a link or special file"
  for n in qemu-subprojects.tar.xz cargo-vendor.tar.xz source-map.txt SOURCES.txt SHA256SUMS; do [[ -f $b/$n ]] || no "bundle lacks $n"; done
  # a partial bundle (make-source-bundle.sh QUINCE_BUNDLE_PARTIAL=1) is never a release; the runtime sources and build script must be in
  [[ ! -e $b/PARTIAL ]] || no "bundle is marked PARTIAL: $(head -c 200 "$b/PARTIAL" 2>/dev/null)"
  for n in build/packaging/build-appimage.sh type2-runtime/REBUILD.txt; do [[ -f $b/$n ]] || no "bundle lacks $n"; done
  for n in type2-runtime-*.tar.gz fuse-*.tar.xz squashfuse-*.tar.gz; do compgen -G "$b/type2-runtime/$n" >/dev/null || no "bundle lacks type2-runtime/$n"; done
  # pinned archives: the four repo revisions and WSMac's firmware submodules
  local revs
  mapfile -t revs < <(sed -n 's/^[A-Z0-9_]*_REV=\([0-9a-f]\{7\}\)[0-9a-f]*$/\1/p' "$root/scripts/reims-pins.env" 2>/dev/null)
  (( ${#revs[@]} == 4 )) || no "scripts/reims-pins.env: read ${#revs[@]} revisions, want 4"
  for r in "${revs[@]}" b52ca86 4bd064d 8ca302e 2970e56 8cf17aa e230f47 cfff805; do # shortcut: ROM pins are copied from make-source-bundle.sh, move to reims-pins.env when both read one table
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
  # Ubuntu sources of every bundled library: the exact <src>_<ver>.dsc (sha256 from the lock), and every
  # file its Checksums-Sha256 lists (orig and debian tarballs), each present with the listed hash.
  (( have_tree )) || { no "no tree to list the bundled libraries"; return; }
  [[ -z $lock_err ]] || { no "$lock_err"; return; }
  local nlibs=0 i dsc u hh sz fn inblk nfiles
  declare -A done_src=()
  while IFS= read -r -d '' lib; do
    n=${lib##*/}; found=; nlibs=$((nlibs + 1))
    for i in "${!lk_so[@]}"; do
      [[ $n == "${lk_so[i]}" || $n == "${lk_so[i]}".* ]] || continue
      found=1; u=${lk_src[i]}_${lk_ver[i]}
      [[ -z ${done_src[$u]:-} ]] || continue
      done_src[$u]=1; dsc=$b/ubuntu-sources/$u.dsc
      if [[ ! -f $dsc ]]; then no "bundle lacks the Ubuntu source $u.dsc (for $n)"; continue; fi
      [[ $(h "$dsc") == "${lk_sha[i]}" ]] || { no "$u.dsc: SHA-256 differs from ubuntu-sources.lock"; continue; }
      inblk= nfiles=0
      while IFS= read -r line || [[ -n $line ]]; do
        if [[ $line == Checksums-Sha256:* ]]; then inblk=1; continue; fi
        [[ -n $inblk ]] || continue
        [[ $line == " "* ]] || { inblk=; continue; }
        read -r hh sz fn <<<"$line"
        if [[ ! $hh =~ ^[0-9a-f]{64}$ || ! $fn =~ ^[A-Za-z0-9+._~-]+$ ]]; then no "$u.dsc: malformed Checksums-Sha256 entry"; continue; fi
        nfiles=$((nfiles + 1))
        [[ -f $b/ubuntu-sources/$fn && $(h "$b/ubuntu-sources/$fn") == "$hh" ]] || no "$u: $fn is missing from the bundle or its SHA-256 differs from the .dsc"
      done <"$dsc"
      (( nfiles )) || no "$u.dsc lists no Checksums-Sha256 files"
    done
    [[ -n $found ]] || no "no ubuntu-sources.lock entry for the bundled library $n"
  done < <(find "$tree/usr/lib/quince/runtime/lib" \( -type f -o -type l \) -name '*.so*' -print0 2>/dev/null)
  (( nlibs )) || no "no bundled libraries under usr/lib/quince/runtime/lib"
}
check_bundle; done_check "GPL source bundle"

# --- secrets: names the file and the pattern, never the match
# File names (api-token, known_hosts, .quince-dev): checked everywhere in the tree. Content, by path:
#   usr/lib/quince/runtime/lib/**  no content check (unmodified third-party Ubuntu libraries)
#   usr/lib/quince/runtime/bin/**  token, api-token value, known_hosts line and .quince-dev only (no /home/, no PEM header)
#   usr/lib/quince/runtime/share/qemu/**  no /home/ check: upstream firmware blobs built by others (pinned by the
#                                  QEMU manifest, sources in the GPL bundle); every other check reads them
#   everything else                all content checks (Quince's own ELFs, scripts, notices)
check_secrets() {
  local f label pat scope rt=$tree/usr/lib/quince/runtime
  (( have_tree )) || { no "no tree to scan"; return; }
  # Real secret material only. Never literal names such as api-token or known_hosts: Quince's own binaries contain those strings.
  while IFS= read -r -d '' f; do no "${f#"$tree"/}: file name is a credential store"; done \
    < <(find "$tree" \( -name api-token -o -name known_hosts -o -name .quince-dev \) -print0)
  # Content scope: runtime/lib holds unmodified Ubuntu libraries (libgtk-4 embeds a /home/ path, libgnutls the PEM header
  # strings it parses), so no content check reads it. runtime/bin holds QEMU and reims, whose paths B2 remaps and
  # whose PEM/TLS code carries the header strings, so /home/ and PEM skip it; token shapes still read it.
  while IFS='|' read -r scope label pat; do
    local prune=(! -path "$rt/lib/*"); [[ $scope == own || $scope == home ]] && prune+=(! -path "$rt/bin/*")
    [[ $scope == home ]] && prune+=(! -path "$rt/share/qemu/*")
    while IFS= read -r -d '' f; do no "${f#"$tree"/}: $label"; done \
      < <(find "$tree" -type f "${prune[@]}" -exec grep -laZE -e "$pat" {} + 2>/dev/null)
  done <<'PATTERNS'
own|private key|-----BEGIN [A-Z ]*PRIVATE KEY-----
all|token|(ghp_|gho_|ghs_|github_pat_)[A-Za-z0-9_]{20,}|AKIA[0-9A-Z]{16}|xox[abprs]-[0-9A-Za-z-]{10,}
all|api-token value|api-token[]"' ]*[=:][ "']*[A-Za-z0-9+/_=-]{32,}
all|known_hosts line|(^|[[:space:]])(ssh-(rsa|ed25519)|ecdsa-sha2-nistp[0-9]+) AAAA[A-Za-z0-9+/=]{40,}
all|.quince-dev path|[.]quince-dev
home|/home/ path|/home/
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
  # The first line is this binary's; a second (quinced: ...) is whatever service runs on this host.
  [[ ${out%%$'\n'*} == "Quince version: $v" ]] || no "quince --version does not print $v on its first line"
}
check_version; done_check version

# --- notices
check_notices() {
  local l=$tree/usr/share/quince/licenses n bin
  (( have_tree )) || { no "no tree"; return; }
  for n in LICENSE NOTICE THIRD_PARTY_NOTICES.md GPL-SOURCES.txt rust-crates.txt; do [[ -s $l/$n ]] || no "licenses/$n is missing"; done
  [[ -z $lock_err ]] || { no "$lock_err"; return; }
  for bin in "${lk_bin[@]}"; do
    [[ -s $l/ubuntu/$bin/copyright ]] || no "no copyright file for the bundled package $bin"
  done
}
check_notices; done_check notices

# --- glibc: nothing needs a symbol version above 2.39, nor libstdc++ above GLIBCXX_3.4.32 (Ubuntu 24.04's floor)
check_glibc() {
  local f g
  (( have_tree )) || { no "no tree"; return; }
  for f in "${elfs[@]}"; do
    while IFS= read -r g; do
      [[ $(printf '%s\n' 2.39 "${g#GLIBC_}" | sort -V | tail -1) == 2.39 ]] || no "${f#"$tree"/}: needs $g"
    done < <(grep -aoE 'GLIBC_[0-9]+([.][0-9]+)+' -- "$f" | sort -uV)
    while IFS= read -r g; do
      [[ $(printf '%s\n' 3.4.32 "${g#GLIBCXX_}" | sort -V | tail -1) == 3.4.32 ]] || no "${f#"$tree"/}: needs $g"
    done < <(grep -aoE 'GLIBCXX_[0-9]+([.][0-9]+)+' -- "$f" | sort -uV)
  done
}
check_glibc; done_check glibc

# --- updater (auto-update, 0.3.0): no zsync or AppImage update information; the keyring gpgv uses holds exactly the
# release key; every release URL in Quince's own files is on the two hosts the updater may use.
release_fpr=F3C6D46E8E9350E05D8F7C4C6E480CC9AD6FDAF8
check_updater() {
  local f k=$tree/usr/share/quince/release-key.gpg fprs url
  while IFS= read -r -d '' f; do no "update asset ${f##*/}"; done < <(find "$dir" -mindepth 1 -iname '*.zsync' -print0)
  (( have_tree )) || { no "no tree"; return; }
  [[ -f $work/runtime ]] && upd_info "$work/runtime"
  for f in "${elfs[@]}"; do
    grep -aqiE 'releases/latest|AppImageUpdate|gh-releases-zsync' -- "$f" && no "${f#"$tree"/}: update URL string"
  done
  if [[ -f $k && ! -L $k ]]; then
    mkdir -m 0700 "$work/gnupg"
    # The fingerprint of each primary key (the fpr line after each pub line); exactly one, the release key.
    fprs=$(gpg --homedir "$work/gnupg" --batch --with-colons --show-keys -- "$k" 2>/dev/null | awk -F: '$1 == "pub" { p = 1; next } $1 == "fpr" && p { print $10; p = 0 }')
    [[ $fprs == "$release_fpr" ]] || no "usr/share/quince/release-key.gpg: fingerprint is not $release_fpr (or more than one key)"
  else
    no "usr/share/quince/release-key.gpg is missing: the updater could verify nothing"
  fi
  for f in "$tree/AppRun" "$tree"/usr/bin/*; do
    [[ -f $f ]] || continue
    # A Quince release URL (up to its last "releases") or any GitHub API URL; other projects' downloads (MacPorts) are not updates.
    # Matched by prefix: an optimised build stores a long literal as overlapping pieces, so the match can run past
    # the real URL (".../releases/downloe/releases" in a Release quinced); the host and the repository still decide.
    while IFS= read -r url; do
      case $url in https://api.github.com/repos/xzZero/Quince/releases|https://api.github.com/repos/xzZero/Quince/releases/*|https://github.com/xzZero/Quince/releases|https://github.com/xzZero/Quince/releases/*) ;;
        *) no "${f#"$tree"/}: update URL on another host or repository" ; break ;; esac
    done < <(grep -aoiE 'https?://[A-Za-z0-9._~:/?#@!$&()*+,;=%-]*quince[A-Za-z0-9._~:/?#@!$&()*+,;=%-]*releases|https?://api[.]github[.]com[A-Za-z0-9._~:/?#@!$&()*+,;=%-]*' -- "$f")
  done
}
check_updater; done_check updater
exit "$rc"
