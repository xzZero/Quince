#!/usr/bin/env bash
# T2 lanes from golden images (P4 T0). Manual tool, not CTest: tests/quince-t2-lane-tests.sh covers it with stubs.
#   quince-t2-lane.sh freeze <instance> <slug>     lane a's stopped instance -> golden/<slug>-<date>.{qcow2,guest,fw}
#   quince-t2-lane.sh seed <name> <slug> [<dir>]   overlay + firmware + vm.toml, registered through quince
#   quince-t2-lane.sh lane up <b|c> <slug> | env <x> | run <x> <cmd...> | down <x>
#   quince-t2-lane.sh disk <cmd...>                runs <cmd> under t2/disk.lock (every [disk] step)
# The env, port and unit come from tests/t2/quince-t2-env.sh (P2); nothing of it is duplicated here.
set -euo pipefail
QD=$HOME/Working_2/.quince-dev
T2=$QD/t2 GOLD=$QD/vms/golden LEDGER=$QD/LEDGER.tsv
QIMG=${QUINCE_T2_QEMU_IMG:-$QD/toolchains/reims/bin/qemu-img}   # never /usr/bin/qemu-img
ENVSH=${QUINCE_T2_ENV:-$(dirname "$(readlink -f "$0")")/quince-t2-env.sh}
BIN=${QUINCE_T2_BIN:-$QD/tmp/p2-build/bin}
QUINCE=${QUINCE_T2_QUINCE:-$BIN/quince}
MEMINFO=${QUINCE_T2_MEMINFO:-/proc/meminfo}
export LC_ALL=C

die() { local rc=$1; shift; echo "quince-t2-lane: $*" >&2; exit "$rc"; }
ledger() {  # kind what where remove
    local sz; sz=$(du -sh "$3" 2>/dev/null | cut -f1) || true; sz=${sz:--}
    printf '%s\t%s\t%s\t%s\t%s\t%s\n' "$(date +%F)" "$1" "$2" "$3" "$sz" "$4" >>"$LEDGER"
}
# /api/health needs the API token (not a public route); the header goes through a file, never argv.
health() {  # port, with QUINCE_ROOT loaded
    local t=$QUINCE_ROOT/runtime/config/api-token
    if [ -r "$t" ]; then curl -fsS -o /dev/null -H @<(printf 'Authorization: Bearer %s\n' "$(cat "$t")") "http://127.0.0.1:$1/api/health" 2>/dev/null
    else curl -fsS -o /dev/null "http://127.0.0.1:$1/api/health" 2>/dev/null; fi
}
devof() { stat -c %d "$1"; }
name_ok() { [[ $1 =~ ^[a-z0-9][a-z0-9-]{0,31}$ ]] || die 2 "bad name '$1'"; }

