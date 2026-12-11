#!/usr/bin/env bash
# Manual T2 conformance run (P2 B4, M2.2; not in CTest or CI):
#   tests/t2/quince-conformance.sh <path-to-quince> [lane]
# Sources quince-t2-env.sh <lane> (default a), prints the guest's macOS version, one
# "PASS|FAIL|SKIP <case>" line per case, and exits with the number of failures.
# Guest pgrep patterns go through `quince -e`: without -e the words are joined and the guest
# shell would split '^sleep 100$' (ssh semantics, remote_command.cpp).

[ $# -ge 1 ] || { echo "usage: $0 <path-to-quince> [lane]" >&2; exit 2; }
Q=$(readlink -f "$1") || exit 2
[ -x "$Q" ] || { echo "not executable: $1" >&2; exit 2; }
LANE=${2:-a}
export QUINCE_T2_BIN=${QUINCE_T2_BIN:-$(dirname "$Q")}   # quinced next to quince (verify_api_listener)
. "$(dirname "$(readlink -f "$0")")/quince-t2-env.sh" "$LANE" || exit 2
T=$QUINCE_T2_TMP/conformance-$$
mkdir -p -m 0700 "$T" || exit 2
trap 'rm -rf "$T"' EXIT

fails=0
result() {   # result <PASS|FAIL|SKIP> <case> [detail]
    echo "$1 $2${3:+ ($3)}"
    [ "$1" = FAIL ] && fails=$((fails + 1))
    return 0
}
now_ms() { echo $(( $(date +%s%N) / 1000000 )); }
# guest_gone <pattern> <seconds>: true when no guest process matches within the time.
guest_gone() {
    local end=$(( SECONDS + $2 ))
    while :; do
        "$Q" -e pgrep -f "$1" >/dev/null 2>&1; [ $? -eq 1 ] && return 0
        [ $SECONDS -ge $end ] && return 1
        sleep 2
    done
}
# wait_pid <pid> <seconds>: waits for a child of this shell; sets rc; false on timeout.
wait_pid() {
    local end=$(( SECONDS + $2 ))
    while kill -0 "$1" 2>/dev/null && [ "$(ps -o stat= "$1" | cut -c1)" != Z ]; do
        [ $SECONDS -ge $end ] && return 1
        sleep 0.2
    done
    wait "$1"; rc=$?
    return 0
}
vm_state() {
    printf 'Authorization: Bearer %s\n' "$(cat "$QUINCE_ROOT/runtime/config/api-token")" |
        curl -s -m 10 -H @- "http://127.0.0.1:${QUINCE_DEV_API_PORT:-17621}/api/vm/status" |
        grep -o '"state":"[^"]*"' | cut -d'"' -f4
}

echo "lane $LANE: macOS $("$Q" sw_vers -productVersion)"

# 1
out=$("$Q" uname -a); rc=$?
[ $rc -eq 0 ] && [[ $out == *Darwin* ]] && [[ $out == *x86_64* ]] && result PASS 1-uname || result FAIL 1-uname "rc $rc: $out"

# 2
"$Q" exit 0; r0=$?; "$Q" false; r1=$?; "$Q" nosuchcmd_xyz 2>/dev/null; r127=$?
[ "$r0 $r1 $r127" = "0 1 127" ] && result PASS 2-exit-codes || result FAIL 2-exit-codes "got $r0 $r1 $r127"

# 3
out=$(echo x | "$Q" cat); rc=$?
[ $rc -eq 0 ] && [ "$out" = x ] && result PASS 3-stdin || result FAIL 3-stdin "rc $rc: $out"

# 4
head -c 1048576 /dev/urandom >"$T/in.bin"
a=$(sha256sum <"$T/in.bin" | cut -d' ' -f1)
b=$("$Q" cat <"$T/in.bin" | sha256sum | cut -d' ' -f1)
[ "$a" = "$b" ] && result PASS 4-1MiB || result FAIL 4-1MiB "sha256 differs"

# 5 pipe-mode Ctrl+C: setsid makes the job its own process group, so this script is not signalled.
setsid "$Q" sleep 100 </dev/null >"$T/out5" 2>&1 &
pid=$!
sleep 5
pgid=$(ps -o pgid= "$pid" | tr -d ' ')
t0=$(now_ms); kill -INT -- "-$pgid"
if wait_pid "$pid" 10; then
    ms=$(( $(now_ms) - t0 ))
    if [ $rc -eq 130 ] && guest_gone '^sleep 100$' 10; then result PASS 5-pipe-ctrl-c "rc 130 in ${ms} ms"
    else result FAIL 5-pipe-ctrl-c "rc $rc in ${ms} ms, guest sleep 100 left: $("$Q" -e pgrep -f '^sleep 100$' | tr '\n' ' ')"; fi
else
    result FAIL 5-pipe-ctrl-c "no exit within 10 s"; kill -9 "$pid" 2>/dev/null; wait "$pid" 2>/dev/null
fi

# 6 PTY-mode Ctrl+C: script(1) gives quince a terminal; ^C goes through the pty line discipline.
# util-linux 2.39 script with a piped stdin waits for its EOF and then exits 0, so quince's
# own code and exit time are printed inside the session.
t0=$(now_ms)
script -qfec "$(printf '%q' "$Q") sleep 100; echo QRC=\$? QMS=\$((\$(date +%s%N) / 1000000))" "$T/out6.log" \
    < <(sleep 5; printf '\003'; sleep 12) >/dev/null 2>&1
line=$(tr -d '\r' <"$T/out6.log" | grep -ao 'QRC=[0-9]* QMS=[0-9]*' | tail -1)
rc=${line#QRC=}; rc=${rc%% *}; qms=${line##*QMS=}
ms=$(( ${qms:-0} - t0 - 5000 ))
if [ "$rc" = 130 ] && [ $ms -le 10000 ] && guest_gone '^sleep 100$' 10; then result PASS 6-pty-ctrl-c "rc 130 in ${ms} ms after ^C"
else result FAIL 6-pty-ctrl-c "rc $rc, ${ms} ms after ^C, guest: $("$Q" -e pgrep -f '^sleep 100$' | tr '\n' ' ')"; fi

# 7 hard kill: the ssh child must die with quince, and the guest command within 60 s (L-222).
setsid "$Q" sleep 101 </dev/null >/dev/null 2>&1 &
pid=$!
sshpid=
for _ in $(seq 1 100); do sshpid=$(pgrep -x -P "$pid" ssh | head -1); [ -n "$sshpid" ] && break; sleep 0.2; done
sleep 2   # let the guest command start
if [ -z "$sshpid" ]; then
    result FAIL 7-hard-kill "no ssh child of quince"; kill -9 "$pid"; wait "$pid" 2>/dev/null
else
    kill -9 "$pid"; wait "$pid" 2>/dev/null
    gone=no; for _ in $(seq 1 25); do kill -0 "$sshpid" 2>/dev/null || { gone=yes; break; }; sleep 0.2; done
    if [ $gone = yes ] && guest_gone '^sleep 101$' 60; then result PASS 7-hard-kill "ssh $sshpid gone"
    else result FAIL 7-hard-kill "ssh $sshpid gone: $gone, guest: $("$Q" -e pgrep -f '^sleep 101$' | tr '\n' ' ')"; fi
fi

# 8 SIGTERM
timeout 5 "$Q" sleep 102 </dev/null >/dev/null 2>&1; rc=$?
if [ $rc -eq 124 ] && guest_gone '^sleep 102$' 10; then result PASS 8-sigterm
else result FAIL 8-sigterm "rc $rc, guest: $("$Q" -e pgrep -f '^sleep 102$' | tr '\n' ' ')"; fi

# 9 (G1)
out=$("$Q" -u root id -u); rc=$?
[ $rc -eq 0 ] && [ "$out" = 0 ] && result PASS 9-root || result FAIL 9-root "rc $rc: $out"

# 10
out=$("$Q" -e printf '%s|' 'a b' '$HOME'); rc=$?
[ $rc -eq 0 ] && [ "$out" = 'a b|$HOME|' ] && result PASS 10-exec-words || result FAIL 10-exec-words "rc $rc: $out"

# 11 idle: the VM stays running ("ready" is RtState::Running, runtime_host.cpp) during a quiet
# 300 s command (polled every 60 s).
"$Q" sleep 300 </dev/null >/dev/null 2>&1 &
pid=$!
states=
for _ in 1 2 3 4 5; do sleep 60; states="$states $(vm_state)"; done
wait "$pid"; rc=$?
[ $rc -eq 0 ] && [ "$(echo $states | tr ' ' '\n' | sort -u)" = ready ] && result PASS 11-idle "$states" ||
    result FAIL 11-idle "rc $rc, states:$states"

# 15 (D2) interop shim -> host route; needs a graphical host session.
if [ -z "${WAYLAND_DISPLAY:-}" ]; then
    result SKIP 15-interop "WAYLAND_DISPLAY unset"
else
    share=$HOME/Quince-share
    : >"$share/quince-t2-case15.txt"
    (cd "$share" && "$Q" xdg-open .) >/dev/null 2>&1; r1=$?
    "$Q" code --install-extension x >"$T/out15" 2>&1; r2=$?
    "$Q" xdg-open /Volumes/Quince-share/quince-t2-case15.txt >/dev/null 2>&1; r3=$?
    rm -f "$share/quince-t2-case15.txt"
    # `quince code .` opening VS Code is a T3 HUMAN-QUEUE check.
    [ "$r1 $r2 $r3" = "0 1 1" ] && result PASS 15-interop || result FAIL 15-interop "xdg-open . $r1, code --install-extension $r2 ($(head -c 200 "$T/out15")), xdg-open file $r3"
fi

echo "lane $LANE: $fails failure(s)"
exit $fails
