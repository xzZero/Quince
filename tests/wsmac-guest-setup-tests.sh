#!/bin/bash
# Runs the guest setup script (P2 C2) with sh under WSMAC_TEST_ROOT, with a stand-in for sudo, twice.
# $1: the stdin file the host would send (wsmac_guest_setup_tests writes it), $2: a second one.
set -u
first=$1
second=$2
tmp=${TMPDIR:-/tmp}
base=$(mktemp -d "$tmp/wsmac-guest-setup-tests.XXXXXXXX") || exit 1
cleanup() {
    case "$base" in "$tmp"/wsmac-guest-setup-tests.*) rm -rf -- "$base" ;; *) exit 1 ;; esac
}
trap cleanup EXIT
# WSMAC_SUDO: a two-word prefix like the real "sudo -n" (alpha T2: IFS=, once split it wrongly).
export WSMAC_TEST_ROOT=$base WSMAC_SUDO="env --" HOME=/home
mkdir -p "$base/Volumes/Installer" "$base/home"
# An earlier install's names: the setup removes them (the link only, never its target).
mkdir -p "$base/usr/local/wsmac/bin" "$base/usr/local/wsmac/interop"
echo decoy > "$base/decoy"
echo old > "$base/usr/local/wsmac/bin/wsmacpath"
echo old > "$base/usr/local/wsmac/interop/code.exe"
ln -s "$base/decoy" "$base/usr/local/wsmac/interop/explorer.exe"
ln -s /elsewhere "$base/Volumes/X"
# A0 install (mounted at ~/Windows): its links for a current share move, one for a gone share is removed,
# and a link named like a share but pointing elsewhere in Windows/ is not ours.
ln -s /Users/wsm/Windows/data "$base/Volumes/data"
ln -s /Users/wsm/Windows/gone "$base/Volumes/gone"
ln -s /Users/wsm/Windows/other "$base/Volumes/Windows-other"
ln -s /Users/wsm/Linux/Q "$base/Volumes/Macintosh HD"   # not a letter link: kept
fail=0
check() { "$@" || { echo "FAIL: $*"; fail=1; }; }
# networksetup stub: one enabled service with a space in its name, one disabled; logs every call.
mkdir -p "$base/bin"
cat > "$base/bin/networksetup" <<'EOF'
#!/bin/sh
printf '%s|' "$@" >> "$WSMAC_NS_LOG"; echo >> "$WSMAC_NS_LOG"
[ "$1" = -listallnetworkservices ] && printf '%s\n' 'An asterisk (*) denotes that a network service is disabled.' 'USB LAN' '*Wi-Fi'
[ "$1" = -setproxybypassdomains ] && [ -n "${WSMAC_NS_FAIL_BYPASS-}" ] && exit 1
exit 0
EOF
chmod +x "$base/bin/networksetup"
# visudo and sudo stubs (passwordless sudo): visudo checks, sudo is the probe; each logs and exits as told.
printf '#!/bin/sh\necho "visudo $*" >> "%s/sudo.log"\nexit ${WSMAC_STUB_VISUDO_RC:-0}\n' "$base" > "$base/bin/visudo"
# sudo [-A] -- cmd... runs cmd (WSMAC_SUDO="sudo --" below); anything else is the probe.
printf '#!/bin/sh\necho "sudo $*" >> "%s/sudo.log"\n[ "$1" = -A ] && shift\n[ "$1" = -- ] && { shift; exec "$@"; }\nexit ${WSMAC_STUB_SUDO_RC:-0}\n' "$base" > "$base/bin/sudo"
chmod +x "$base/bin/visudo" "$base/bin/sudo"
mkdir -p "$base/private/etc/sudoers.d"
export PATH="$base/bin:$PATH" WSMAC_NS_LOG="$base/ns.log"
: > "$base/ns.log"
# P4 E3: git may be the Command Line Tools stub (it opens an install dialog): the setup never calls it.
printf '#!/bin/sh\ntouch "%s/git-called"\nexit 99\n' "$base" > "$base/bin/git"
chmod +x "$base/bin/git"
# The user's own ~/.gitconfig: kept byte for byte around WSMac's block.
printf '[user]\n\tname = Someone\n[credential]\n\thelper = osxkeychain\n' > "$base/home/.gitconfig"
cp "$base/home/.gitconfig" "$base/gitconfig.orig"

