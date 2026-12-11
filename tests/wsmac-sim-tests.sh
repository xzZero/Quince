#!/bin/bash
# P7: wsmac-sim.sh (the iOS Simulator helper) with stubs for xcode-select, xcrun, xcodebuild,
# open and uname. $1: the script. Every stub logs "<name> <argv joined by |>" to $LOG, so the
# checks see exactly which words reached simctl.
set -u
script=$1
base=$(mktemp -d "${TMPDIR:-/tmp}/wsmac-sim-tests.XXXXXXXX")
cleanup() {
    case "$base" in */wsmac-sim-tests.*) rm -rf -- "$base" ;; *) exit 1 ;; esac
}
trap cleanup EXIT
fail=0
check() { "$@" || { echo "FAIL ($case): $*"; fail=1; }; }

mkdir -p "$base/bin" "$base/My App.app"
for t in xcrun xcodebuild open; do
    printf '#!/bin/sh\n(IFS="|"; printf "%%s\\n" "%s $*") >> "$LOG"\nexit ${%s_RC-0}\n' "$t" "$(echo "$t" | tr a-z A-Z)" > "$base/bin/$t"
done
printf '#!/bin/sh\n[ -n "$XCODE_DEV" ] && { echo "$XCODE_DEV"; exit 0; }; exit 2\n' > "$base/bin/xcode-select"
printf '#!/bin/sh\necho "${ARCH-x86_64}"\n' > "$base/bin/uname"
chmod +x "$base/bin/"*

# run <case> <args...>: sets rc, out (stdout and stderr) and LOG.
run() {
    case=$1; shift
    LOG=$base/$case.log; : > "$LOG"
    out=$(PATH="$base/bin:$PATH" LOG="$LOG" XCODE_DEV="${XCODE_DEV-/Applications/Xcode.app/Contents/Developer}" \
          sh "$script" "$@" 2>&1)
    rc=$?
}
logged() { grep -qxF -- "$1" "$LOG"; }

# usage: no command, unknown command, wrong argument counts: exit 2, nothing called.
for args in "" "frobnicate" "boot" "create onlyname" "screenshot dev"; do
    # shellcheck disable=SC2086
    run usage $args
    check test "$rc" = 2
    check test ! -s "$LOG"
done

# no_xcode: only the Command Line Tools selected: exit 3, simctl never runs.
XCODE_DEV=/Library/Developer/CommandLineTools run noxcode devices
check test "$rc" = 3
check grep -q 'wsmac --xcode-install' <<< "$out"
check test ! -s "$LOG"
XCODE_DEV= run noxcode2 runtimes
check test "$rc" = 3

# check: refuses a non-x86_64 guest; otherwise lists the runtimes.
ARCH=arm64 run check_arm check
check test "$rc" = 3
run check check
check test "$rc" = 0
check grep -qx 'arch=x86_64' <<< "$out"
check logged 'xcrun simctl|list|runtimes'

# get_runtime: always the universal variant, with or without a build version.
run getrt get-runtime
check logged 'xcodebuild -downloadPlatform|iOS|-architectureVariant|universal'
run getrt_v get-runtime 23A343
check logged 'xcodebuild -downloadPlatform|iOS|-architectureVariant|universal|-buildVersion|23A343'
run getrt_opt get-runtime -exportPath
check test "$rc" = 2
check test ! -s "$LOG"

# create: a name with spaces stays one word; an option-like word is refused.
run create create "my phone" "iPhone 17"
check logged 'xcrun simctl|create|my phone|iPhone 17'
run create_opt create -h "iPhone 17"
check test "$rc" = 2
check test ! -s "$LOG"

# boot: bootstatus -b then Simulator.app; a failed boot does not open the app.
run boot boot "my phone"
check test "$rc" = 0
check logged 'xcrun simctl|bootstatus|my phone|-b'
check logged 'open -a|Simulator'
XCRUN_RC=5 run boot_fail boot spike
check test "$rc" = 5
logged 'open -a|Simulator' && { echo "FAIL ($case): Simulator opened after a failed boot"; fail=1; }

# install: only an existing .app folder.
run install install booted "$base/My App.app"
check logged "xcrun simctl|install|booted|$base/My App.app"
run install_ipa install booted "$base/App.ipa"
check test "$rc" = 2
run install_missing install booted "$base/Missing.app"
check test "$rc" = 2
check test ! -s "$LOG"

# launch: app arguments pass through as words; the exit status is simctl's.
XCRUN_RC=7 run launch launch booted com.example.App --flag "two words"
check test "$rc" = 7
check logged 'xcrun simctl|launch|booted|com.example.App|--flag|two words'

# screenshot, shutdown all, delete one; never "delete all" or "delete unavailable" (FI4).
run shot screenshot booted "$base/s.png"
check logged "xcrun simctl|io|booted|screenshot|$base/s.png"
run shut shutdown all
check logged 'xcrun simctl|shutdown|all'
run del delete spike
check logged 'xcrun simctl|delete|spike'
run del_all delete all
check test "$rc" = 2
check test ! -s "$LOG"
run del_unavailable delete unavailable
check test "$rc" = 2
check test ! -s "$LOG"

[ "$fail" = 0 ] && echo "wsmac-sim-tests: ok"
exit $fail
