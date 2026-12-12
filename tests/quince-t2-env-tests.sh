#!/usr/bin/env bash
# quince-t2-env-tests.sh <quince-t2-env.sh>: lane a starts quinced with the session display, lanes b and c without.
# Stub systemd-run, systemctl and reims-ctl on PATH; sandbox HOME under $TMPDIR. Nothing real is started.
set -u
script=$(readlink -f "${1:?quince-t2-env.sh}")
work=$(mktemp -d "${TMPDIR:?}/t2-env-XXXXXX") || exit 1
trap 'rm -rf "$work"' EXIT
mkdir "$work/stubs" "$work/home"
log=$work/log
cat >"$work/stubs/systemd-run" <<STUB
#!/bin/sh
echo "\$*" >>"$log"
STUB
cat >"$work/stubs/systemctl" <<'STUB'
#!/bin/sh
case "$*" in *is-active*) exit 1 ;; *) exit 0 ;; esac
STUB
chmod +x "$work/stubs/"*
fail=0
run_lane() {  # lane
    : >"$log"
    (
        export HOME=$work/home PATH=$work/stubs:$PATH QUINCE_T2_BIN=$work/bin
        . "$script" "$1"
    ) || { echo "FAIL: lane $1 returned non-zero"; fail=1; }
}
run_lane a
grep -q 'unit=quinced ' "$log" || { echo "FAIL: lane a logged no systemd-run line"; fail=1; }
! grep -q UnsetEnvironment "$log" || { echo "FAIL: lane a still unsets environment"; fail=1; }
# Lane b: seeded by a stub reims-ctl and default-instance.
root=$work/home/Working_2/.quince-dev/t2/lane-b/data/quince
mkdir -p "$root/cache/cargo/bin" "$root/runtime/config"
printf '#!/bin/sh\necho quince-b\n' >"$root/cache/cargo/bin/reims-ctl"
chmod +x "$root/cache/cargo/bin/reims-ctl"
echo quince-b >"$root/runtime/config/default-instance"
run_lane b
for v in WAYLAND_DISPLAY DISPLAY; do
    grep -q -- "-p UnsetEnvironment=$v" "$log" || { echo "FAIL: lane b lacks UnsetEnvironment=$v"; fail=1; }
done
[ $fail = 0 ] && echo "ok: lane a gets the display, lane b stays headless"
exit $fail
