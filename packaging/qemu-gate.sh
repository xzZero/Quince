#!/usr/bin/env bash
# Ship gate: only the pinned, reproducible QEMU build may be packaged (P8 B3; WSMac's qemu-gate.ps1).
#   packaging/qemu-gate.sh --dir <qemu tree> [--manifest f] [--sources f] [--patches dir]
#   packaging/qemu-gate.sh --check-manifest-only [--manifest f] [--sources f] [--patches dir]
#   packaging/qemu-gate.sh --sums <SHA256SUMS> [--manifest f] [--sources f] [--patches dir]
#     R-2: the pin release's SHA256SUMS lists exactly the manifest's files and hashes (checked before unpacking).
# Exits 1 with every reason it finds. The tree is build/qemu-reims (build-qemu-reims.sh output);
# its SHA256SUMS and .build-qemu-reims-out marker are not part of the pin.
set -uo pipefail
here=$(cd "$(dirname "$0")" && pwd)
dir= sums= manifest=$here/qemu-manifest.json sources=$here/patches/QEMU-SOURCES.txt patches=$here/patches only=
while (( $# )); do
  case $1 in
    --dir) dir=${2:?}; shift 2 ;;
    --manifest) manifest=${2:?}; shift 2 ;;
    --sources) sources=${2:?}; shift 2 ;;
    --patches) patches=${2:?}; shift 2 ;;
    --check-manifest-only) only=1; shift ;;
    --sums) sums=${2:?}; shift 2 ;;
    *) echo "usage: qemu-gate.sh --dir <qemu tree> [--manifest f] [--sources f] [--patches dir]" >&2; exit 2 ;;
  esac
done
[[ -n $dir || -n $sums || -n $only ]] || { echo "qemu-gate: --dir is required" >&2; exit 2; }
command -v jq >/dev/null || { echo "qemu-gate: jq is required" >&2; exit 1; }
rc=0
bad() { echo "qemu-gate: $*" >&2; rc=1; }
jq -e . "$manifest" >/dev/null 2>&1 || { bad "$manifest is not valid JSON"; exit 1; }
zero=$(printf '0%.0s' {1..64})
hex='^[0-9a-f]{64}$'

# Patches: the manifest list equals QEMU-SOURCES.txt (same order), and each hash matches the file.
declare -A want
order=()
while read -r n s; do want[$n]=$s; order+=("$n"); done < <(grep -E '^ *[a-z0-9-]+\.patch [0-9a-f]{64}$' "$sources")
mapfile -t mnames < <(jq -r '.patches[]?.name' "$manifest")
for n in "${order[@]}"; do
  printf '%s\n' "${mnames[@]}" | grep -qxF "$n" || bad "patch $n is in QEMU-SOURCES.txt but not in the manifest patches"
done
for n in "${mnames[@]}"; do [[ -n ${want[$n]:-} ]] || bad "patch $n is in the manifest but not in QEMU-SOURCES.txt"; done
[[ "${order[*]}" == "${mnames[*]}" || $rc == 1 ]] || bad "manifest patch order differs from QEMU-SOURCES.txt"
while IFS=' ' read -r n s; do
  [[ -n ${want[$n]:-} ]] || continue
  [[ $s == "${want[$n]}" ]] || bad "patch $n: manifest SHA-256 differs from QEMU-SOURCES.txt"
  [[ -f $patches/$n && $(sha256sum "$patches/$n" | cut -d' ' -f1) == "$s" ]] || bad "patch $n: file missing or its SHA-256 differs from the manifest"
done < <(jq -r '.patches[]? | "\(.name) \(.sha256)"' "$manifest")
[[ -z $only ]] || exit "$rc"

# Provenance: two independent builds agree.
case $(jq -r '.provenance' "$manifest") in
  runner) jq -e '.source_runs as $r | ($r | length >= 2) and ($r | all(type == "string" and test("^[0-9]+$"))) and ($r | unique | length == ($r | length))' "$manifest" >/dev/null 2>&1 \
      || bad "provenance runner needs at least 2 distinct source_runs, each a numeric run id" ;;
  local)
    [[ $(jq '.local_pin.builds | length' "$manifest" 2>/dev/null) -ge 2 ]] || bad "provenance local needs at least 2 local_pin.builds"
    jq -e --arg s "$(jq -r .stripped_sha256 "$manifest")" '.local_pin.builds | all((.name | type == "string" and length > 0) and (.stripped_sha256 == $s) and (.files_sha256 | type == "string" and test("^[0-9a-f]{64}$"))) and (map(.files_sha256) | unique | length == 1)' "$manifest" >/dev/null 2>&1 \
      || bad "local_pin.builds must each have a name, the manifest stripped_sha256 and one common files_sha256" ;;
  *) bad "provenance must be runner or local" ;;
esac

# The tree.
pin=$(jq -r '.stripped_sha256' "$manifest")
if [[ $pin == "$zero" ]]; then bad "stripped SHA-256 is the placeholder: nothing is pinned yet"
elif [[ ! $pin =~ $hex ]]; then bad "stripped SHA-256 in the manifest is not a SHA-256"
fi
if [[ -n $sums ]]; then
  if [[ ! -f $sums ]]; then bad "$sums is missing"
  elif ! diff <(jq -r '(.files + {"bin/qemu-system-x86_64": .stripped_sha256}) | to_entries[] | "\(.value)  \(.key)"' "$manifest" | LC_ALL=C sort) \
      <(LC_ALL=C sort "$sums") >&2; then bad "$sums differs from the manifest (lines: < manifest, > $sums)"
  fi
  (( rc == 0 )) && echo "qemu-gate: SHA256SUMS ok"
  exit "$rc"
fi
exe=$dir/bin/qemu-system-x86_64
if [[ ! -f $exe ]]; then bad "$exe is missing"
elif [[ $(sha256sum "$exe" | cut -d' ' -f1) != "$pin" ]]; then bad "stripped SHA-256 of bin/qemu-system-x86_64 differs from the manifest"
fi
declare -A listed
while IFS=$'\t' read -r p s; do
  listed[$p]=1
  if [[ ! -e $dir/$p ]]; then bad "$p is listed in the manifest but missing"
  elif [[ $(sha256sum "$dir/$p" | cut -d' ' -f1) != "$s" ]]; then bad "$p: SHA-256 differs from the manifest"; fi
done < <(jq -r '.files | to_entries[] | "\(.key)\t\(.value)"' "$manifest")
while IFS= read -r -d '' f; do
  p=${f#"$dir"/}
  case $p in bin/qemu-system-x86_64|SHA256SUMS|.build-qemu-reims-out) continue ;; esac
  [[ -n ${listed[$p]:-} ]] || bad "$p is not listed in the manifest"
done < <(find "$dir" \( -type f -o -type l \) -print0)
# M8: no setuid, setgid or world-writable file, and no symlink that leaves the tree.
real=$(realpath "$dir")
while IFS= read -r -d '' f; do bad "${f#"$dir"/}: setuid, setgid or world-writable"; done < <(find "$dir" ! -type l \( -perm /6000 -o -perm -0002 \) -print0)
while IFS= read -r -d '' f; do
  case $(realpath -m -- "$f") in "$real"/*) ;; *) bad "${f#"$dir"/}: symlink leaves the tree" ;; esac
done < <(find "$dir" -type l -print0)
(( rc == 0 )) && echo "qemu-gate: ok"
exit "$rc"
