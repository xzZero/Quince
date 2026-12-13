#!/usr/bin/env bash
# P8 A2: packaging/appimage/AppRun on a fake APPDIR with stub binaries and a stub systemctl.
# Everything lives under $TMPDIR; nothing touches the real ~/.local or systemd.
set -u
# The caller's Quince and XDG locations must never reach AppRun: `uninstall --purge` deletes QUINCE_ROOT.
unset QUINCE_ROOT XDG_DATA_HOME XDG_CONFIG_HOME XDG_CACHE_HOME XDG_STATE_HOME
root=${1:-.}
AR=$root/packaging/appimage/AppRun
rc=0
fail() { echo "FAIL $*"; rc=1; }
t=${TMPDIR:-$HOME/Working_2/.quince-dev/tmp}/apprun.$$; rm -rf "$t"; mkdir -p "$t"
trap 'rm -rf "$t"' EXIT
[[ -x $AR ]] || { echo "FAIL $AR missing or not executable"; exit 1; }

A=$t/appdir; H=$t/home; mkdir -p "$A/usr/bin" "$A/usr/share/quince" "$A/usr/share/icons/hicolor/48x48/apps" "$t/bin" "$H" "$t/sys/class/drm" "$t/dev"
for n in quince quinced quince-manager quince-launch quince-debug; do
  printf '#!/bin/sh\n[ "$1" = --version ] && echo "Quince version: 0.2.0"\necho "STUB %s $*"\necho "K70=${QUINCE_REIMS_KERNEL_70-unset} LD=${LD_LIBRARY_PATH-unset} QEMU=${REIMS_CTL_QEMU-unset} SCOPE=${REIMS_CTL_SCOPE-unset}"\necho $$ >"${PIDFILE:-/dev/null}"\n' "$n" >"$A/usr/bin/$n"
  chmod +x "$A/usr/bin/$n"
done
cp "$root/packaging/systemd/quinced.service.in" "$A/usr/share/quince/"
# M9: AppRun runs from inside the AppDir, as in the image (an inherited APPDIR elsewhere is ignored).
cp "$AR" "$A/AppRun"; AR=$A/AppRun
echo png >"$A/usr/share/icons/hicolor/48x48/apps/quince.png"
cat >"$t/bin/systemctl" <<'SC'
#!/bin/sh
case "$*" in
  *is-active*) [ -e "$T/active" ]; exit $? ;;
  *" stop "*|*" start "*) echo "$* | image=$(tail -n1 "$DEST" 2>/dev/null)" >>"$T/syslog" ;;
  *) echo "$*" >>"$T/syslog" ;;
esac
exit 0
SC
cat >"$t/bin/ldconfig" <<'LC'
#!/bin/sh
cat "$T/ldconf"
LC
chmod +x "$t/bin/systemctl" "$t/bin/ldconfig"
printf '\tlibvulkan.so.1 (libc6,x86-64) => /x\n\tlibwebkitgtk-6.0.so.4 (libc6,x86-64) => /x\n\tlibadwaita-1.so.0 (libc6,x86-64) => /x\n\tlibxkbcommon.so.0 (libc6,x86-64) => /x\n\tlibusb-1.0.so.0 (libc6,x86-64) => /x\n' >"$t/ldconf"
for c in 0:0x8086 1:0x10de; do mkdir -p "$t/sys/class/drm/card${c%%:*}/device"; echo "${c#*:}" >"$t/sys/class/drm/card${c%%:*}/device/vendor"; done
: >"$t/dev/kvm"; : >"$t/dev/udmabuf"
DEST=$H/.local/share/quince/app/Quince.AppImage

# ar [VAR=val ...] -- args: AppRun in the sandbox (ARGV0 defaults to the AppImage's name).
ar() {
  local e=(); while [[ ${1:-} != -- ]]; do e+=("$1"); shift; done; shift
  env -u QUINCE_REIMS_KERNEL_70 -u LD_LIBRARY_PATH -u ARGV0 HOME="$H" XDG_DATA_HOME="$H/.local/share" XDG_CONFIG_HOME="$H/.config" \
    PATH="$t/bin:$PATH" APPDIR="$A" APPIMAGE="$t/src.AppImage" T="$t" DEST="$DEST" QUINCE_TEST_SYSFS="$t/sys" QUINCE_TEST_DEV="$t/dev" \
    QUINCE_TEST_UNAME=7.2.0-1 "${e[@]}" "$AR" "$@" 2>&1 </dev/null
}
echo "#!/bin/sh
echo new" >"$t/src.AppImage"; chmod 755 "$t/src.AppImage"
has() { grep -q -- "$2" <<<"$1" || fail "$3: no '$2' in: $1"; }

