#!/usr/bin/env bash
# quinced-unit-check.sh <quinced.service> <quinced-dev.service> <built quinced>
# The installed unit keeps its hardening and carries no dev override (ruling 17); the dev copy verifies.
set -u
unit=${1:?installed unit}
dev=${2:?dev unit}
bin=${3:?built quinced}
fail=0
need() { grep -Eq "$2" "$1" || { echo "FAIL: $1 lacks $2"; fail=1; }; }
for f in "$unit" "$dev"; do
    need "$f" '^KillMode=mixed$'
    need "$f" '^TimeoutStopSec=240$'
    need "$f" '^UMask=0077$'
    need "$f" '^NoNewPrivileges=yes$'
    if grep -q "^UnsetEnvironment" "$f"; then echo "FAIL: $f unsets the display (quinced connects to Wayland, P3)"; fail=1; fi
    need "$f" '^ExecStart=/.*/quinced$'
    need "$f" '^WantedBy=default.target$'
    if grep -Eq 'QUINCE_DEV_|QUINCE_ROOT' <(grep -v '^#' "$f"); then echo "FAIL: $f sets a dev/root variable"; fail=1; fi
done
exec_start=$(sed -n 's/^ExecStart=//p' "$dev")
if [ "$exec_start" != "$bin" ] || [ ! -x "$exec_start" ]; then echo "FAIL: dev ExecStart '$exec_start' is not the built $bin"; fail=1; fi
if ! command -v systemd-analyze >/dev/null; then
    echo "skip: systemd-analyze verify (no systemd-analyze)"
elif [ "$fail" = 0 ]; then
    systemd-analyze --user verify "$dev" || fail=1
fi
exit $fail
