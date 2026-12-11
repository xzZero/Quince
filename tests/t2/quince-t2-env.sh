# Manual T2 helper (not in CTest or CI): `. tests/t2/quince-t2-env.sh <a|b|c>`.
# Exports one lane's T2 environment (P2 plan, Global Constraints: I20, I23) and starts the
# lane's transient quinced unit when it is not active. QUINCE_T2_BIN overrides the bin dir
# holding quinced (ruling F-11: ~/Working_2/.quince-dev/tmp/p2-build/bin).
# Sourced: every error path returns non-zero and never exits the caller's shell.

quince_t2_lane=${1:-a}
quince_t2_base=$HOME/Working_2/.quince-dev/t2
quince_t2_bin=${QUINCE_T2_BIN:-$HOME/Working_2/.quince-dev/tmp/p2-build/bin}
case $quince_t2_lane in
    a) quince_t2_dir=$quince_t2_base; quince_t2_unit=quinced; quince_t2_port= ;;
    b) quince_t2_dir=$quince_t2_base/lane-b; quince_t2_unit=quinced-b; quince_t2_port=17631 ;;
    c) quince_t2_dir=$quince_t2_base/lane-c; quince_t2_unit=quinced-c; quince_t2_port=17641 ;;
    *) echo "quince-t2-env: lane must be a, b or c" >&2; return 2 ;;
esac

export QUINCE_ROOT=$quince_t2_dir/data/quince
export XDG_DATA_HOME=$quince_t2_dir/data
export XDG_CONFIG_HOME=$quince_t2_dir/config
export XDG_CACHE_HOME=$quince_t2_dir/cache
export QUINCE_REIMS_KERNEL_70=1   # L-001 local 7.0 workaround (I20); product code never sets it
export QUINCE_T2_TMP=$quince_t2_dir/tmp
export QUINCE_T2_UNIT=$quince_t2_unit
if [ -n "$quince_t2_port" ]; then export QUINCE_DEV_API_PORT=$quince_t2_port; else unset QUINCE_DEV_API_PORT; fi
mkdir -p -m 0700 "$quince_t2_dir/config" "$quince_t2_dir/data" "$quince_t2_dir/cache" "$quince_t2_dir/tmp" || return 1

if [ "$quince_t2_lane" != a ]; then
    # Seeded by P1 V1 Step 4b's recipe (P4 T0's `lane up` automates it later).
    if ! REIMS_CTL_CONFIG_DIR=$QUINCE_ROOT/runtime/config/reims-ctl XDG_DATA_HOME=$QUINCE_ROOT/runtime \
            "$QUINCE_ROOT/cache/cargo/bin/reims-ctl" list 2>/dev/null | grep -qw "quince-$quince_t2_lane" ||
       [ "$(cat "$QUINCE_ROOT/runtime/config/default-instance" 2>/dev/null)" != "quince-$quince_t2_lane" ]; then
        echo "quince-t2-env: lane $quince_t2_lane is not seeded (P1 V1 Step 4b recipe: quince-$quince_t2_lane registered and default-instance)" >&2
        return 1
    fi
fi

if ! systemctl --user is-active --quiet "$quince_t2_unit"; then
    quince_t2_active=$(systemctl --user list-units --state=active --plain --no-legend 'quinced.service' 'quinced-*.service' | wc -l)
    if [ "$quince_t2_active" -ge 3 ]; then
        echo "quince-t2-env: three quinced lanes are active already; refusing a fourth" >&2
        return 1
    fi
    systemctl --user reset-failed "$quince_t2_unit" 2>/dev/null
    systemd-run --user --unit="$quince_t2_unit" -p KillMode=mixed -p TimeoutStopSec=240 -p UMask=0077 -p NoNewPrivileges=yes \
        -p UnsetEnvironment=WAYLAND_DISPLAY -p UnsetEnvironment=DISPLAY \
        -E QUINCE_ROOT="$QUINCE_ROOT" -E XDG_CONFIG_HOME="$XDG_CONFIG_HOME" -E XDG_DATA_HOME="$XDG_DATA_HOME" -E XDG_CACHE_HOME="$XDG_CACHE_HOME" \
        -E QUINCE_REIMS_KERNEL_70=1 ${quince_t2_port:+-E QUINCE_DEV_API_PORT=$quince_t2_port} \
        "$quince_t2_bin/quinced" || return 1
fi