# apprun_dispatch
has "$(ar ARGV0=quince -- a b)" "STUB quince a b" dispatch-argv0
# `quince check` (the installed symlink) is the host check the docs name, not a guest command; more words go to the guest.
has "$(ar ARGV0=quince -- check)" "OK\|MISSING" quince-check-host
has "$(ar ARGV0=quince -- check x)" "STUB quince check x" quince-check-args
has "$(ar ARGV0=/x/y/quince-debug -- doctor)" "STUB quince-debug doctor" dispatch-path
has "$(ar ARGV0=Quince.AppImage -- quinced)" "STUB quinced $" dispatch-arg1
has "$(ar ARGV0=Quince.AppImage -- quince-launch x)" "STUB quince-launch x" dispatch-launch
has "$(ar ARGV0=Quince.AppImage --)" "STUB quince-manager" dispatch-none
has "$(ar ARGV0=Quince.AppImage -- --version)" "STUB quince --version" dispatch-version
out=$(ar ARGV0=Quince.AppImage -- bogus); code=$?
[[ $code == 2 ]] || fail "dispatch bogus: exit $code"; has "$out" "sage" dispatch-usage
# apprun_appdir_inherited (M9): a foreign APPDIR does not redirect the tools.
has "$(ar ARGV0=quince APPDIR="$t" -- x)" "STUB quince x" appdir-inherited
# apprun_execs: the stub is the same process AppRun was started as (a fork would leave pid != MainPID).
env ARGV0=quince PIDFILE="$t/pid" APPDIR="$A" "$AR" >/dev/null 2>&1 & p=$!; wait "$p"
[[ $(cat "$t/pid" 2>/dev/null) == "$p" ]] || fail "apprun_execs: stub pid $(cat "$t/pid" 2>/dev/null) != AppRun pid $p"

# apprun_kernel_rule
for k in 7.0.0-34-generic:1 7.0.0-44-generic:1 6.8.0-50-generic:1 7.2.0-1:unset 8.1.0:unset 7.10.0:unset; do
  has "$(ar ARGV0=quince QUINCE_TEST_UNAME="${k%%:*}" -- )" "K70=${k#*:} " "kernel ${k%%:*}"
done
has "$(ar ARGV0=quince QUINCE_TEST_UNAME=7.2.0-1 QUINCE_REIMS_KERNEL_70=0 -- )" "K70=0 " kernel-inherited
# apprun_kernel_rule_amd
mkdir -p "$t/sys/class/drm/card2/device"; echo 0x1002 >"$t/sys/class/drm/card2/device/vendor"
has "$(ar ARGV0=quince QUINCE_TEST_UNAME=7.0.0-44-generic -- )" "K70=unset " amd-70
out=$(ar QUINCE_TEST_UNAME=7.0.0-44-generic -- check); has "$out" "AMD GPU found: Quince needs Linux 7.2 or later with it (L-804)" amd-l804
out=$(ar QUINCE_TEST_UNAME=7.2.0-1 -- check); grep -q L-804 <<<"$out" && fail "amd 7.2 prints L-804"
rm -rf "$t/sys/class/drm/card2"
# apprun_no_ld_library_path
has "$(ar ARGV0=quince -- )" "LD=unset" no-ld
has "$(ar ARGV0=quince -- )" "QEMU=$A/usr/lib/quince/bin/qemu-system-x86_64" qemu-env
has "$(ar ARGV0=quinced -- )" "SCOPE=off" scope-off-for-quinced
has "$(ar ARGV0=quinced REIMS_CTL_SCOPE=on -- )" "SCOPE=off" scope-off-wins