# First run: shares Quince-share, data and the folder share "proj b"; Git credential sharing on.
sh -s < "$first" > "$base/out1" 2>&1 || { echo "FAIL first run:"; cat "$base/out1"; fail=1; }
check test -x "$base/usr/local/wsmac/bin/git-credential-wsmac"
check grep -qx 'port=17521' "$base/usr/local/wsmac/bin/git-credential-wsmac"
check test "$(cat "$base/home/.gitconfig")" = "$(cat "$base/gitconfig.orig"; printf '# >>> wsmac >>>\n[credential]\n\thelper =\n\thelper = /usr/local/wsmac/bin/git-credential-wsmac\n# <<< wsmac <<<')"
# Run again: still exactly one block.
sh -s < "$first" > /dev/null 2>&1 || { echo "FAIL first run again"; fail=1; }
check test "$(grep -c '^# >>> wsmac >>>$' "$base/home/.gitconfig")" = 1
check test "$(grep -c 'git-credential-wsmac' "$base/home/.gitconfig")" = 1
check test "$(readlink "$base/Volumes/Quince-share")" = /Users/wsm/Linux/Quince-share
check test "$(readlink "$base/Volumes/data")" = /Users/wsm/Linux/data
check test "$(readlink "$base/Volumes/proj b")" = "/Users/wsm/Linux/proj b"
check test "$(readlink "$base/Volumes/.dot")" = /Users/wsm/Linux/.dot
check test ! -e "$base/Volumes/gone" -a ! -L "$base/Volumes/gone"   # migration: old-mount link of a gone share removed
check test "$(readlink "$base/Volumes/Windows-other")" = /Users/wsm/Windows/other   # not named like its target: kept
check test -z "$(find "$base/Volumes" -type l -lname "/Users/wsm/Windows/*" ! -name Windows-other)"   # no stale Windows link left
check grep -qxF "proj b	/home/u/Code/proj b" "$base/usr/local/wsmac/shares"
check test -x "$base/usr/local/wsmac/bin/wsmac-sim"
check grep -q '^# wsmac-sim (P7)' "$base/usr/local/wsmac/bin/wsmac-sim"
check test -x "$base/usr/local/wsmac/interop/wsmac-interop"
check grep -qx 'port=17521' "$base/usr/local/wsmac/interop/wsmac-interop"
check test "$(readlink "$base/usr/local/wsmac/interop/code")" = wsmac-interop
check test -x "$base/usr/local/wsmac/bin/quincepath" -a ! -e "$base/usr/local/wsmac/bin/wsmacpath"
check test "$(readlink "$base/usr/local/wsmac/interop/xdg-open")" = wsmac-interop
check test ! -e "$base/usr/local/wsmac/interop/code.exe" -a ! -L "$base/usr/local/wsmac/interop/code.exe"
check test ! -e "$base/usr/local/wsmac/interop/explorer.exe" -a ! -L "$base/usr/local/wsmac/interop/explorer.exe"
check test "$(cat "$base/decoy")" = decoy
check test "$(cat "$base/etc/paths.d/wsmac")" = "$(printf '/usr/local/wsmac/bin\n/usr/local/wsmac/interop')"
check test -x "$base/usr/local/wsmac/libexec/wsmac-boot.sh"
check grep -q com.wsmac.boot "$base/Library/LaunchDaemons/com.wsmac.boot.plist"
check test "$(cat "$base/home/.wsmac/interop-token")" = 0123456789abcdef0123456789abcdef
check test "$(cat "$base/Library/WSM/wsmac-guest-version")" = v-test
# The host proxy on the enabled service only; *.corp reaches networksetup unexpanded.
# The bypass list keeps 10.0.2.2 first and macOS's defaults last (A2-7 M1).
check grep -qxF -- '-setwebproxy|USB LAN|10.0.2.2|3128|' "$base/ns.log"
check grep -qxF -- '-setsecurewebproxy|USB LAN|10.0.2.2|3128|' "$base/ns.log"
check grep -qxF -- '-setautoproxystate|USB LAN|off|' "$base/ns.log"
check grep -qxF -- '-setproxybypassdomains|USB LAN|10.0.2.2|*.corp|10.*|*.local|169.254/16|' "$base/ns.log"
# The bypass list is set before any proxy is turned on: a WebDAV mount that sees the proxy without
# 10.0.2.2 in the list keeps sending the share URL (with its token) to the proxy (A2-7 M1 T2).
line_of() { grep -n -F -- "$1" "$base/ns.log" | head -n 1 | cut -d: -f1; }
check test "$(line_of '-setproxybypassdomains|USB LAN|')" -lt "$(line_of '-setwebproxy|USB LAN|')"
check test "$(line_of '-setproxybypassdomains|USB LAN|')" -lt "$(line_of '-setsecurewebproxy|USB LAN|')"
check test "$(grep -c 'Wi-Fi' "$base/ns.log")" = 0
check test -e "$base/usr/local/wsmac/proxy"
# G2 (fail closed): the bypass list fails for a service, so its proxy stays off. A proxy on without
# 10.0.2.2 in the list sends the share token to the proxy (A2-7 M1).
: > "$base/ns.log"
WSMAC_NS_FAIL_BYPASS=1 sh -s < "$first" > "$base/out1b" 2>&1 || { echo "FAIL bypass-failure run:"; cat "$base/out1b"; fail=1; }
check grep -qF -- '-setproxybypassdomains|USB LAN|' "$base/ns.log"
check test "$(grep -c -e '^-setwebproxy|' -e '^-setsecurewebproxy|' -e '^-setautoproxyurl|' "$base/ns.log")" = 0
check grep -qF 'bypass list not set for USB LAN' "$base/out1b"

# Passwordless sudo, on by default: the NOPASSWD file (checked by visudo), the wrapper and askpass.
sudoers=$base/private/etc/sudoers.d/wsm
check test "$(cat "$sudoers")" = 'wsm ALL=(ALL) NOPASSWD: ALL'
check test "$(stat -c %a "$sudoers")" = 440
check test ! -e "$sudoers.quince"
check grep -q '^visudo -cf ' "$base/sudo.log"
check test -x "$base/usr/local/wsmac/sudo/sudo" -a -x "$base/usr/local/wsmac/libexec/quince-askpass"
# The wrapper drops -n from sudo's own options only, keeps option values and the command's own -n.
sed "s|exec /usr/bin/sudo -A|exec printf '%s,' -A|" "$base/usr/local/wsmac/sudo/sudo" > "$base/shim"
check test "$(sh "$base/shim" -n -u alice sort -n x)" = '-A,-u,alice,sort,-n,x,'
check test "$(sh "$base/shim" -n -k /usr/bin/true)" = '-A,-k,/usr/bin/true,'
check test "$(sh "$base/shim" -n -- -n)" = '-A,--,-n,'
check test "$(QUINCE_SUDO_PW='p w\x' sh "$base/usr/local/wsmac/libexec/quince-askpass")" = 'p w\x'
check sh -c "! env -u QUINCE_SUDO_PW sh '$base/usr/local/wsmac/libexec/quince-askpass'"
off() { sed "s/^WSMAC_PASSWORDLESS_SUDO=.*/WSMAC_PASSWORDLESS_SUDO='false'/" "$first"; }
# Off, the probe refused (no or wrong saved password): NOPASSWD is back, with a warning.
: > "$base/sudo.log"
off | WSMAC_STUB_SUDO_RC=1 sh -s > "$base/out-sudo1" 2>&1
check grep -qx 'sudo -n -k /usr/bin/true' "$base/sudo.log"
check test "$(cat "$sudoers")" = 'wsm ALL=(ALL) NOPASSWD: ALL'
check grep -q 'passwordless sudo kept' "$base/out-sudo1"
# Off, the probe answered with the saved password: the file goes; off again leaves it gone.
off | sh -s > "$base/out-sudo2" 2>&1
check test ! -e "$sudoers" -a ! -e "$sudoers.quince"
: > "$base/sudo.log"
off | sh -s > /dev/null 2>&1
check test ! -e "$sudoers" -a ! -s "$base/sudo.log"
# On again, but visudo refuses the file: nothing is installed, with a warning.
WSMAC_STUB_VISUDO_RC=1 sh -s < "$first" > "$base/out-sudo3" 2>&1
check test ! -e "$sudoers" -a ! -e "$sudoers.quince"
check grep -q 'passwordless sudo was not fully set' "$base/out-sudo3"
# On again: the file is back.
sh -s < "$first" > /dev/null 2>&1
check test "$(cat "$sudoers")" = 'wsm ALL=(ALL) NOPASSWD: ALL'
# A file changed by hand is left as it is, switch off or on, with a warning.
rm -f "$sudoers"; printf 'wsm ALL=(ALL) NOPASSWD: /usr/bin/true\n' > "$sudoers"
off | sh -s > "$base/out-sudo4" 2>&1
check test "$(cat "$sudoers")" = 'wsm ALL=(ALL) NOPASSWD: /usr/bin/true'
check grep -q 'changed outside Quince' "$base/out-sudo4"
sh -s < "$first" > /dev/null 2>&1
check test "$(cat "$sudoers")" = 'wsm ALL=(ALL) NOPASSWD: /usr/bin/true'
rm -f "$sudoers"; printf 'wsm ALL=(ALL) NOPASSWD: ALL\n' > "$sudoers"
# Pin, not a fix: on, with the probe file an off run left when cut short, the on path writes NOPASSWD back
# without the probe (on macOS the probe file's NOPASSWD: ALL lets setup's own sudo do it; rules not modelled here).
rm -f "$sudoers"; printf 'wsm ALL=(ALL) NOPASSWD: ALL\nwsm ALL=(root) PASSWD: /usr/bin/true\n' > "$sudoers"
: > "$base/sudo.log"
WSMAC_STUB_SUDO_RC=1 sh -s < "$first" > "$base/out-sudo6" 2>&1
check test "$(cat "$sudoers")" = 'wsm ALL=(ALL) NOPASSWD: ALL'
check sh -c "! grep -q -e true -e 'changed outside' -e 'not fully set' '$base/sudo.log' '$base/out-sudo6'"
# First run of this version with the switch already off: sh looked sudo up before the wrapper existed,
# yet the probe goes through the wrapper (here pointed at the stub instead of /usr/bin/sudo).
rm -f "$base/usr/local/wsmac/sudo/sudo"
: > "$base/sudo.log"
off | sed "s|exec /usr/bin/sudo -A|exec '$base/bin/sudo' -A|" |
    PATH="$base/usr/local/wsmac/sudo:$PATH" WSMAC_SUDO="sudo --" WSMAC_STUB_SUDO_RC=1 sh -s > "$base/out-sudo5" 2>&1
