#!/usr/bin/env bash
# Writes packaging/ubuntu-sources.lock lines for the libraries staged in DIR (usr/lib/quince/runtime/lib), to stdout:
#   <file> <binary package> <source package> <source version> <.dsc URL> <sha256 of the .dsc>
# One line per file or symlink matching *.so*, sorted. Each is matched to the identical file of the system's library
# directories (QUINCE_LOCK_LIBDIRS, default /usr/lib/x86_64-linux-gnu:/lib/x86_64-linux-gnu:/usr/lib:/lib), then
#   dpkg -S -> binary package -> dpkg-query ${source:Package} ${source:Version} -> apt-get source --print-uris SRC=VER.
# It needs deb-src entries for the same archive snapshot the libraries came from (the runner has them), or
# QUINCE_LOCK_DEBSRC=<apt sources file with deb-src lines>, which it uses with a private apt state under TMPDIR.
# It never installs anything and needs no root.
#   packaging/lock-ubuntu-sources.sh <staged lib dir> > packaging/ubuntu-sources.lock
set -euo pipefail
die() { echo "lock-ubuntu-sources: $*" >&2; exit 1; }
dir=${1:?usage: lock-ubuntu-sources.sh <staged lib dir>}
[[ -d $dir ]] || die "$dir is not a directory"
IFS=: read -r -a sysdirs <<<"${QUINCE_LOCK_LIBDIRS:-/usr/lib/x86_64-linux-gnu:/lib/x86_64-linux-gnu:/usr/lib:/lib}"
apt=(apt-get)
if [[ -n ${QUINCE_LOCK_DEBSRC:-} ]]; then
  p=${QUINCE_LOCK_STATE:-$(mktemp -d "${TMPDIR:?set TMPDIR}/lock-apt.XXXXXX")}   # QUINCE_LOCK_STATE keeps the downloaded indexes between runs
  mkdir -p "$p/state/lists/partial" "$p/cache/archives/partial"
  apt=(apt-get -o "Dir::Etc::sourcelist=$(realpath "$QUINCE_LOCK_DEBSRC")" -o Dir::Etc::sourceparts=/dev/null
       -o "Dir::State=$p/state" -o "Dir::Cache=$p/cache" -o Debug::NoLocking=1)
  "${apt[@]}" -q update >&2 || die "apt-get update failed"
fi
res=$(mktemp "${TMPDIR:?set TMPDIR}/lock.XXXXXX"); trap 'rm -rf "$res" "$res.dsc"; [[ -n ${QUINCE_LOCK_STATE:-} ]] || rm -rf "${p:-}"' EXIT
declare -A uri=()
n=0
while IFS= read -r -d '' f; do
  name=${f##*/}; n=$((n + 1)); sys=
  for d in "${sysdirs[@]}"; do   # the directory itself, then one level down (pulseaudio/libpulsecommon-*.so)
    for c in "$d/$name" "$d"/*/"$name"; do [[ -e $c ]] && { sys=$c; break 2; }; done
  done
  [[ -n $sys ]] || die "$name: no such library in ${sysdirs[*]}"
  cmp -s "$f" "$sys" || die "$name: the staged file differs from $sys"
  o=$(dpkg -S "$sys" 2>/dev/null | head -1) && [[ -n $o ]] || die "$name: no package owns $sys"
  bin=${o%%: *}; bin=${bin%%:*}
  read -r src ver < <(dpkg-query -W -f '${source:Package} ${source:Version}\n' "$bin") || die "$name: dpkg-query failed for $bin"
  key=$src=$ver
  if [[ -z ${uri[$key]:-} ]]; then
    out=$("${apt[@]}" source --print-uris "$key" 2>/dev/null) || die "$name: apt-get source --print-uris $key failed (deb-src of the same archive?)"
    line=$(grep -E "^'[^']*\.dsc' " <<<"$out" | head -1) || true
    [[ $line =~ ^\'([^\']+\.dsc)\'\ [^\ ]+\ [0-9]+\ (SHA256|SHA512):([0-9a-f]+)$ ]] || die "$name: no .dsc with a SHA256 or SHA512 in the apt output for $key"
    u=${BASH_REMATCH[1]} alg=${BASH_REMATCH[2]} want=${BASH_REMATCH[3]}
    if [[ $alg == SHA256 ]]; then h=$want   # apt 2.8 prints SHA512: the .dsc is fetched and checked against it, then hashed
    else
      curl --fail --silent --show-error --location --proto "=https" -o "$res.dsc" "${u/#http:/https:}" || die "$name: cannot fetch $u"
      [[ $(sha512sum "$res.dsc" | cut -d" " -f1) == "$want" ]] || die "$name: SHA-512 mismatch for $u"
      h=$(sha256sum "$res.dsc" | cut -d" " -f1)
    fi
    uri[$key]="$u $h"
  fi
  echo "$name $bin $src $ver ${uri[$key]}"
done < <(find "$dir" \( -type f -o -type l \) -name "*.so*" -print0) >"$res"
(( n )) || die "no libraries in $dir"
LC_ALL=C sort "$res"