# install_unit_execstart
mkdir -p "$(dirname "$DEST")"; echo old >"$DEST"; 
: >"$t/syslog"; out=$(ar -- install); code=$?
[[ $code == 0 ]] || fail "install exit $code: $out"
U=$H/.config/systemd/user/quinced.service
grep -qx "ExecStart=$DEST quinced" "$U" || fail "ExecStart: $(grep ExecStart "$U")"
# install_no_fuse (I3): no /dev/fuse, so the unit extracts and runs; with FUSE it does not.
grep -qx "Environment=APPIMAGE_EXTRACT_AND_RUN=1" "$U" || fail "no-FUSE unit lacks APPIMAGE_EXTRACT_AND_RUN"
: >"$t/dev/fuse"; printf '#!/bin/sh\n' >"$t/bin/fusermount3"; chmod +x "$t/bin/fusermount3"
ar -- install >/dev/null; grep -q APPIMAGE_EXTRACT_AND_RUN "$U" && fail "FUSE unit sets APPIMAGE_EXTRACT_AND_RUN"
grep -q "^NoNewPrivileges=" "$U" && fail "FUSE unit keeps NoNewPrivileges (fusermount3 is setuid)"
ar APPIMAGE_EXTRACT_AND_RUN=1 -- install >/dev/null; grep -qx "Environment=APPIMAGE_EXTRACT_AND_RUN=1" "$U" || fail "extract-and-run install lacks the unit variable"
grep -qx "NoNewPrivileges=yes" "$U" || fail "extract-and-run unit lost NoNewPrivileges"
# A2-4 (L-809): only the FUSE unit unmounts its dead mount after a stop, through the AppImage's stop-post.
: >"$t/dev/fuse"; ar -- install >/dev/null
grep -qx "ExecStopPost=-$DEST stop-post" "$U" || fail "FUSE unit lacks ExecStopPost: $(grep ExecStop "$U")"
ar APPIMAGE_EXTRACT_AND_RUN=1 -- install >/dev/null; grep -q "^ExecStopPost" "$U" && fail "extract-and-run unit has ExecStopPost"
# mount_record: quinced in a unit records its own mount, keyed by the invocation; nothing outside a unit or a mount.
id=0123456789abcdef0123456789abcdef id2=fedcba9876543210fedcba9876543210
M=$t/.mount_QuinceAb12Cd; ln -s "$A" "$M"; R=$t/run
ar ARGV0=quinced APPDIR="$M" INVOCATION_ID=$id XDG_RUNTIME_DIR="$R" -- >/dev/null
[[ $(cat "$R/quince/mount.$id" 2>/dev/null) == "$M" ]] || fail "quinced did not record its mount"
ar ARGV0=quince APPDIR="$M" INVOCATION_ID=$id2 XDG_RUNTIME_DIR="$R" -- >/dev/null
[[ -e $R/quince/mount.$id2 ]] && fail "quince (not quinced) recorded a mount"
ar ARGV0=quinced INVOCATION_ID=$id2 XDG_RUNTIME_DIR="$R" -- >/dev/null
[[ -e $R/quince/mount.$id2 ]] && fail "an APPDIR that is no .mount_Quince* was recorded"
ar ARGV0=quinced APPDIR="$M" INVOCATION_ID=../x XDG_RUNTIME_DIR="$R" -- >/dev/null
[[ $(ls -A "$R/quince") == "mount.$id" ]] || fail "a bad INVOCATION_ID was used as a file name: $(ls -A "$R/quince")"
# stop_post: unmounts exactly the recorded path of this invocation, then drops the record; another unit's stays.
printf '#!/bin/sh\necho "$*" >>"$T/fuselog"\n' >"$t/bin/fusermount3"; chmod +x "$t/bin/fusermount3"
printf '%s\n' "$t/.mount_QuinceOther" >"$R/quince/mount.$id2"; : >"$t/fuselog"
ar INVOCATION_ID=$id XDG_RUNTIME_DIR="$R" -- stop-post; code=$?
[[ $code == 0 && $(cat "$t/fuselog") == "-u -q $M" ]] || fail "stop-post: exit $code, fusermount3 got: $(cat "$t/fuselog")"
[[ ! -e $R/quince/mount.$id && -e $R/quince/mount.$id2 ]] || fail "stop-post records: own left or other removed"
: >"$t/fuselog"; ar INVOCATION_ID=$id XDG_RUNTIME_DIR="$R" -- stop-post; code=$?
[[ $code == 0 && ! -s $t/fuselog ]] || fail "stop-post without a record: exit $code, ran: $(cat "$t/fuselog")"
for bad in / "$H" "$t/.mount_Quince*" "relative/.mount_QuinceX" "$t/.mount_Other1"; do
  printf '%s\n' "$bad" >"$R/quince/mount.$id"; : >"$t/fuselog"
  ar INVOCATION_ID=$id XDG_RUNTIME_DIR="$R" -- stop-post >/dev/null
  [[ ! -s $t/fuselog ]] || fail "stop-post unmounted a bad record '$bad'"
done
ar XDG_RUNTIME_DIR="$R" -- stop-post >/dev/null; [[ ! -s $t/fuselog ]] || fail "stop-post without INVOCATION_ID ran fusermount3"
rm -rf "$R" "$M" "$t/fuselog"
rm -f "$t/dev/fuse" "$t/bin/fusermount3"; ar -- install >/dev/null
for n in quince quince-debug quince-launch quince-manager; do [[ $(readlink "$H/.local/bin/$n") == "$DEST" ]] || fail "symlink $n"; done
grep -q "Exec=$DEST quince-manager" "$H/.local/share/applications/io.github.xzzero.Quince.desktop" || fail desktop
[[ -f $H/.local/share/icons/hicolor/48x48/apps/quince.png ]] || fail icon
[[ $(cat "$DEST") == "$(cat "$t/src.AppImage")" && -x $DEST ]] || fail "installed copy"
has "$out" "MISSING\|OK" install-runs-check
grep -q "daemon-reload" "$t/syslog" || fail "no daemon-reload"
grep -q "stop" "$t/syslog" && fail "stopped an inactive unit"
# reinstall_stops_then_starts
echo old >"$DEST"; : >"$t/active"; : >"$t/syslog"; ar -- install >/dev/null
mapfile -t L <"$t/syslog"
[[ ${L[0]} == *" stop "*"image=old" ]] || fail "reinstall first: ${L[0]:-}"
[[ ${L[1]:-} == *daemon-reload* ]] || fail "reinstall second: ${L[1]:-}"
[[ ${L[2]:-} == *" start "*"image=echo new" ]] || fail "reinstall third: ${L[2]:-}"
rm -f "$t/active"

