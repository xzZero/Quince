#!/bin/bash
# P4 D1: wsmac-devtools.sh (Command Line Tools and MacPorts) with stubs for every macOS tool.
# $1: the script. Each case runs it with "sh -s" under its own WSMAC_TEST_ROOT, variables first on
# stdin as devtools_stdin sends them. Every stub logs "<name> <argv>" to $WSMAC_STUB_LOG.
set -u
script=$1
base=$(mktemp -d "${TMPDIR:-/tmp}/wsmac-devtools-tests.XXXXXXXX")
cleanup() {
    case "$base" in */wsmac-devtools-tests.*) rm -rf -- "$base" ;; *) exit 1 ;; esac
}
trap cleanup EXIT
fail=0
check() { "$@" || { echo "FAIL ($case): $*"; fail=1; }; }

pkg_bytes='fake macports pkg'
pkg_sha=$(printf '%s' "$pkg_bytes" | sha256sum | cut -d' ' -f1)

# stub <dir> <name> <body>: an executable that logs its argv, then runs body.
stub() {
    printf '#!/bin/sh\nprintf "%%s\\n" "%s $*" >> "$WSMAC_STUB_LOG"\n%s\n' "$2" "$3" > "$1/$2"
    chmod +x "$1/$2"
}

# setup <case> [clt] [port] [brew]: a fresh root with stubs; each word marks that tool as present.
setup() {
    case=$1
    r=$base/$case
    mkdir -p "$r/bin" "$r/tmp" "$r/etc/paths.d" "$r/usr/local/bin" "$r/opt/local/bin" "$r/Library/Developer/CommandLineTools/usr/bin"
    : > "$r/log"
    local b=$r/bin
    stub "$b" xcode-select '[ -x "$WSMAC_TEST_ROOT/Library/Developer/CommandLineTools/usr/bin/git" ] && { echo /Library/Developer/CommandLineTools; exit 0; }; exit 2'
    stub "$b" softwareupdate 'if [ "$1" = -l ]; then printf "%s\n" "Software Update found the following new or updated software:" "* Label: Command Line Tools for Xcode-16.4" "	Title: Command Line Tools for Xcode, Version: 16.4" "* Label: Command Line Tools for Xcode-26.1" "	Title: Command Line Tools for Xcode, Version: 26.1"; exit 0; fi
[ -e "$WSMAC_TEST_ROOT/tmp/.com.apple.dt.CommandLineTools.installondemand.in-progress" ] || { echo "no marker" >> "$WSMAC_STUB_LOG"; exit 9; }
printf "#!/bin/sh\nexit 0\n" > "$WSMAC_TEST_ROOT/Library/Developer/CommandLineTools/usr/bin/git"; chmod +x "$WSMAC_TEST_ROOT/Library/Developer/CommandLineTools/usr/bin/git"'
    stub "$b" sw_vers '[ "$1" = -productVersion ] && echo "$SW_VERS"; exit 0'
    stub "$b" curl 'while [ $# -gt 0 ]; do [ "$1" = -o ] && { shift; printf "%s" "$CURL_BYTES" > "$1"; }; shift; done; exit 0'
    stub "$b" shasum 'printf "%s  %s\n" "$(sha256sum < "$3" | cut -d" " -f1)" "$3"'
    stub "$b" pkgutil 'if [ "$1" = --check-signature ]; then printf "%s\n" "Package \"MacPorts.pkg\":" "   Status: signed by a developer certificate issued by Apple for distribution" "   Certificate Chain:" "    1. Developer ID Installer: $SIGNER" "       Expires: 2030-01-01" "    2. Developer ID Certification Authority"; exit 0; fi
[ "$1" = --pkg-info ] && printf "%s\n" "package-id: com.apple.pkg.CLTools_Executables" "version: 26.1.0.0.1.1761104275"; exit 0'
    stub "$b" installer 'printf "#!/bin/sh\nprintf \"%%s\\\\n\" \"port \$*\" >> \"\$WSMAC_STUB_LOG\"\n[ \"\$1\" = version ] && echo \"Version: 2.12.7\"\nexit 0\n" > "$WSMAC_TEST_ROOT/opt/local/bin/port"; chmod +x "$WSMAC_TEST_ROOT/opt/local/bin/port"'
    stub "$b" tee 'cat > "$1"'
    for t in git clang python3; do stub "$b" $t 'exit 99'; done
    # sudo: logs, then runs the rest (WSMAC_SUDO is "sudo -n").
    stub "$b" sudo '[ "$1" = -n ] && shift; exec "$@"'
    case " $* " in *" clt "*) printf '#!/bin/sh\nexit 0\n' > "$r/Library/Developer/CommandLineTools/usr/bin/git"; chmod +x "$r/Library/Developer/CommandLineTools/usr/bin/git" ;; esac
    case " $* " in *" port "*) stub "$r/opt/local/bin" port '[ "$1" = version ] && echo "Version: 2.12.7"; exit 0' ;; esac
    case " $* " in *" brew "*) stub "$r/usr/local/bin" brew '[ "$1" = --version ] && echo "Homebrew 6.0.22"; exit 0' ;; esac
}

