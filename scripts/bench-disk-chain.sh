#!/usr/bin/env bash
# P5 K1 dev script (never packaged): disk layouts, cache drops, a QEMU option probe and the
# measurement rows for one setting. See docs/roadmap/reports/P5-bench/README.md ("K1 disk rows").
#
#   bench-disk-chain.sh make L1 <golden> <out>        overlay on <golden> (the ruling's command); prints its LEDGER.tsv line
#   bench-disk-chain.sh drop <image>                   drop every file of the image's backing chain
#                                                      from the host page cache (dd iflag=nocache)
#   bench-disk-chain.sh probe <image>                  which K1 option sets this QEMU accepts
#                                                      (-machine none, no guest); one line per set
#   bench-disk-chain.sh row <name> <outdir>           2 cold boots, 2 cold Terminal launches, 2 disk
#                                                      runs with quince-bench, results in <outdir>
#   bench-disk-chain.sh --clean <dir>                  removes the files `make` made in <dir>
#
# Tools: QEMU_IMG (default qemu-img), QEMU (default qemu-system-x86_64), QUINCE_BENCH (default
# quince-bench), all from PATH unless set. row also needs TERMINAL_APP_ID (registry id of Terminal)
# and checks each result's env.disk against EXPECT_CACHE_DIRECT (on|off, default off).
# QUINCE_BENCH_DRY=1: print each command instead of running it; nothing is made or removed.
set -uo pipefail

die() { echo "bench-disk-chain: $*" >&2; exit 2; }
run() { if [[ ${QUINCE_BENCH_DRY:-} == 1 ]]; then echo "$*"; else "$@"; fi; }
QEMU_IMG=${QEMU_IMG:-qemu-img} QEMU=${QEMU:-qemu-system-x86_64} QUINCE_BENCH=${QUINCE_BENCH:-quince-bench}
LIST=.bench-disk-chain.made   # in the output dir: what --clean may remove (never the golden image)

# Owner cut 2026-12-12: K1 compares only the default with cache=none,aio=native (C3), or the best set
# this QEMU accepts (C2 is the only other cache=none one; io_uring rows dropped). As -set lines on reims-ctl's drive id "disk" (the form a product change would ship).
PROBE_SETS=(
  "C3|-set drive.disk.cache.direct=on -set drive.disk.aio=native"
  "C2|-set drive.disk.cache.direct=on -set drive.disk.aio=threads"
)

cmd=${1:-}
case $cmd in
make)
  # Owner cut 2026-12-12: L0 (the full image, not made here) against L1 only.
  [[ $# == 4 && $2 == L1 ]] || die "usage: make L1 <golden> <out>"
  layout=$2 golden=$3 out=$4
  [[ ${QUINCE_BENCH_DRY:-} == 1 || -f $golden ]] || die "no golden image $golden"
  [[ ! -e $out ]] || die "$out exists"
  golden=$(realpath -m -- "$golden") out=$(realpath -m -- "$out")
  run "$QEMU_IMG" create -q -f qcow2 -F qcow2 -b "$golden" "$out" || die "qemu-img create failed"
  [[ ${QUINCE_BENCH_DRY:-} == 1 ]] && exit 0
  echo "$out" >>"$(dirname "$out")/$LIST"
  printf '%s\tvm\t%s\tK1 %s overlay on %s; remove: rm -f %q\n' "$(date -Iseconds)" "$out" "$layout" "$golden" "$out"
  ;;
drop)
  [[ $# == 2 ]] || die "usage: drop <image>"
  chain=$("$QEMU_IMG" info -U --backing-chain --output=json "$2") || die "qemu-img info failed on $2"
  mapfile -t files < <(jq -r '.[].filename' <<<"$chain")
  [[ ${#files[@]} -gt 0 ]] || die "no image in the chain of $2"
  # GNU dd with iflag=nocache and count=0 calls posix_fadvise(DONTNEED) on the whole file; no root needed.
  for f in "${files[@]}"; do run dd if="$f" iflag=nocache count=0 status=none || die "dd failed on $f"; done
  ;;
probe)
  [[ $# == 2 ]] || die "usage: probe <image>"
  qmp='{"execute":"qmp_capabilities"}
{"execute":"query-named-block-nodes"}
{"execute":"quit"}'
  for entry in "${PROBE_SETS[@]}"; do
    row=${entry%%|*} set=${entry#*|}
    read -ra sets <<<"$set"
    argv=("$QEMU" -machine none -nodefaults -display none -drive "if=none,id=disk,format=qcow2,file=$2" "${sets[@]}" -qmp stdio)
    if [[ ${QUINCE_BENCH_DRY:-} == 1 ]]; then echo "$row ${argv[*]}"; continue; fi
    out=$(timeout 30 "${argv[@]}" <<<"$qmp" 2>&1)
    # Available: QEMU answered query-named-block-nodes; the cache of every node (backing ones too) is shown.
    nodes=$(jq -rc 'select(.return|type=="array") | [.return[] | "\(.drv):\(.file|split("/")|last) direct=\(.cache.direct)"] | join(", ")' \
              2>/dev/null <<<"$(grep '^{' <<<"$out")")
    if [[ -n $nodes ]]; then echo "$row available | $set | $nodes"
    else echo "$row not available | $set | $(grep -v '^{' <<<"$out" | head -1)"; fi
  done
  ;;
row)
  [[ $# == 3 ]] || die "usage: row <name> <outdir>"
  name=$2 dir=$3 want=${EXPECT_CACHE_DIRECT:-off}
  [[ $name =~ ^[A-Za-z0-9_-]+$ ]] || die "row name $name"
  [[ -n ${TERMINAL_APP_ID:-} ]] || die "set TERMINAL_APP_ID (the registry id of Terminal)"
  run mkdir -p "$dir" || die "cannot make $dir"
  d=$(date +%F) rc=0
  # Owner cut (2026-12-12): benchmark repeats 2.
  run "$QUINCE_BENCH" boot --runs 2 --cold --label "K1-$name" --out "$dir/$d-K1-$name-boot.json" || rc=1
  run "$QUINCE_BENCH" launch --app "$TERMINAL_APP_ID" --bundle com.apple.Terminal --proc Terminal --runs 2 --cold \
    --label "K1-$name" --out "$dir/$d-K1-$name-launch.json" || rc=1
  for n in 1 2; do
    run "$QUINCE_BENCH" disk --label "K1-$name" --out "$dir/$d-K1-$name-disk-$n.json" || rc=1
  done
  [[ ${QUINCE_BENCH_DRY:-} == 1 ]] && exit $rc
  # A row measured with other drive options than it names is discarded, never averaged in.
  for f in "$dir/$d-K1-$name"-*.json; do
    got=$(jq -r '.env.disk."cache.direct" // "off"' "$f")
    [[ $got == "$want" ]] || { echo "DISCARD $f: cache.direct=$got, row wants $want" >&2; rc=1; }
  done
  exit $rc
  ;;
--clean)
  [[ $# == 2 ]] || die "usage: --clean <dir>"
  [[ -f $2/$LIST ]] || exit 0
  while read -r f; do
    [[ $f == "$(realpath -m -- "$2")"/* ]] || { echo "skipped (outside $2): $f" >&2; continue; }
    run rm -f -- "$f" && echo "removed $f (ledger: mark its line removed)"
  done <"$2/$LIST"
  run rm -f -- "$2/$LIST"
  ;;
*) die "usage: bench-disk-chain.sh <make|drop|probe|row|--clean> ..." ;;
esac