# Loads lane $1's exports into this shell without starting its unit (a stub systemctl says "active").
load_env() {
    systemctl() { return 0; }
    # shellcheck disable=SC1090
    # An unseeded lane returns 1 after exporting and mkdir; any other failure is real.
    . "$ENVSH" "$1" || [ -d "${QUINCE_ROOT:-/nonexistent}" ] || die 1 "env script failed for lane $1"
    case ${QUINCE_ROOT:-} in "$T2"/*) ;; *) die 1 "QUINCE_ROOT ${QUINCE_ROOT:-unset} is not under $T2" ;; esac
    unset -f systemctl
}
latest_golden() {  # slug -> newest golden/<slug>-<date>.qcow2
    local f
    f=$(ls "$GOLD"/"$1"-[0-9]*.qcow2 2>/dev/null | sort | tail -1) || true
    [ -n "$f" ] || die 1 "no golden image for '$1' in $GOLD"
    echo "$f"
}
reims() {  # run reims-ctl against lane a's root
    local r=$T2/data/quince
    REIMS_CTL_CONFIG_DIR=$r/runtime/config/reims-ctl XDG_DATA_HOME=$r/runtime "$r/cache/cargo/bin/reims-ctl" "$@"
}

cmd_freeze() {
    local inst=${1:?instance} slug=${2:?slug}; name_ok "$inst"; [[ $slug =~ ^[a-z0-9]+$ ]] || die 2 "bad slug"
    # Its config is lane a's runtime/config itself, which the rm -rf below would delete.
    [ "$inst" != quince-default ] || die 2 "quince-default is never frozen; freeze an imported or cloned instance"
    local r=$T2/data/quince vm cfg base
    vm=$r/runtime/reims-ctl/vms/$inst cfg=$r/runtime/config/instances/$inst base=$GOLD/$slug-$(date +%F)
    [ -f "$vm/disk.qcow2" ] || die 1 "no $vm/disk.qcow2"
    [ -d "$cfg/guest" ] || die 1 "no $cfg/guest: a golden image needs the instance's guest key and password"
    ! pgrep -f "$vm/" >/dev/null || die 1 "$inst is running; stop it first"
    [ ! -e "$base.qcow2" ] || die 1 "$base.qcow2 exists"
    mkdir -p "$GOLD"
    [ "$(devof "$vm/disk.qcow2")" = "$(devof "$GOLD")" ] || die 1 "disk.qcow2 and golden are on different devices (stat %d): mv would copy"
    reims delete "$inst" --keep-files --yes
    mv "$vm/disk.qcow2" "$base.qcow2"
    mkdir -p "$base.fw"
    for f in opencore.qcow2 OVMF_CODE.fd OVMF_VARS.fd; do install -m 0444 "$vm/$f" "$base.fw/$f"; done
    rm -rf "$vm"
    mkdir -m 0700 "$base.guest"
    cp -a "$cfg/guest/." "$base.guest/"
    for f in macos runtime-ready.json; do [ ! -e "$cfg/$f" ] || install -m 0600 "$cfg/$f" "$base.guest/$f"; done
    find "$base.guest" -type d -exec chmod 0700 {} + ; find "$base.guest" -type f -exec chmod 0600 {} +
    rm -rf "$cfg"
    chmod 0444 "$base.qcow2"
    ledger vm "golden $slug from $inst" "$base.qcow2" "rm -rf $base.qcow2 $base.guest $base.fw"
    echo "$base.qcow2"
}

free_port() {  # first port from 54222 that is unlistening and in no vm.toml of any root or inst dir
    local used p
    used=$( { ss -ltnH 2>/dev/null | awk '{n=split($4,a,":"); print a[n]}'
              grep -h '^ssh_port' "$T2"/data/quince/runtime/reims-ctl/vms/*/vm.toml "$T2"/lane-*/data/quince/runtime/reims-ctl/vms/*/vm.toml \
                  "$T2"/inst/*/vm.toml "$T2"/lane-*/inst/*/vm.toml 2>/dev/null | tr -dc '0-9\n'; } || true)
    for ((p = 54222; p < 54322; p++)); do grep -qx "$p" <<<"$used" || { echo "$p"; return; }; done
    die 1 "no free ssh port in 54222-54321"
}

seed_files() {  # name slug dir
    local name=$1 slug=$2 dir=$3 gold fw guest root i
    name_ok "$name"; gold=$(latest_golden "$slug"); fw=${gold%.qcow2}.fw guest=${gold%.qcow2}.guest
    [ -d "$fw" ] || die 1 "no matching $fw"
    root=$(dirname "$dir")/data/quince i=$dir/$name
    [ ! -e "$i" ] || die 1 "$i exists"
    (umask 077; mkdir -p "$i")
    local cfg=$root/runtime/config/instances/$name
    ledger vm "seed $name from $(basename "$gold")" "$i" "rm -rf $i $cfg"
    "$QIMG" create -f qcow2 -F qcow2 -b "$gold" "$i/disk.qcow2"
    for f in opencore.qcow2 OVMF_CODE.fd OVMF_VARS.fd; do cp "$fw/$f" "$i/$f"; done
    chmod 0600 "$i/OVMF_VARS.fd"   # NVRAM is per instance
    local mac; mac=$(printf '52:54:00:%02x:%02x:%02x' $((RANDOM % 256)) $((RANDOM % 256)) $((RANDOM % 256)))
    cat >"$i/vm.toml" <<TOML
name = "$name"
profile = "q35-x86_64"
cpus = 2
memory_mib = 8192
disk = "disk.qcow2"
disk_format = "qcow2"
graphics = "reims-vgpu"

[audio]
enabled = true

[network]
enabled = true
mac = "$mac"
ssh_port = $(free_port)

[q35]
opencore = "opencore.qcow2"
opencore_format = "qcow2"
firmware_code = "OVMF_CODE.fd"
firmware_vars = "OVMF_VARS.fd"
disk_port = 3

[extra_env]
REIMS_VGPU_WINDOW = "0"
TOML
    (umask 077; mkdir -p "$cfg/guest")
    for f in "$guest"/*; do
        case ${f##*/} in macos|runtime-ready.json) cp "$f" "$cfg/" ;; *) cp -a "$f" "$cfg/guest/" ;; esac
    done
}
# A fresh lane root has no reims-ctl, QEMU or OpenCore cache: link the tools and copy lane a's
# caches (as V1 did by hand for lanes d and e), so the lane's first `reims-ctl set` downloads nothing.
provision() {  # root
    local r=$1 a=$T2/data/quince t
    mkdir -p "$r/cache/cargo/bin" "$r/runtime/reims-ctl/qemu/current/bin"
    ln -sfn "$QD/toolchains/reims/bin/reims-ctl" "$r/cache/cargo/bin/reims-ctl"
    for t in qemu-img qemu-system-x86_64; do
        ln -sfn "$QD/toolchains/reims/bin/$t" "$r/runtime/reims-ctl/qemu/current/bin/$t"
    done
    [ -e "$r/cache/reims-util" ] || [ ! -d "$a/cache/reims-util" ] || cp -a "$a/cache/reims-util" "$r/cache/"
    [ -e "$r/runtime/reims-ctl/prebuilt" ] || [ ! -d "$a/runtime/reims-ctl/prebuilt" ] || cp -a "$a/runtime/reims-ctl/prebuilt" "$r/runtime/reims-ctl/"
}
register() {  # name dir: needs the root's quinced
    "$QUINCE" --import-in-place "$1" "$2/$1"
}
cmd_seed() {
    local name=${1:?name} slug=${2:?slug} dir=${3:-$T2/inst}
    seed_files "$name" "$slug" "$dir"
    [ -n "${QUINCE_ROOT:-}" ] || load_env a   # lane a's daemon, default ports
    register "$name" "$dir"
}

