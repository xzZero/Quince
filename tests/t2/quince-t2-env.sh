# Manual T2 helper (not in CTest or CI): `. tests/t2/quince-t2-env.sh <a|b|c>`.
# Exports one lane's T2 environment (P2 plan, Global Constraints: I20, I23) and starts the
# lane's transient quinced unit when it is not active. QUINCE_T2_BIN overrides the bin dir
# holding quinced (ruling F-11: ~/Working_2/.quince-dev/tmp/p2-build/bin).
# The unit is left running (with its VM, once a command started it); stop both with
#   systemctl --user stop "$QUINCE_T2_UNIT"     (quinced, quinced-b or quinced-c)
# Sourced: errors return non-zero and never exit the caller's shell; helpers are function locals.

quince_t2_env() {
    local lane=${1:-a}
    local base=$HOME/Working_2/.quince-dev/t2
    local bin=${QUINCE_T2_BIN:-$HOME/Working_2/.quince-dev/tmp/p2-build/bin}
    local dir unit port active
    case $lane in
        a) dir=$base; unit=quinced; port= ;;
        b) dir=$base/lane-b; unit=quinced-b; port=17631 ;;
        c) dir=$base/lane-c; unit=quinced-c; port=17641 ;;
        *) echo "quince-t2-env: lane must be a, b or c" >&2; return 2 ;;
    esac

    export QUINCE_ROOT=$dir/data/quince
    export XDG_DATA_HOME=$dir/data
    export XDG_CONFIG_HOME=$dir/config
    export XDG_CACHE_HOME=$dir/cache
    export QUINCE_REIMS_KERNEL_70=1   # L-001 local 7.0 workaround (I20); product code never sets it
    export QUINCE_T2_TMP=$dir/tmp
    export QUINCE_T2_UNIT=$unit
    if [ -n "$port" ]; then export QUINCE_DEV_API_PORT=$port; else unset QUINCE_DEV_API_PORT; fi
    # umask, not -m: -m sets only the last component's mode, and the parents must be 0700 too.
    (umask 077 && mkdir -p "$dir/config" "$dir/data" "$dir/cache" "$dir/tmp" "$QUINCE_ROOT") || return 1

    if [ "$lane" != a ] && [ -z "${QUINCE_T2_UNSEEDED:-}" ]; then
        # Seeded by `quince-t2-lane.sh lane up` (it sets QUINCE_T2_UNSEEDED=1 to register the instance through the lane's own quinced).
        if ! REIMS_CTL_CONFIG_DIR=$QUINCE_ROOT/runtime/config/reims-ctl XDG_DATA_HOME=$QUINCE_ROOT/runtime \
                "$QUINCE_ROOT/cache/cargo/bin/reims-ctl" list 2>/dev/null | grep -qw "quince-$lane" ||
           [ "$(cat "$QUINCE_ROOT/runtime/config/default-instance" 2>/dev/null)" != "quince-$lane" ]; then
            echo "quince-t2-env: lane $lane is not seeded (P1 V1 Step 4b recipe: quince-$lane registered and default-instance)" >&2
            return 1
        fi
    fi

    if ! systemctl --user is-active --quiet "$unit"; then
        active=$(systemctl --user list-units --state=active --plain --no-legend 'quinced.service' 'quinced-*.service' | wc -l)
        if [ "$active" -ge 3 ]; then
            echo "quince-t2-env: three quinced lanes are active already; refusing a fourth" >&2
            return 1
        fi
        systemctl --user reset-failed "$unit" 2>/dev/null
        # Lane a keeps the session display (P3); b and c stay headless (round 6 I5).
        local -a unset=()
        [ "$lane" = a ] || unset=(-p UnsetEnvironment=WAYLAND_DISPLAY -p UnsetEnvironment=DISPLAY)
        systemd-run --user --unit="$unit" -p KillMode=mixed -p TimeoutStopSec=240 -p UMask=0077 -p NoNewPrivileges=yes \
            "${unset[@]}" \
            -E QUINCE_ROOT="$QUINCE_ROOT" -E XDG_CONFIG_HOME="$XDG_CONFIG_HOME" -E XDG_DATA_HOME="$XDG_DATA_HOME" -E XDG_CACHE_HOME="$XDG_CACHE_HOME" \
            -E QUINCE_REIMS_KERNEL_70=1 ${port:+-E QUINCE_DEV_API_PORT=$port} \
            "$bin/quinced" || return 1
    fi
}
quince_t2_env "$@"
quince_t2_rc=$?
unset -f quince_t2_env
eval "unset quince_t2_rc; return $quince_t2_rc"
