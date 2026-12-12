#!/usr/bin/env bash
# quince-t2-lane-tests.sh <quince-t2-lane.sh> <quince-t2-env.sh>: the T2 lane script against stub
# reims-ctl, qemu-img, ssh-free fakes, systemd-run, systemctl, curl, pgrep and quince. HOME is a
# sandbox under $TMPDIR; no real VM, lane or golden image is touched.
set -u
script=$(readlink -f "${1:?quince-t2-lane.sh}")
realenv=$(readlink -f "${2:?quince-t2-env.sh}")
work=$(mktemp -d "${TMPDIR:?}/t2-lane-XXXXXX") || exit 1
trap 'rm -rf "$work"' EXIT
fail=0
bad() { echo "FAIL: $*"; fail=1; }

fresh() {  # new sandbox: $H = HOME, stubs on PATH
    rm -rf "$work/h" "$work/stubs"; mkdir -p "$work/h" "$work/stubs" "$work/bin"
    H=$work/h; S=$work/stubs; Q=$H/Working_2/.quince-dev; G=$Q/vms/golden; T=$Q/t2
    mkdir -p "$G" "$T" "$Q/tmp"; : >"$work/log"; : >"$work/sdlog"; : >"$work/qlog"; : >"$work/imglog"
    printf 'date\tkind\twhat\twhere\tsize\tremove\n' >"$Q/LEDGER.tsv"
    echo "MemAvailable: 40000000 kB" >"$work/meminfo"; echo 0 >"$work/qemus"; rm -f "$work"/active-*
    cat >"$S/qemu-img" <<STUB
#!/bin/sh
echo "\$*" >>"$work/imglog"
[ "\$1" = create ] && for a; do last=\$a; done && echo overlay >"\$last"
exit 0
STUB
    cat >"$S/systemd-run" <<STUB
#!/bin/sh
echo "\$*" >>"$work/sdlog"
for a; do case \$a in --unit=*) u=\${a#--unit=} ;; esac; done
[ -n "\${STUB_QUINCED_DIES:-}" ] || touch "$work/active-\$u"
STUB
    cat >"$S/systemctl" <<STUB
#!/bin/sh
case "\$*" in
  *is-active*) for a; do u=\$a; done; [ -e "$work/active-\$u" ] ;;
  *stop*) for a; do u=\$a; done; rm -f "$work/active-\$u"; echo "\$*" >>"$work/sdlog" ;;
  *) exit 0 ;;
esac
STUB
    printf '#!/bin/sh\nexit 0\n' >"$S/curl"
    cat >"$S/pgrep" <<STUB
#!/bin/sh
# like procps: a -x pattern over 15 characters warns and matches nothing
case "\$*" in "-c -x qemu-system-x86") cat "$work/qemus" ;; *) exit 1 ;; esac
STUB
    printf '#!/bin/sh\nexit 0\n' >"$S/ss"
    cat >"$S/quince" <<STUB
