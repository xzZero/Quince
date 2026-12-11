#!/bin/bash
# quinced end to end, sandboxed: own QUINCE_ROOT, XDG_RUNTIME_DIR and a free dev API port (never
# 17621), no reims-ctl (no VM starts). Usage: quinced-smoke-tests.sh <quinced>
set -u
bin=${1:?quinced}
[ -x "$bin" ] || { echo "FAIL: $bin is not an executable"; exit 1; }
base=${TMPDIR:?TMPDIR}
fail=0
pids=()
cleanup() {
    for p in "${pids[@]}"; do kill -KILL "$p" 2>/dev/null; done
    rm -rf "$base/smoke-$$" "$base/smoke2-$$" "$base/run-$$"
}
trap cleanup EXIT
ok() { echo "ok: $1"; }
bad() { echo "FAIL: $1"; fail=1; }

# A port p with p and p+1 (WebDAV) free and not 17621/17622.
pick_port() {
    local p
    for _ in $(seq 100); do
        p=$((20000 + RANDOM % 40000))
        if ! (exec 3<>"/dev/tcp/127.0.0.1/$p") 2>/dev/null && ! (exec 3<>"/dev/tcp/127.0.0.1/$((p + 1))") 2>/dev/null; then
            echo "$p"; return 0
        fi
    done
    return 1
}

run=$base/run-$$
mkdir -p "$run" && chmod 0700 "$run"
root=$base/smoke-$$
port=$(pick_port) || { echo "FAIL: no free port"; exit 1; }
lane() { exec env QUINCE_ROOT="$1" XDG_RUNTIME_DIR="$run" QUINCE_DEV_API_PORT="$2" "$bin"; }

code() {   # code <port> [root]: HTTP status of /api/health, with the root's token when given
    if [ -n "${2:-}" ]; then
        printf 'header = "Authorization: Bearer %s"\n' "$(cat "$2/runtime/config/api-token")" |
            curl -s -K - -m 3 -o /dev/null -w '%{http_code}' "http://127.0.0.1:$1/api/health"
    else
        curl -s -m 3 -o /dev/null -w '%{http_code}' "http://127.0.0.1:$1/api/health"
    fi
}
wait_401() {   # within 5 s
    for _ in $(seq 50); do [ "$(code "$1")" = 401 ] && return 0; sleep 0.1; done
    return 1
}
exit_within() {   # exit_within <pid> <tenths>: sets rc to the exit status, false on timeout
    for _ in $(seq "$2"); do
        kill -0 "$1" 2>/dev/null || { wait "$1"; rc=$?; return 0; }
        sleep 0.1
    done
    return 1
}

lane "$root" "$port" >"$base/smoke-$$.log" 2>&1 &
first=$!
pids+=("$first")
wait_401 "$port" && ok "health 401 without token" || bad "no 401 on port $port within 5 s"
[ "$(code "$port" "$root")" = 200 ] && ok "health 200 with token" || bad "health with token not 200"
[ "$(stat -c %a "$root/runtime/config/api-token")" = 600 ] && ok "token 0600" || bad "token mode"
[ "$(stat -c %a "$root")" = 700 ] && ok "data_root_private" || bad "root mode $(stat -c %a "$root")"

# The process keeps its name (ps, pgrep, killall); only the threads it spawns are named.
[ "$(cat /proc/"$first"/comm)" = quinced ] && ok "process name quinced" || bad "process name $(cat /proc/"$first"/comm)"
names=$(cat /proc/"$first"/task/*/comm)
for t in wsmac-supervise wsmac-appsync; do
    grep -qx "$t" <<<"$names" && ok "thread $t" || bad "no $t thread"
done
# No runtime in this root: the warm boot's state and ready-marker checks fail before its
# systemctl --user is-enabled, so nothing here touches the session's user manager.

lane "$root" "$port" >/dev/null 2>&1 &
second=$!
pids+=("$second")
if exit_within "$second" 20 && [ "$rc" = 0 ]; then ok "second instance exits 0"; else bad "second instance: ${rc:-timeout}"; fi

# Two lanes at once, each on its own port (ruling 17).
root2=$base/smoke2-$$
port2=$(pick_port) || { echo "FAIL: no free port"; exit 1; }
lane "$root2" "$port2" >/dev/null 2>&1 &
other=$!
pids+=("$other")
if wait_401 "$port2" && [ "$(code "$port" "$root")" = 200 ] && [ "$(code "$port2" "$root2")" = 200 ]; then
    ok "two lanes answer"
else
    bad "two lanes"
fi
kill -TERM "$other"

# quinced_sigterm_exits_zero
kill -TERM "$first"
if exit_within "$first" 50 && [ "$rc" = 0 ]; then ok "quinced_sigterm_exits_zero"; else bad "SIGTERM exit: ${rc:-timeout}"; fi
exit_within "$other" 50 || bad "second lane did not stop"
lane "$root" "$port" >"$base/smoke-$$.log" 2>&1 &
again=$!
pids+=("$again")
wait_401 "$port" && ok "rebinds at once" || { bad "no rebind"; cat "$base/smoke-$$.log"; }
kill -TERM "$again"
exit_within "$again" 50 || bad "restarted quinced did not stop"

out=$(env -u XDG_RUNTIME_DIR QUINCE_ROOT="$root" QUINCE_DEV_API_PORT="$port" timeout 5 "$bin" 2>&1)
rc=$?
if [ "$rc" = 1 ] && grep -q "XDG_RUNTIME_DIR is not set or not private" <<<"$out"; then
    ok "no XDG_RUNTIME_DIR: exit 1"
else
    bad "no XDG_RUNTIME_DIR: rc $rc, $out"
fi
rm -f "$base/smoke-$$.log"
exit $fail