check grep -qx 'sudo -A -k /usr/bin/true' "$base/sudo.log"
check test "$(cat "$sudoers")" = 'wsm ALL=(ALL) NOPASSWD: ALL'

# Second run: share Quince-share only, interop shims off PATH. data and "proj b" go; nothing else in /Volumes changes.
# No proxy now: only what WSMac set is turned off, macOS's default bypass list is back, and the marker goes.
: > "$base/ns.log"
sh -s < "$second" > "$base/out2" 2>&1 || { echo "FAIL second run:"; cat "$base/out2"; fail=1; }
# Git credential sharing off: the helper and the block go; the user's file is as it was.
check cmp -s "$base/home/.gitconfig" "$base/gitconfig.orig"
check test ! -e "$base/usr/local/wsmac/bin/git-credential-wsmac"
check test ! -e "$base/git-called"
check grep -qxF -- '-setwebproxystate|USB LAN|off|' "$base/ns.log"
check grep -qxF -- '-setsecurewebproxystate|USB LAN|off|' "$base/ns.log"
check grep -qxF -- '-setproxybypassdomains|USB LAN|*.local|169.254/16|' "$base/ns.log"
check test ! -e "$base/usr/local/wsmac/proxy"
# proxy_untouched_without_host_proxy: no proxy and no marker, so networksetup is not called.
: > "$base/ns.log"
sh -s < "$second" > /dev/null 2>&1 || { echo "FAIL third run"; fail=1; }
check test ! -s "$base/ns.log"
check test "$(readlink "$base/Volumes/Quince-share")" = /Users/wsm/Linux/Quince-share
check test ! -e "$base/Volumes/data" -a ! -L "$base/Volumes/data"
check test ! -e "$base/Volumes/proj b" -a ! -L "$base/Volumes/proj b"
check test ! -e "$base/Volumes/.dot" -a ! -L "$base/Volumes/.dot"                  # L3: dot names too
check test "$(cat "$base/usr/local/wsmac/shares")" = "$(printf 'Quince-share\t/home/u/Quince-share')"
check test -d "$base/Volumes/Installer"
check test "$(readlink "$base/Volumes/X")" = /elsewhere
check test "$(readlink "$base/Volumes/Macintosh HD")" = /Users/wsm/Linux/Q
check test "$(cat "$base/etc/paths.d/wsmac")" = /usr/local/wsmac/bin

# A bad token stops the script before it changes anything.
rm -rf "$base/usr"
sed 's/^WSMAC_TOKEN=.*/WSMAC_TOKEN=nothex/' "$first" | sh -s > /dev/null 2>&1 && { echo "FAIL: bad token accepted"; fail=1; }
check test ! -e "$base/usr"

[ $fail -eq 0 ] && echo "wsmac-guest-setup-tests: ok"
exit $fail