# Literal templating: an `&` (and other unit-hostile characters) in the install path is refused and writes nothing;
# a non-ASCII path lands verbatim in ExecStart and Exec.
for bad in 'a&b' 'a;b' 'a b' 'a$b' 'a%b'; do
  rm -rf "$H/.config/systemd/user/quinced.service"
  out=$(ar XDG_DATA_HOME="$t/$bad" -- install); code=$?
  [[ $code == 1 && ! -e $U && ! -e "$t/$bad" ]] || fail "unsafe path '$bad': exit $code, unit present=$([[ -e $U ]] && echo y || echo n)"
done
rm -f "$H/.local/bin"/quince*
UD="$t/dä-ü"; ar XDG_DATA_HOME="$UD" -- install >/dev/null; code=$?
[[ $code == 0 ]] || fail "unicode install exit $code"
grep -qxF "ExecStart=$UD/quince/app/Quince.AppImage quinced" "$U" || fail "unicode ExecStart: $(grep ExecStart "$U")"
grep -qxF "Exec=$UD/quince/app/Quince.AppImage quince-manager" "$UD/applications/io.github.xzzero.Quince.desktop" || fail "unicode Exec"
printf '[Service]\nExecStart=@QUINCED_PATH@' >"$A/usr/share/quince/quinced.service.in"   # no trailing newline
ar XDG_DATA_HOME="$UD" -- install >/dev/null; grep -qxF "ExecStart=$UD/quince/app/Quince.AppImage quinced" "$U" || fail "no-newline template"
cp "$root/packaging/systemd/quinced.service.in" "$A/usr/share/quince/"
rm -rf "$UD" "$H/.local/bin"/quince* "$U"
# A failed install restarts a unit it stopped.
: >"$t/active"; : >"$t/syslog"; chmod 000 "$t/src.AppImage"; rm -f "$H/.local/bin"/quince*
ar -- install >/dev/null; code=$?; chmod 755 "$t/src.AppImage"; rm -f "$t/active"
[[ $code == 1 ]] && grep -q " start " "$t/syslog" || fail "failed install did not restart the unit (exit $code)"
rm -rf "$H/.local/share/quince" "$H/.local/bin"/quince*
ar -- install >/dev/null
# uninstall_leaves_foreign_links / uninstall_keeps_data / purge
mkdir -p "$H/.local/share/quince/vms"; echo v >"$H/.local/share/quince/vms/x"
rm "$H/.local/bin/quince"; ln -s /elsewhere "$H/.local/bin/quince"
mkdir -p "$H/.local/share/applications"
printf '[Desktop Entry]\nX-Quince-Bundle=com.a\n' >"$H/.local/share/applications/quince.com.a.desktop"
printf '[Desktop Entry]\nX-Quince-Bundle=quince-install\n' >"$H/.local/share/applications/quince-install.desktop"
printf '[Desktop Entry]\nName=foreign\n' >"$H/.local/share/applications/quince.foreign.desktop"
# uninstall_removes_updater_files (N3): the previous version, the stage and the lock go too; the app dir with them.
AD=$H/.local/share/quince/app; echo prev >"$AD/Quince.AppImage.prev"; mkdir -p "$AD/.update/0.3.0"; echo x >"$AD/.update/0.3.0/f"
ln -sfn 0.3.0 "$AD/.update/ready"; : >"$AD/.update.lock"
# uninstall_waits_for_update (R2): while an update holds the lock, uninstall refuses and removes nothing.
( exec 8>>"$AD/.update.lock"; flock -n 8 && exec sleep 30 ) & holder=$!; sleep 0.3   # the holder is the process killed below
: >"$t/syslog"; out=$(ar -- uninstall); code=$?
kill "$holder" 2>/dev/null; wait "$holder" 2>/dev/null
[[ $code == 1 ]] || fail "uninstall during an update: exit $code"; has "$out" "an update is running; try again in a minute" uninstall-busy-msg
[[ -e $DEST && -e $AD/.update/ready && -e $AD/Quince.AppImage.prev && -e $U && ! -s $t/syslog ]] || fail "uninstall during an update removed something or stopped the unit"
: >"$t/syslog"; out=$(ar -- uninstall); code=$?
[[ $code == 0 ]] || fail "uninstall exit $code: $out"
[[ ! -e $AD/Quince.AppImage.prev && ! -e $AD/.update && ! -e $AD/.update.lock && ! -e $AD ]] || fail "uninstall left updater files: $(ls -A "$AD" 2>/dev/null)"
[[ -e $H/.local/share/quince/vms/x ]] || fail "uninstall removed data"
[[ $(readlink "$H/.local/bin/quince") == /elsewhere ]] || fail "foreign link removed"
[[ ! -e $H/.local/bin/quince-manager && ! -e $DEST && ! -e $U && ! -e $H/.local/share/applications/io.github.xzzero.Quince.desktop && ! -e $H/.local/share/icons/hicolor/48x48/apps/quince.png ]] || fail "uninstall left files"
grep -q "disable" "$t/syslog" && grep -q "daemon-reload" "$t/syslog" || fail "uninstall systemctl calls"
has "$out" "kept" uninstall-reports
# uninstall_integrate_remove (M6): the ssh entry goes, and the launchers quinced wrote; a foreign file stays.
has "$out" "STUB quince --integrate --remove" uninstall-integrate
[[ ! -e $H/.local/share/applications/quince.com.a.desktop && ! -e $H/.local/share/applications/quince-install.desktop ]] || fail "uninstall left quinced's launchers"
[[ -e $H/.local/share/applications/quince.foreign.desktop ]] || fail "uninstall removed a foreign launcher"
# purge_quince_root (M6): --purge deletes QUINCE_ROOT, not the default root; a bad QUINCE_ROOT is refused.
mkdir -p "$t/altroot/vms"
out=$(ar QUINCE_ROOT="$t/altroot" -- uninstall --purge --yes); code=$?
[[ $code == 0 && ! -e $t/altroot && -e $H/.local/share/quince/vms/x ]] || fail "purge QUINCE_ROOT: exit $code: $out"
for bad in rel / "$H"; do
  out=$(ar QUINCE_ROOT="$bad" -- uninstall --purge --yes); code=$?
  [[ $code == 1 && -e $H/.local/share/quince/vms/x ]] || fail "purge QUINCE_ROOT=$bad: exit $code"