#!/bin/sh
echo "\$*" >>"$work/qlog"
STUB
    printf '#!/bin/sh\nexit 0\n' >"$work/bin/quinced"
    chmod +x "$S"/* "$work/bin/quinced"
}
lane() {  # runs the script under the sandbox; extra env goes before via env(1)
    HOME=$H PATH=$S:$PATH QUINCE_T2_QEMU_IMG=$S/qemu-img QUINCE_T2_QUINCE=$S/quince QUINCE_T2_BIN=$work/bin \
        QUINCE_T2_MEMINFO=$work/meminfo QUINCE_T2_HEALTH_WAIT=3 TMPDIR=$work "$@"
}
mkgold() {  # slug marker: golden/<slug>-2026-01-01.{qcow2,fw,guest}
    local b=$G/$1-2026-01-01
    mkdir -p "$b.fw" "$b.guest"; echo "disk-$2" >"$b.qcow2"
    for f in opencore.qcow2 OVMF_CODE.fd OVMF_VARS.fd; do echo "$f-$2" >"$b.fw/$f"; done
    echo 15.7 >"$b.guest/macos"; echo '{}' >"$b.guest/runtime-ready.json"; echo key >"$b.guest/id_ed25519"
}

# --- argument and resource refusals
fresh; mkgold tahoe t
for x in a d; do
    lane "$script" lane up $x tahoe >/dev/null 2>&1; [ $? = 2 ] || bad "lane up $x must exit 2"
done
echo "MemAvailable: 18000000 kB" >"$work/meminfo"
out=$(lane "$script" lane up b tahoe 2>&1); rc=$?
{ [ $rc != 0 ] && [[ $out == *"12 GB"* ]]; } || bad "low memory not refused: $out"
echo "MemAvailable: 40000000 kB" >"$work/meminfo"; echo 3 >"$work/qemus"
out=$(lane "$script" lane up b tahoe 2>&1); rc=$?
{ [ $rc != 0 ] && [[ $out == *"3 qemu"* ]]; } || bad "3 qemu not refused: $out"
echo 0 >"$work/qemus"
[ ! -s "$work/sdlog" ] || bad "a refused lane started a unit"

# --- held disk.lock, lane down a, unseeded env
fresh; mkgold tahoe t; mkdir -p "$T"
( flock 9; sleep 4 ) 9>"$T/disk.lock" &
sleep 1
out=$(lane "$script" lane up b tahoe 2>&1); rc=$?
wait
{ [ $rc != 0 ] && [[ $out == *disk.lock* ]]; } || bad "held disk.lock not refused: $out"
lane "$script" lane down a >/dev/null 2>&1; [ $? = 2 ] || bad "lane down a must exit 2"
out=$(HOME=$H PATH=$S:$PATH QUINCE_T2_BIN=$work/bin bash -c ". \"$realenv\" b" 2>&1); rc=$?
{ [ $rc != 0 ] && [[ $out == *"not seeded"* ]]; } || bad "env must refuse an unseeded lane: $out"
HOME=$H PATH=$S:$PATH QUINCE_T2_BIN=$work/bin QUINCE_T2_UNSEEDED=1 bash -c ". \"$realenv\" b" >/dev/null 2>&1 || bad "QUINCE_T2_UNSEEDED must bypass the seed check"

# --- freeze
mkfrozen() {
    local r=$T/data/quince v c
    v=$r/runtime/reims-ctl/vms/inst1; c=$r/runtime/config/instances/inst1
    mkdir -p "$v" "$c/guest" "$r/cache/cargo/bin"
    echo vmdisk >"$v/disk.qcow2"; echo oc-stub >"$v/opencore.qcow2"; echo code-stub >"$v/OVMF_CODE.fd"; echo vars-stub >"$v/OVMF_VARS.fd"; echo junk >"$v/vm.toml"
    echo 15.6 >"$c/macos"; echo '{"ready":1}' >"$c/runtime-ready.json"; echo secret >"$c/guest/password"
    printf '#!/bin/sh\necho "$*" >>"%s"\nexit 0\n' "$work/log" >"$r/cache/cargo/bin/reims-ctl"; chmod +x "$r/cache/cargo/bin/reims-ctl"
}
fresh; mkfrozen
# final review I6: quince-default and an instance without guest/ are refused before any delete, mv or rm
out=$(lane "$script" freeze quince-default sequoia 2>&1); rc=$?
{ [ $rc != 0 ] && [[ $out == *"quince-default is never frozen"* ]]; } || bad "freeze of quince-default not refused: $out"
ci=$T/data/quince/runtime/config/instances/inst1
mv "$ci/guest" "$ci/guest.away"
out=$(lane "$script" freeze inst1 sequoia 2>&1); rc=$?
{ [ $rc != 0 ] && [[ $out == *"guest"* ]]; } || bad "freeze without guest/ not refused: $out"
[ -f "$T/data/quince/runtime/reims-ctl/vms/inst1/disk.qcow2" ] && [ ! -s "$work/log" ] && [ -z "$(ls "$G")" ] || bad "refused freeze touched files"
mv "$ci/guest.away" "$ci/guest"
printf '#!/bin/sh\ncase "$3" in *vms/golden*) echo 1 ;; *) echo 2 ;; esac\n' >"$S/stat"; chmod +x "$S/stat"
out=$(lane "$script" freeze inst1 sequoia 2>&1); rc=$?
{ [ $rc != 0 ] && [[ $out == *"device"* ]]; } || bad "freeze across devices not refused: $out"
[ -f "$T/data/quince/runtime/reims-ctl/vms/inst1/disk.qcow2" ] || bad "refused freeze still moved the disk"
rm -f "$S/stat"
lane "$script" freeze inst1 sequoia >/dev/null 2>&1 || bad "freeze failed"
d=$(date +%F); b=$G/sequoia-$d
[ "$(stat -c %a "$b.qcow2" 2>/dev/null)" = 444 ] || bad "golden image not 0444"
[ "$(cat "$b.qcow2" 2>/dev/null)" = vmdisk ] || bad "golden image content"
for f in opencore.qcow2:oc-stub OVMF_CODE.fd:code-stub OVMF_VARS.fd:vars-stub; do
    [ "$(cat "$b.fw/${f%%:*}" 2>/dev/null)" = "${f##*:}" ] || bad "fw ${f%%:*} not copied"
    [ "$(stat -c %a "$b.fw/${f%%:*}" 2>/dev/null)" = 444 ] || bad "fw ${f%%:*} not 0444"
done
[ "$(cat "$b.guest/macos" 2>/dev/null)" = 15.6 ] || bad "guest macos missing"
[ -f "$b.guest/runtime-ready.json" ] && [ -f "$b.guest/password" ] || bad "guest files missing"
[ "$(stat -c %a "$b.guest" "$b.guest/password" | tr '\n' ' ')" = "700 600 " ] || bad "guest modes"
[ ! -e "$G/sequoia-$d" ] || bad "bare golden dir made"
[ ! -e "$T/data/quince/runtime/reims-ctl/vms/inst1" ] && [ ! -e "$T/data/quince/runtime/config/instances/inst1" ] || bad "instance not removed"
grep -q 'delete inst1 --keep-files --yes' "$work/log" || bad "reims-ctl delete not called"
grep -q "rm -rf $b.qcow2 $b.guest $b.fw" "$Q/LEDGER.tsv" || bad "freeze ledger line"

# --- seed
fresh; mkgold tahoe tahoe; mkgold sequoia seq
mkdir -p "$G/tahoe-2025-01-01.fw"; echo old >"$G/tahoe-2025-01-01.fw/OVMF_VARS.fd"; echo old >"$G/tahoe-2025-01-01.qcow2"
lane "$script" seed x sequoia "$T/lane-b/inst" >/dev/null 2>&1 || bad "seed x sequoia failed"
i=$T/lane-b/inst/x
[ "$(cat "$i/OVMF_VARS.fd" 2>/dev/null)" = OVMF_VARS.fd-seq ] && [ "$(cat "$i/opencore.qcow2" 2>/dev/null)" = opencore.qcow2-seq ] || bad "seed firmware not from sequoia fw"
[ "$(stat -c %a "$i/OVMF_VARS.fd")" = 600 ] || bad "OVMF_VARS not 0600"
grep -q -- "-b $G/sequoia-2026-01-01.qcow2" "$work/imglog" || bad "overlay command lacks -b sequoia golden"
grep -q 'macos' <(ls "$T/lane-b/data/quince/runtime/config/instances/x") && [ -f "$T/lane-b/data/quince/runtime/config/instances/x/guest/id_ed25519" ] || bad "guest not copied"
grep -q -- "--import-in-place x $i" "$work/qlog" || bad "no import-in-place"
fresh; mkgold tahoe tahoe
lane "$script" seed y tahoe >/dev/null 2>&1 || bad "seed y tahoe failed"
grep -q 'memory_mib = 8192' "$T/inst/y/vm.toml" && grep -q 'cpus = 2' "$T/inst/y/vm.toml" && grep -q 'name = "y"' "$T/inst/y/vm.toml" || bad "vm.toml shape"
grep -q 'ssh_port = 54222' "$T/inst/y/vm.toml" || bad "first ssh port"
lane "$script" seed z tahoe >/dev/null 2>&1; grep -q 'ssh_port = 54223' "$T/inst/z/vm.toml" || bad "second seed must skip 54222"
grep -q "rm -rf $T/inst/y" "$Q/LEDGER.tsv" || bad "seed ledger line"

# --- lane env
fresh
printf '%s\n' 'export QUINCE_ROOT=$HOME/Working_2/.quince-dev/t2/lane-c/data/quince' 'export QUINCE_DEV_API_PORT=17641' 'export WAYLAND_DISPLAY=wl-0' >"$work/stubenv.sh"
out=$(lane env QUINCE_T2_ENV=$work/stubenv.sh WAYLAND_DISPLAY=wl-1 "$script" lane env c 2>&1)
[[ $out == *"QUINCE_ROOT=$H/Working_2/.quince-dev/t2/lane-c/data/quince"* && $out == *QUINCE_DEV_API_PORT=17641* ]] || bad "lane env exports: $out"
[[ $out != *WAYLAND_DISPLAY* ]] || bad "lane env leaks WAYLAND_DISPLAY"

# --- lane up
fresh; mkgold tahoe t
out=$(lane env STUB_QUINCED_DIES=1 QUINCE_T2_ENV=$realenv "$script" lane up b tahoe 2>&1); rc=$?
{ [ $rc = 3 ] && [[ $out == *"lanes need P1's test-only port override"* ]]; } || bad "dying quinced: rc=$rc $out"
[ ! -e "$T/lane-b/inst/quince-b" ] && [ ! -e "$T/lane-b/data/quince/runtime/config/instances/quince-b" ] || bad "instance dir or config left after failed start"
fresh; mkgold tahoe t
out=$(lane env QUINCE_T2_ENV=$realenv "$script" lane up b tahoe 2>&1) || bad "lane up b failed: $out"
grep -q -- '--unit=quinced-b' "$work/sdlog" || bad "no unit quinced-b"
for v in WAYLAND_DISPLAY DISPLAY; do grep -q -- "UnsetEnvironment=$v" "$work/sdlog" || bad "lane b lacks UnsetEnvironment=$v"; done
grep -q -- '--import-in-place quince-b' "$work/qlog" && grep -q -- '--set-default quince-b' "$work/qlog" || bad "quince log lacks import/set-default"
[ -e "$T/lane-b/inst/quince-b/disk.qcow2" ] || bad "overlay not under lane-b/inst/quince-b"
grep -q 'graphics = vmware-svga' "$T/lane-b/config/quince/quince.conf" || bad "quince.conf graphics"
lane env QUINCE_T2_ENV=$realenv "$script" lane down b >/dev/null 2>&1 || bad "lane down failed"
[ ! -e "$T/lane-b" ] || bad "lane down left lane-b"

[ $fail = 0 ] && echo "ok: quince-t2-lane"
exit $fail
