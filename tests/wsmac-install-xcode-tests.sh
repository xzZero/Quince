#!/bin/bash
# P4 X1: the Xcode part of wsm-install.sh (zsh) is kept POSIX between "# >>> sh-testable" and
# "# <<< sh-testable"; this runs that part under sh with stubs that log their argv.
# $1: wsm-install.sh
set -u
base=$(mktemp -d "${TMPDIR:-/tmp}/wsmac-install-xcode-tests.XXXXXXXX")
cleanup() {
    case "$base" in */wsmac-install-xcode-tests.*) rm -rf -- "$base" ;; *) exit 1 ;; esac
}
trap cleanup EXIT
sed -n '/^# >>> sh-testable/,/^# <<< sh-testable/p' "$1" > "$base/part.sh"
fail=0
check() { "$@" || { echo "FAIL ($case): $*"; fail=1; }; }
grep -q '^xcode_first_launch()' "$base/part.sh" || { echo "FAIL: no xcode_first_launch in the sh-testable part"; exit 1; }

mkdir -p "$base/bin" "$base/Xcode.app/Contents/Developer/usr/bin" "$base/Xcode.app/Contents/MacOS"
for t in sudo xcode-select dseditgroup lipo; do
    printf '#!/bin/sh\nprintf "%%s\\n" "%s $*" >> "$LOG"\n' "$t" > "$base/bin/$t"
done
printf '[ "$1" = -n ] && shift\nexec "$@"\n' >> "$base/bin/sudo"
printf 'echo "$LIPO_ARCHS"\n' >> "$base/bin/lipo"
printf '#!/bin/sh\nprintf "%%s\\n" "xcodebuild $*" >> "$LOG"\n' > "$base/Xcode.app/Contents/Developer/usr/bin/xcodebuild"
chmod +x "$base/bin/"* "$base/Xcode.app/Contents/Developer/usr/bin/xcodebuild"
# /usr/sbin/DevToolsSecurity and /usr/libexec/PlistBuddy are absolute paths: missing here, harmless.

# run <case> <WSM_XCODE_LICENSE> <WSM_XCODE_IOS> <function> <args...>
run() {
    case=$1; shift
    LOG=$base/$case.log; : > "$LOG"
    out=$(PATH="$base/bin:$PATH" LOG="$LOG" WSM_XCODE_LICENSE="$1" WSM_XCODE_IOS="$2" LIPO_ARCHS="${LIPO_ARCHS-}" \
          sh -c '. "$0"; stage() { echo "STAGE $*" >&2; }; "$@"' "$base/part.sh" "${@:3}" 2>&1)
    rc=$?
}

# xcode_license_only_when_asked
run none "" "" xcode_first_launch "$base/Xcode.app"
check grep -q "^xcode-select -s $base/Xcode.app/Contents/Developer" "$LOG"
check test "$(grep -c -- '-license\|-runFirstLaunch\|-downloadPlatform' "$LOG")" = 0
check grep -q 'STAGE Xcode is installed. Open it once in macOS to accept its licence.' <<< "$out"

run accept accept "" xcode_first_launch "$base/Xcode.app"
check grep -qx 'xcodebuild -license accept' "$LOG"
check grep -qx 'xcodebuild -runFirstLaunch' "$LOG"
check test "$(grep -c -- '-downloadPlatform' "$LOG")" = 0

run ios accept 1 xcode_first_launch "$base/Xcode.app"
check grep -qx 'xcodebuild -downloadPlatform iOS -architectureVariant universal' "$LOG"
check test "$(grep -c '^sudo .*-downloadPlatform' "$LOG")" = 0   # as the user, not root

run ios-no-consent "" 1 xcode_first_launch "$base/Xcode.app"
check test "$(grep -c -- '-downloadPlatform\|-license' "$LOG")" = 0

# intel_runnable: Apple silicon only refused (Xcode 27 may be), universal and unknown pass.
printf '#!/bin/sh\necho Xcode\n' > "$base/PlistBuddy"; chmod +x "$base/PlistBuddy"
export WSM_PLISTBUDDY=$base/PlistBuddy
LIPO_ARCHS='arm64' run armonly "" "" intel_runnable "$base/Xcode.app"
check test "$rc" = 1
check grep -q "^ERROR Xcode.app is built only for Apple silicon Macs (arm64)" <<< "$out"
check grep -qx "lipo -archs $base/Xcode.app/Contents/MacOS/Xcode" "$LOG"
LIPO_ARCHS='x86_64 arm64' run universal "" "" intel_runnable "$base/Xcode.app"
check test "$rc" = 0
LIPO_ARCHS='' run unknown "" "" intel_runnable "$base/Xcode.app"
check test "$rc" = 0
[ "$fail" = 0 ] && echo "wsmac-install-xcode-tests: ok"
exit $fail