done
out=$(ar -- uninstall --purge); code=$?
[[ $code == 1 && -e $H/.local/share/quince/vms/x ]] || fail "purge without --yes: exit $code"
out=$(ar -- uninstall --purge --yes); code=$?
[[ $code == 0 && ! -e $H/.local/share/quince ]] || fail "purge --yes: exit $code: $out"

# Auto-update (0.3.0): `update` on a stub curl (serves $t/rel, never the network) and a stub gpgv; the real sha256sum.
# `update --version <v>` only downloads, verifies and stages (.update/<v>, .update/ready -> <v>); `update --apply`
# (quinced's apply step) and stop-post swap a staged update in; one flock serialises them all.
UD=$H/.local/share/quince/app/.update; R=$t/rel; mkdir -p "$R" "${DEST%/*}"; : >"$A/usr/share/quince/release-key.gpg"
mkrel() {   # mkrel <ver> [<version it reports>] [<seconds its --version takes>]: the release files for <ver>
  printf '#!/bin/sh\nsleep %s\n[ "$1" = --version ] && echo "Quince version: %s"\n# GOOD\n' "${3:-0}" "${2:-$1}" >"$R/Quince-$1-x86_64.AppImage"
  (cd "$R" && sha256sum "Quince-$1-x86_64.AppImage" >"SHA256SUMS-$1.txt"); echo sig >"$R/SHA256SUMS-$1.txt.asc"
}
# The stub serves github.com/xzZero/Quince/releases/download/v*/<file> from $R. CURL_REDIRECT=<prefix>: the github.com
# URL answers a redirect to <prefix>/<file> (-w %{redirect_url}); a URL under a *.githubusercontent.com prefix serves
# the same file. CURL_FAIL=<suffix>: that download is cut short. CURL_SLOW: an AppImage download stalls.
cat >"$t/bin/curl" <<'CU'
#!/bin/bash
echo "$*" >"$T/curlargs"
out= url= w=; while (( $# )); do case $1 in -o) out=$2; shift ;; -A) echo "$2" >"$T/ua" ;; -w) w=$2; shift ;; https://*|http://*) url=$1 ;; esac; shift; done
echo "$url" >>"$T/curllog"
f=${url##*/}
[[ -n ${CURL_FAIL:-} && $url == *"$CURL_FAIL" ]] && { printf part >"$out"; exit 23; }
if [[ $url == https://github.com/xzZero/Quince/releases/download/v*/* && -n ${CURL_REDIRECT:-} ]]; then
  printf 'moved' >"$out"; [[ $w == '%{redirect_url}' ]] && printf '%s' "$CURL_REDIRECT/$f"; exit 0
fi
[[ ( $url == https://github.com/xzZero/Quince/releases/download/v*/* || $url == https://*.githubusercontent.com/* ) && -f $T/rel/$f ]] || exit 22
[[ -n ${CURL_SLOW:-} && $f == *.AppImage ]] && { printf PARTIAL >"$out"; sleep "$CURL_SLOW"; exit 28; }
cp "$T/rel/$f" "$out"
exit 0
CU
printf '#!/bin/sh\necho "$*" >>"$T/gpgvlog"\n[ -z "${GPGV_FAIL:-}" ]\n' >"$t/bin/gpgv"; chmod +x "$t/bin/curl" "$t/bin/gpgv"
left() { ls -A "$UD" 2>/dev/null | tr '\n' ' '; }
same_dest() { [[ $(cat "$DEST") == "$1" && $(left) == "${2:-}" ]] || fail "$3: installed copy $(head -c 20 "$DEST") or .update holds '$(left)' (want '${2:-}')"; }
staged_is() { [[ $(readlink "$UD/ready") == "$1" ]] && cmp -s "$UD/$1/Quince-$1-x86_64.AppImage" "$R/Quince-$1-x86_64.AppImage"; }
echo old >"$DEST"; rm -f "$DEST.prev"; mkrel 0.3.0
# update-bad-version: usage errors exit 2 and touch nothing
for a in "--version ../x" "--version 1.2junk" "--version 1.2" "--version" "" "--bogus" "--rollback --version 0.3.0" "--apply --version 0.3.0" "--version 0.3.0 --when-stopped"; do
  # shellcheck disable=SC2086
  ar -- update $a >/dev/null; code=$?; [[ $code == 2 ]] || fail "update $a: exit $code"
done
[[ ! -s $t/curllog ]] || fail "a bad version reached the download"
# update-verifies: a bad signature changes nothing and leaves nothing
out=$(ar GPGV_FAIL=1 -- update --version 0.3.0); code=$?
[[ $code == 1 ]] || fail "update-verifies: exit $code"; has "$out" "signature" update-verifies-msg; same_dest old "" update-verifies
grep -qE -- "^--keyring $A/usr/share/quince/release-key.gpg $UD/\.tmp\.[A-Za-z0-9]+/SHA256SUMS-0.3.0.txt.asc $UD/\.tmp\.[A-Za-z0-9]+/SHA256SUMS-0.3.0.txt$" "$t/gpgvlog" || fail "gpgv args: $(cat "$t/gpgvlog")"
has "$(cat "$t/ua")" "^Quince/0.2.0$" update-user-agent
has "$(cat "$t/curlargs")" "^-q " update-curl-ignores-curlrc
has "$(cat "$t/curlargs")" "--proto =https --max-redirs 0" update-curl-no-redirect
# update-unsigned: no .asc, nothing staged
mv "$R/SHA256SUMS-0.3.0.txt.asc" "$R/asc"; ar -- update --version 0.3.0 >/dev/null; code=$?
[[ $code == 1 ]] || fail "update-unsigned: exit $code"; same_dest old "" update-unsigned; mv "$R/asc" "$R/SHA256SUMS-0.3.0.txt.asc"
# update-sha-mismatch
cp "$R/SHA256SUMS-0.3.0.txt" "$t/sums"; printf '%064d  Quince-0.3.0-x86_64.AppImage\n' 0 >"$R/SHA256SUMS-0.3.0.txt"
out=$(ar -- update --version 0.3.0); code=$?; [[ $code == 1 ]] || fail "update-sha-mismatch: exit $code"
has "$out" "checksum" update-sha-msg; same_dest old "" update-sha-mismatch; cp "$t/sums" "$R/SHA256SUMS-0.3.0.txt"
# update-partial-download: curl cut short (23) leaves no partial file
ar CURL_FAIL=x86_64.AppImage -- update --version 0.3.0 >/dev/null; code=$?
[[ $code == 1 ]] || fail "update-partial-download: exit $code"; same_dest old "" update-partial-download
# update-version-check: a verified file that is not Quince <v> is refused
mkrel 0.3.0 0.2.9; ar -- update --version 0.3.0 >/dev/null; code=$?
[[ $code == 1 ]] || fail "update-version-check: exit $code"; same_dest old "" update-version-check
# update-version-timeout (R3): a new AppImage whose --version hangs is a verify failure after the bound (60 s; 2 s here)
mkrel 0.3.0 0.3.0 30; t0=$SECONDS
out=$(ar QUINCE_TEST_VERSION_TIMEOUT=2 -- update --version 0.3.0); code=$?
[[ $code == 1 ]] || fail "update-version-timeout: exit $code"; same_dest old "" update-version-timeout
(( SECONDS - t0 < 20 )) || fail "update-version-timeout: took $((SECONDS - t0)) s"
# update-redirect-host: a redirect is read before it is followed (--max-redirs 0, %{redirect_url}); only https to
# *.githubusercontent.com is followed, at most 3 hops. A refused target is never requested.
mkrel 0.3.0
for to in https://evil.example "https://evil.example/a.githubusercontent.com" "https://u@objects.githubusercontent.com.evil.example" \
          "http://objects.githubusercontent.com" "https://githubusercontent.com" "https://objects.githubusercontent.com:8443"; do
  : >"$t/curllog"; out=$(ar CURL_REDIRECT="$to" -- update --version 0.3.0); code=$?
  [[ $code == 1 ]] || fail "update-redirect-host $to: exit $code"; has "$out" "redirect" update-redirect-msg; same_dest old "" "update-redirect-host $to"
  grep -q -- "^$to" "$t/curllog" && fail "update-redirect-host: the refused target $to was requested"
done
# update-stages: verified and staged, nothing swapped, the unit never restarted by the verb; GitHub's file host serves it
: >"$t/syslog"; : >"$t/curllog"
out=$(ar CURL_REDIRECT=https://release-assets.githubusercontent.com/github-production-release-asset/1 -- update --version 0.3.0); code=$?
[[ $code == 0 ]] && staged_is 0.3.0 || fail "update-stages: exit $code: $out ($(left))"
has "$out" "Quince 0.3.0 is ready." update-staged-msg; same_dest old "0.3.0 ready " update-stages-no-swap
[[ ! -s $t/syslog ]] || fail "update restarted the unit: $(cat "$t/syslog")"
[[ $(grep -c "^https://release-assets.githubusercontent.com/" "$t/curllog") == 3 ]] || fail "update-stages: downloads: $(cat "$t/curllog")"
grep -vE "^https://(github.com/xzZero/Quince/releases/download/v0.3.0/|release-assets.githubusercontent.com/)" "$t/curllog" && fail "update fetched another URL"
# a second request for the staged version does not download again (it verifies again)
: >"$t/curllog"; ar -- update --version 0.3.0 >/dev/null; [[ ! -s $t/curllog ]] && staged_is 0.3.0 || fail "staged update downloaded again"
# update-keeps-good-stage (I1): a newer version that fails to verify leaves the staged 0.3.0 alone and its own dir gone
mkrel 0.3.1; ar GPGV_FAIL=1 -- update --version 0.3.1 >/dev/null; code=$?
[[ $code == 1 ]] && staged_is 0.3.0 && [[ $(left) == "0.3.0 ready " ]] || fail "a failed update dropped the good stage: exit $code ($(left))"
# update-cleans (I1): orphans of crashed runs and an older stage go once a newer version verifies
mkdir -p "$UD/.tmp.crashed" "$UD/0.2.9"; echo x >"$UD/.tmp.crashed/Quince-0.3.1-x86_64.AppImage"
ar -- update --version 0.3.1 >/dev/null; code=$?
[[ $code == 0 ]] && staged_is 0.3.1 && [[ $(left) == "0.3.1 ready " ]] || fail "update-cleans: exit $code ($(left))"
# update-concurrent (C1): a second run while one holds the lock is refused at once; the stage is always a verified file
mkrel 0.3.2 0.3.2 3
ar -- update --version 0.3.2 >"$t/a.out" 2>&1 & pa=$!
sleep 1.5
out=$(ar CURL_SLOW=10 -- update --version 0.3.2); code=$?
wait "$pa"; ca=$?
[[ $code == 1 ]] || fail "update-concurrent: the second run was not refused: exit $code: $out"; has "$out" "another update" update-concurrent-msg
[[ $ca == 0 ]] && staged_is 0.3.2 && grep -q GOOD "$UD/0.3.2/Quince-0.3.2-x86_64.AppImage" || fail "update-concurrent: first run exit $ca: $(cat "$t/a.out"); stage: $(left)"
same_dest old "0.3.2 ready " update-concurrent-no-swap
# update-apply: swaps the staged file in (old kept as .prev), drops the stage, restarts the unit if it runs
: >"$t/syslog"; out=$(ar -- update --apply); code=$?
[[ $code == 0 ]] && cmp -s "$DEST" "$R/Quince-0.3.2-x86_64.AppImage" && [[ $(cat "$DEST.prev") == old && -x $DEST ]] || fail "update-apply: exit $code: $out"
same_dest "$(cat "$R/Quince-0.3.2-x86_64.AppImage")" "" update-apply-cleans
grep -q -- "--no-block try-restart quinced.service" "$t/syslog" || fail "update-apply: no restart: $(cat "$t/syslog")"
ar -- update --apply >/dev/null; [[ $? == 1 ]] || fail "update --apply with nothing staged"
# update-apply-busy: apply waits for no lock: refused while an update runs
mkrel 0.3.3 0.3.3 3; ar -- update --version 0.3.3 >/dev/null 2>&1 & pa=$!; sleep 1.5
out=$(ar -- update --apply); code=$?; wait "$pa"
[[ $code == 1 ]] || fail "update --apply during an update: exit $code"; has "$out" "another update" update-apply-busy-msg
# stop-post: a staged file that no longer verifies is not applied (stop-post still exits 0); a good one is
ar GPGV_FAIL=1 -- stop-post >/dev/null; code=$?
[[ $code == 0 && -z $(left) ]] && cmp -s "$DEST" "$R/Quince-0.3.2-x86_64.AppImage" || fail "stop-post with a bad staged update: exit $code ($(left))"
ar -- update --version 0.3.3 >/dev/null; : >"$t/syslog"; ar -- stop-post >/dev/null; code=$?
[[ $code == 0 ]] && cmp -s "$DEST" "$R/Quince-0.3.3-x86_64.AppImage" && cmp -s "$DEST.prev" "$R/Quince-0.3.2-x86_64.AppImage" || fail "stop-post did not apply the staged update"
[[ -z $(left) && ! -s $t/syslog ]] || fail "stop-post left the stage or restarted the unit ($(left))"
mkdir -p "$UD"; ln -sfn ../../../x "$UD/ready"; ar -- stop-post >/dev/null; [[ ! -e $UD/ready ]] || fail "stop-post kept a bad ready link"
# update-rollback: .prev and the installed file trade places; a pending staged update is dropped
ar -- update --version 0.3.3 >/dev/null 2>&1
out=$(ar -- update --rollback); code=$?
[[ $code == 0 ]] && cmp -s "$DEST" "$R/Quince-0.3.2-x86_64.AppImage" && cmp -s "$DEST.prev" "$R/Quince-0.3.3-x86_64.AppImage" || fail "update-rollback: exit $code: $out"
[[ ! -e $UD/ready ]] || fail "rollback kept a staged update"
rm -f "$DEST.prev"; ar -- update --rollback >/dev/null; [[ $? == 1 ]] || fail "rollback without .prev"
# not installed: nothing to update
rm -f "$DEST"; ar -- update --version 0.3.0 >/dev/null; [[ $? == 1 && ! -e $DEST ]] || fail "update without an install"
# update-real-gpgv: the real gpgv on a release signed by a throwaway test key (tests/fixtures/update; its secret
# key was deleted after signing). The built-in keyring path is the same; only its content is the test key.
rm -f "$t/bin/gpgv"; F=$root/tests/fixtures/update
if command -v gpg >/dev/null && command -v gpgv >/dev/null; then
  cp "$F"/*-9.9.9* "$R/"; echo old >"$DEST"; rm -rf "$UD"
  gpg --batch --dearmor <"$root/packaging/release-key.asc" >"$A/usr/share/quince/release-key.gpg"
  ar -- update --version 9.9.9 >/dev/null; code=$?   # the owner's key: the test signature is refused
  [[ $code == 1 ]] || fail "real gpgv accepted a signature by another key: exit $code"; same_dest old "" real-gpgv-other-key
  gpg --batch --dearmor <"$F/test-key.asc" >"$A/usr/share/quince/release-key.gpg"
  echo "# x" >>"$R/SHA256SUMS-9.9.9.txt"; ar -- update --version 9.9.9 >/dev/null; code=$?
  [[ $code == 1 ]] || fail "real gpgv accepted an altered SHA256SUMS: exit $code"; same_dest old "" real-gpgv-altered
  cp "$F/SHA256SUMS-9.9.9.txt" "$R/"; out=$(ar -- update --version 9.9.9 && ar -- update --apply); code=$?
  [[ $code == 0 ]] && cmp -s "$DEST" "$F/Quince-9.9.9-x86_64.AppImage" || fail "real gpgv: a good release was not installed: exit $code: $out"
else
  fail "update-real-gpgv: gpg and gpgv are needed"
fi
rm -rf "$H/.local/share/quince" "$t/curllog" "$t/gpgvlog" "$t/bin/curl" "$A/usr/share/quince/release-key.gpg"

# check
printf '\tlibvulkan.so.1 (libc6,x86-64) => /x\n\tlibadwaita-1.so.0 (libc6,x86-64) => /x\n' >"$t/ldconf"
out=$(ar -- check); code=$?
has "$out" "sudo apt install .*libwebkitgtk-6.0-4" check-apt; has "$out" "MISSING.*libwebkitgtk-6.0.so.4" check-missing
has "$out" "sudo apt install .*libxkbcommon0" check-apt-xkb; has "$out" "MISSING.*libxkbcommon.so.0" check-missing-xkb   # P6 N2a
has "$out" "sudo apt install .*libusb-1.0-0" check-apt-usb; has "$out" "MISSING.*libusb-1.0.so.0" check-missing-usb   # U-1: QEMU usb-host
grep -q wl-clipboard <<<"$out" && fail "check names wl-clipboard"
# check_host_libs (I1): every host library the bundle lists is checked; only the missing one is reported.
printf 'libz.so.1\nlibquincetest.so.9\nlibvulkan.so.1\n' >"$A/usr/share/quince/host-libs.txt"
printf '\tlibz.so.1 (libc6,x86-64) => /x\n' >>"$t/ldconf"
out=$(ar -- check); has "$out" "MISSING  libquincetest.so.9" check-host-lib
grep -q "MISSING.*libz.so.1" <<<"$out" && fail "check reports a present host lib"
[[ $(grep -c "libvulkan.so.1" <<<"$out") == 1 ]] || fail "check reports libvulkan twice"
[[ $code == 0 ]] || fail "check with only desktop libs missing: exit $code"
chmod 000 "$t/dev/kvm"; ar -- check >/dev/null; [[ $? == 1 ]] || fail "check without kvm should exit 1"
has "$(ar -- check)" "sudo usermod -aG kvm" check-usermod
exit $rc