cmd_lane() {
    local sub=${1:-}; shift || true
    local x=${1:-}
    if [[ $sub =~ ^(up|down)$ ]]; then [[ $x =~ ^[bc]$ ]] || die 2 "lane must be b or c (a is the T2 quinced)"; else [[ $x =~ ^[abc]$ ]] || die 2 "lane must be a, b or c"; fi
    case $sub in
    env)
        ( load_env "$x"
          for v in QUINCE_ROOT XDG_DATA_HOME XDG_CONFIG_HOME XDG_CACHE_HOME QUINCE_REIMS_KERNEL_70 QUINCE_T2_TMP QUINCE_T2_UNIT QUINCE_DEV_API_PORT; do
              [ -z "${!v:-}" ] || printf 'export %s=%q\n' "$v" "${!v}"
          done ) ;;
    run) shift; ( load_env "$x"; exec "$QUINCE" "$@" ) ;;
    down)
        # quince starts a quinced when none answers: ask only a running one, or a daemon outlives its deleted root.
        ( load_env "$x"
          ! health "$QUINCE_DEV_API_PORT" || "$QUINCE" --shutdown || true
          systemctl --user stop "$QUINCE_T2_UNIT" || true )
        rm -rf "$T2/lane-$x"
        ledger removed "lane $x torn down" "$T2/lane-$x" "already removed" ;;
    up)
        local slug=${2:?slug} avail i n port unit cfg newlane=
        [ "$(pgrep -c -x qemu-system-x86 || true)" -lt 3 ] || die 1 "3 qemu-system-x86_64 processes already run"
        avail=$(awk '/^MemAvailable:/ {print $2}' "$MEMINFO")
        [ $((avail - 8 * 1048576)) -ge $((12 * 1048576)) ] || die 1 "MemAvailable minus 8 GB must leave 12 GB"
        flock -n "$T2/disk.lock" true || die 1 "disk.lock is held"
        i=$T2/lane-$x/inst/quince-$x
        [ -e "$T2/lane-$x" ] || newlane=1
        load_env "$x"   # exports and mkdirs; the unit is started below, after the seed
        [ -z "$newlane" ] || ledger dir "lane $x dirs (config data cache tmp)" "$T2/lane-$x" "rm -rf $T2/lane-$x"
        cfg=$QUINCE_ROOT/runtime/config/instances/quince-$x
        provision "$QUINCE_ROOT"
        seed_files "quince-$x" "$slug" "$T2/lane-$x/inst"
        mkdir -p "$XDG_CONFIG_HOME/quince"
        grep -qs vmware-svga "$XDG_CONFIG_HOME/quince/quince.conf" || printf '[runtime]\ngraphics = vmware-svga\n' >>"$XDG_CONFIG_HOME/quince/quince.conf"
        # The env script refuses an unregistered lane; registering needs the daemon, hence the bypass.
        # shellcheck disable=SC1090
        QUINCE_T2_UNSEEDED=1 . "$ENVSH" "$x" || die 1 "env script failed for lane $x"
        unit=$QUINCE_T2_UNIT
        port=${QUINCE_DEV_API_PORT:-17621}
        for ((n = 0; n < ${QUINCE_T2_HEALTH_WAIT:-60}; n++)); do
            systemctl --user is-active --quiet "$unit" || break
            health "$port" && break
            sleep 1
        done
        if ! systemctl --user is-active --quiet "$unit" || ! health "$port"; then
            systemctl --user stop "$unit" 2>/dev/null || true
            [ -n "$i" ] && [ -n "$cfg" ] && rm -rf "$i" "$cfg"
            echo "lanes need P1's test-only port override (quinced did not answer /api/health on $port)" >&2
            exit 3
        fi
        register "quince-$x" "$T2/lane-$x/inst"
        "$QUINCE" --set-default "quince-$x"
        timeout 900 "$QUINCE" true ;;
    *) die 2 "lane up|env|run|down" ;;
    esac
}

cmd_disk() { exec flock "$T2/disk.lock" "$@"; }

case ${1:-} in
    freeze) shift; cmd_freeze "$@" ;;
    seed) shift; cmd_seed "$@" ;;
    lane) shift; cmd_lane "$@" ;;
    disk) shift; cmd_disk "$@" ;;
    *) die 2 "usage: freeze|seed|lane|disk" ;;
esac
