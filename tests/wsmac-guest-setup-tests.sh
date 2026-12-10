#!/bin/bash
# Runs the guest setup script (P2 C2) with sh under WSMAC_TEST_ROOT, with a stand-in for sudo, twice.
# $1: the stdin file the host would send (wsmac_guest_setup_tests writes it), $2: a second one.
set -u
first=$1
second=$2
base=$(mktemp -d /tmp/wsmac-guest-setup-tests.XXXXXXXX)
cleanup() {
    case "$base" in /tmp/wsmac-guest-setup-tests.*) rm -rf -- "$base" ;; *) exit 1 ;; esac
}
trap cleanup EXIT
# WSMAC_SUDO: a two-word prefix like the real "sudo -n" (alpha T2: IFS=, once split it wrongly).
export WSMAC_TEST_ROOT=$base WSMAC_SUDO="env --" HOME=/home MSYS=winsymlinks:native   # Git Bash: real symlinks
mkdir -p "$base/Volumes/Installer" "$base/home"
ln -s /elsewhere "$base/Volumes/X"
ln -s /Users/wsm/Windows/Q "$base/Volumes/Macintosh HD"   # not a letter link: kept
fail=0
check() { "$@" || { echo "FAIL: $*"; fail=1; }; }
# networksetup stub: one enabled service with a space in its name, one disabled; logs every call.
mkdir -p "$base/bin"
cat > "$base/bin/networksetup" <<'EOF'
#!/bin/sh
printf '%s|' "$@" >> "$WSMAC_NS_LOG"; echo >> "$WSMAC_NS_LOG"
[ "$1" = -listallnetworkservices ] && printf '%s\n' 'An asterisk (*) denotes that a network service is disabled.' 'USB LAN' '*Wi-Fi'
exit 0
EOF
chmod +x "$base/bin/networksetup"
export PATH="$base/bin:$PATH" WSMAC_NS_LOG="$base/ns.log"
: > "$base/ns.log"

# First run: shares C, D and the folder share "proj b".
sh -s < "$first" > "$base/out1" 2>&1 || { echo "FAIL first run:"; cat "$base/out1"; fail=1; }
check test "$(readlink "$base/Volumes/C")" = /Users/wsm/Windows/C
check test "$(readlink "$base/Volumes/D")" = /Users/wsm/Windows/D
check test "$(readlink "$base/Volumes/proj b")" = "/Users/wsm/Windows/proj b"
check test "$(readlink "$base/Volumes/.dot")" = /Users/wsm/Windows/.dot
check grep -qxF "proj b	H:\\Code\\proj b" "$base/usr/local/wsmac/shares"
check test -x "$base/usr/local/wsmac/bin/wsmacpath"
check test -x "$base/usr/local/wsmac/interop/wsmac-interop"
check grep -qx 'port=17521' "$base/usr/local/wsmac/interop/wsmac-interop"
check test "$(readlink "$base/usr/local/wsmac/interop/code")" = wsmac-interop
check test "$(readlink "$base/usr/local/wsmac/interop/explorer.exe")" = wsmac-interop
check test "$(cat "$base/etc/paths.d/wsmac")" = "$(printf '/usr/local/wsmac/bin\n/usr/local/wsmac/interop')"
check test -x "$base/usr/local/wsmac/libexec/wsmac-boot.sh"
check grep -q com.wsmac.boot "$base/Library/LaunchDaemons/com.wsmac.boot.plist"
check test "$(cat "$base/home/.wsmac/interop-token")" = 0123456789abcdef0123456789abcdef
check test "$(cat "$base/Library/WSM/wsmac-guest-version")" = v-test
# The host proxy on the enabled service only; *.corp reaches networksetup unexpanded.
check grep -qxF -- '-setwebproxy|USB LAN|10.0.2.2|3128|' "$base/ns.log"
check grep -qxF -- '-setsecurewebproxy|USB LAN|10.0.2.2|3128|' "$base/ns.log"
check grep -qxF -- '-setautoproxystate|USB LAN|off|' "$base/ns.log"
check grep -qxF -- '-setproxybypassdomains|USB LAN|*.corp|10.*|' "$base/ns.log"
check test "$(grep -c 'Wi-Fi' "$base/ns.log")" = 0
check test -e "$base/usr/local/wsmac/proxy"

# Second run: share C only, interop shims off PATH. D and "proj b" go; nothing else in /Volumes changes.
# No proxy now: only what WSMac set is turned off, and the marker goes.
: > "$base/ns.log"
sh -s < "$second" > "$base/out2" 2>&1 || { echo "FAIL second run:"; cat "$base/out2"; fail=1; }
check grep -qxF -- '-setwebproxystate|USB LAN|off|' "$base/ns.log"
check grep -qxF -- '-setsecurewebproxystate|USB LAN|off|' "$base/ns.log"
check grep -qxF -- '-setproxybypassdomains|USB LAN|Empty|' "$base/ns.log"
check test ! -e "$base/usr/local/wsmac/proxy"
# proxy_untouched_without_host_proxy: no proxy and no marker, so networksetup is not called.
: > "$base/ns.log"
sh -s < "$second" > /dev/null 2>&1 || { echo "FAIL third run"; fail=1; }
check test ! -s "$base/ns.log"
check test "$(readlink "$base/Volumes/C")" = /Users/wsm/Windows/C
check test ! -e "$base/Volumes/D" -a ! -L "$base/Volumes/D"
check test ! -e "$base/Volumes/proj b" -a ! -L "$base/Volumes/proj b"
check test ! -e "$base/Volumes/.dot" -a ! -L "$base/Volumes/.dot"                  # L3: dot names too
check test "$(cat "$base/usr/local/wsmac/shares")" = "$(printf 'C\tC:\\')"
check test -d "$base/Volumes/Installer"
check test "$(readlink "$base/Volumes/X")" = /elsewhere
check test "$(readlink "$base/Volumes/Macintosh HD")" = /Users/wsm/Windows/Q
check test "$(cat "$base/etc/paths.d/wsmac")" = /usr/local/wsmac/bin

# A bad token stops the script before it changes anything.
rm -rf "$base/usr"
sed 's/^WSMAC_TOKEN=.*/WSMAC_TOKEN=nothex/' "$first" | sh -s > /dev/null 2>&1 && { echo "FAIL: bad token accepted"; fail=1; }
check test ! -e "$base/usr"

[ $fail -eq 0 ] && echo "wsmac-guest-setup-tests: ok"
exit $fail