# run <consent> <sha> <team>: runs the script; sets rc and out. SW_VERS is the guest's macOS.
run() {
    {
        [ -n "$1" ] && printf "WSMAC_ACCEPT_LICENSE='%s'\n" "$1"
        printf "WSMAC_PORT_TEAM_ID='%s'\n" "$3"
        for m in 14 15 26; do
            printf "WSMAC_PORT_PKG_URL_%s='https://example.invalid/MacPorts-%s.pkg'\nWSMAC_PORT_PKG_SHA256_%s='%s'\n" $m $m $m "$2"
        done
        cat "$script"
    } > "$r/stdin"
    out=$(cd "$r" && PATH="$r/bin:$PATH" WSMAC_TEST_ROOT="$r" WSMAC_SUDO="sudo -n" WSMAC_STUB_LOG="$r/log" TMPDIR="$r/tmp" \
          CURL_BYTES="${CURL_BYTES-$pkg_bytes}" SIGNER="${SIGNER-Example Dev (TEAM123456)}" SW_VERS="${SW_VERS-26.7.3}" \
          sh -s < "$r/stdin" 2>&1)
    rc=$?
}
called() { grep -q "^$1" "$r/log"; }

# devtools_refuses_without_consent: exit 2, no tool called.
setup refuses
run "" "$pkg_sha" TEAM123456
check test "$rc" = 2
check test ! -s "$r/log"
check grep -qx 'ERROR Installing the developer tools needs --accept-license.' <<< "$out"

# clt_then_port (and no_stub_probe, no_selfupdate, brew_untouched): the newest CLT label, then the
# MacPorts pkg for this macOS major; a Homebrew already there is never run or removed.
setup full brew
run yes "$pkg_sha" TEAM123456
check test "$rc" = 0
check grep -qx 'softwareupdate -i Command Line Tools for Xcode-26.1' "$r/log"
check test ! -e "$r/tmp/.com.apple.dt.CommandLineTools.installondemand.in-progress"
check grep -q '^curl .*https://example.invalid/MacPorts-26.pkg$' "$r/log"
check grep -q '^installer -pkg .* -target /$' "$r/log"
check test "$(tail -n 1 <<< "$out")" = 'DEVTOOLS clt=26.1.0.0.1.1761104275 port=2.12.7'
check test "$(grep -c '^port .*selfupdate\|^port .*sync' "$r/log")" = 0
check test "$(cat "$r/etc/paths.d/macports")" = "$(printf '/opt/local/bin\n/opt/local/sbin')"
check test "$(grep -c '^brew \|^rm ' "$r/log")" = 0
check test -x "$r/usr/local/bin/brew"
check test "$(grep -c '^git \|^clang \|^python3 ' "$r/log")" = 0
check test -z "$(ls "$r/tmp")"   # the downloaded pkg is removed

# pkg_by_major: Sonoma and Sequoia get their own pkg.
for v in 14.7.1:14 15.6:15; do
    setup "major${v#*:}" clt
    SW_VERS=${v%%:*} run yes "$pkg_sha" TEAM123456
    check test "$rc" = 0
    check grep -q "^curl .*https://example.invalid/MacPorts-${v#*:}.pkg\$" "$r/log"
done

# unpinned_major: no pkg for macOS 27, exit 4 before any download.
setup unpinned clt
SW_VERS=27.0 run yes "$pkg_sha" TEAM123456
check test "$rc" = 4
check grep -qx 'ERROR Quince pins no MacPorts installer for macOS 27\.0\.' <<< "$out"
called curl && { echo "FAIL ($case): curl ran"; fail=1; }

# already_present (re-run): nothing downloaded, installed or written, still exit 0.
setup present clt port
printf '/opt/local/bin\n/opt/local/sbin\n' > "$r/etc/paths.d/macports"
run yes "$pkg_sha" TEAM123456
check test "$rc" = 0
check test "$(grep -c '^softwareupdate\|^curl\|^installer\|^tee\|^port .*selfupdate' "$r/log")" = 0
check test "$(tail -n 1 <<< "$out")" = 'DEVTOOLS clt=26.1.0.0.1.1761104275 port=2.12.7'

# bad_hash: exit 4, installer never runs.
setup badhash clt
CURL_BYTES='tampered' run yes "$pkg_sha" TEAM123456
check test "$rc" = 4
called installer && { echo "FAIL ($case): installer ran"; fail=1; }

# wrong_signer: exit 4, the ERROR line names the signer.
setup signer clt
SIGNER='Someone Else (OTHER99999)' run yes "$pkg_sha" TEAM123456
check test "$rc" = 4
check grep -q '^ERROR .*Someone Else (OTHER99999)' <<< "$out"
called installer && { echo "FAIL ($case): installer ran"; fail=1; }

# empty_team_id: fails closed before any download.
setup noteam clt
run yes "$pkg_sha" ""
check test "$rc" = 4
called curl && { echo "FAIL ($case): curl ran"; fail=1; }

[ "$fail" = 0 ] && echo "wsmac-devtools-tests: ok"
exit $fail
