#!/bin/sh
# WSMac guest helpers (P2 C2). wsmacd runs this as the runtime user with "sh -s": the host sends
# the variables below, the payload functions and then this script on stdin, so no secret is in
# any command line. Idempotent: running it again only updates what changed.
#
# From the host (guest_setup.hpp):
#   WSMAC_SHARES         the share table, "name<TAB>host root" per line; empty removes every link
#   WSMAC_APPEND_PATH    "false" leaves the interop shims off PATH ([interop] appendHostPath)
#   WSMAC_TOKEN          the interop token (32 hex), stored in ~/.wsmac/interop-token, mode 600
#   WSMAC_API_PORT       wsmacd's API port, for the interop shim
#   WSMAC_VERSION        written to /Library/WSM/wsmac-guest-version when everything is done
#   WSMAC_PROXY_HTTP, WSMAC_PROXY_HTTPS   "host:port" for the system web and secure web proxy
#   WSMAC_PROXY_BYPASS   comma list of host patterns;  WSMAC_PROXY_PAC   automatic proxy URL
#                        (all empty: no proxy. [proxy] in .wsmacconfig; the host's proxy by default)
#   WSMAC_GIT_CREDENTIALS "true": the Git credential helper and its ~/.gitconfig block (P4 E3,
#                        [interop] gitCredentials); anything else removes both
#   WSMAC_PASSWORDLESS_SUDO "false": wsm's sudo asks for the password ([user] passwordlessSudo);
#                        anything else keeps /etc/sudoers.d/wsm (NOPASSWD), as every install has it
#   wsmac_payload_wsmacpath, wsmac_payload_sim, wsmac_payload_interop, wsmac_payload_boot, wsmac_payload_plist,
#   wsmac_payload_git_credential
#                        functions that print the files to install
# Host tests only: WSMAC_TEST_ROOT prefixes every absolute path, and WSMAC_SUDO replaces "sudo -n".
set -u
root=${WSMAC_TEST_ROOT-}
sudo=${WSMAC_SUDO-sudo -n}
mounts=/Users/wsm/Linux   # where the WebDAV share is mounted; each share is a folder in it
old_mounts=/Users/wsm/Windows   # earlier installs: links Quince made into it are migrated
bin=$root/usr/local/wsmac/bin
shims=$root/usr/local/wsmac/interop
libexec=$root/usr/local/wsmac/libexec

case ${WSMAC_TOKEN-} in ????????????????????????????????) ;; *) echo "wsmac-guest-setup: bad token" >&2; exit 2 ;; esac
case ${WSMAC_TOKEN} in *[!0-9a-f]*) echo "wsmac-guest-setup: bad token" >&2; exit 2 ;; esac
case ${WSMAC_API_PORT-} in ''|*[!0-9]*) echo "wsmac-guest-setup: bad port" >&2; exit 2 ;; esac

tmp=$(mktemp -d "${TMPDIR:-/tmp}/wsmac-setup.XXXXXXXX") || exit 1
trap 'rm -rf "$tmp"' EXIT

# install <payload function> <destination> <mode>: root-owned unless under WSMAC_TEST_ROOT.
install_payload() {
    "$1" > "$tmp/file" || return 1
    $sudo cp "$tmp/file" "$2" && $sudo chmod "$3" "$2" || return 1
    [ -n "$root" ] || $sudo chown root:wheel "$2"
}

$sudo mkdir -p "$bin" "$shims" "$libexec" "$root/usr/local/wsmac/sudo" "$root/etc/paths.d" "$root/Library/WSM" "$root/Library/LaunchDaemons" || exit 1

install_payload wsmac_payload_wsmacpath "$bin/quincepath" 755 || exit 1
$sudo rm -f "$bin/wsmacpath" "$shims/code.exe" "$shims/explorer.exe"   # names of the Windows-era install
install_payload wsmac_payload_sim "$bin/wsmac-sim" 755 || exit 1   # P7-A: the iOS Simulator helper

# The interop shim: one file, called through links named after the programs it stands for (xdg-open, code).
wsmac_payload_interop_port() { wsmac_payload_interop | sed "s/@WSMAC_API_PORT@/$WSMAC_API_PORT/g"; }
install_payload wsmac_payload_interop_port "$shims/wsmac-interop" 755 || exit 1
for name in code xdg-open; do
    $sudo ln -sfn wsmac-interop "$shims/$name" || exit 1
done

wsmac_payload_paths() {
    echo /usr/local/wsmac/bin
    [ "${WSMAC_APPEND_PATH-true}" = false ] || echo /usr/local/wsmac/interop
}
install_payload wsmac_payload_paths "$root/etc/paths.d/wsmac" 644 || exit 1

# Boot hook: runs /etc/wsmac.conf's boot.command as root at the next boot.
install_payload wsmac_payload_boot "$libexec/wsmac-boot.sh" 755 || exit 1
install_payload wsmac_payload_plist "$root/Library/LaunchDaemons/com.wsmac.boot.plist" 644 || exit 1

# The share table for wsmacpath ("name<TAB>host root" per line).
wsmac_payload_shares() { printf '%s' "${WSMAC_SHARES-}"; }
install_payload wsmac_payload_shares "$root/usr/local/wsmac/shares" 644 || exit 1

# /Volumes/<name> -> /Users/wsm/Linux/<name> for each share (a link into the old /Users/wsm/Windows is ours too and moves). Only links named like the share
# folder they point to are created, replaced or removed; anything else in /Volumes stays (G5).
names=$(printf '%s' "${WSMAC_SHARES-}" | cut -f1)
for path in "$root"/Volumes/* "$root"/Volumes/.[!.]* "$root"/Volumes/..?*; do   # dot names too (L3)
    [ -L "$path" ] || continue   # also skips an unmatched pattern
    name=${path##*/}
    r=$(readlink "$path")
    [ "$r" = "$mounts/$name" ] || [ "$r" = "$old_mounts/$name" ] || continue
    printf '%s\n' "$names" | grep -Fxq -- "$name" && continue
    $sudo rm -f "$path"
done
printf '%s\n' "$names" | while IFS= read -r name; do
    [ -n "$name" ] || continue
    link=$root/Volumes/$name
    if [ -e "$link" ] || [ -L "$link" ]; then
        [ -L "$link" ] || continue   # a real volume with the same name: leave it
        r=$(readlink "$link")
        [ "$r" = "$mounts/$name" ] || [ "$r" = "$old_mounts/$name" ] || continue
    fi
    $sudo ln -sfn "$mounts/$name" "$link" || exit 1
done || exit 1

# The guest's interop token: readable by the runtime user only.
mkdir -p "$root$HOME/.wsmac" && chmod 700 "$root$HOME/.wsmac" || exit 1
(umask 077 && printf '%s\n' "$WSMAC_TOKEN" > "$root$HOME/.wsmac/interop-token") || exit 1

# Git credential sharing (P4 E3), off by default. On: the helper is installed and ~/.gitconfig
# ends with exactly one marked block naming it (by full path: a non-login ssh PATH lacks
# /usr/local/wsmac/bin). The block's empty "helper =" first clears the helpers set before it
# (Apple's Git sets osxkeychain), so a credential from Windows is not stored again in the guest's
# keychain. Off: the helper and the block go, and the rest of the file stays as it was. Written
# as text: git is never called here (it may be the Command Line Tools stub, which opens an
# install dialog). A failure here only warns (in a subshell): nothing else depends on it.
(
gitconfig=$root$HOME/.gitconfig
git_helper=/usr/local/wsmac/bin/git-credential-wsmac
if [ -f "$gitconfig" ] && grep -q '^# >>> wsmac >>>$' "$gitconfig"; then
    awk '/^# >>> wsmac >>>$/ { skip = 1 } !skip { print } /^# <<< wsmac <<<$/ { skip = 0 }' "$gitconfig" > "$tmp/gitconfig" || exit 1
    if [ -s "$tmp/gitconfig" ]; then cat "$tmp/gitconfig" > "$gitconfig" || exit 1
    else rm -f "$gitconfig"; fi   # the block was all of it: WSMac made the file
fi
if [ "${WSMAC_GIT_CREDENTIALS-}" = true ]; then
    wsmac_payload_git_credential_port() { wsmac_payload_git_credential | sed "s/@WSMAC_API_PORT@/$WSMAC_API_PORT/g"; }
    install_payload wsmac_payload_git_credential_port "$root$git_helper" 755 || exit 1
    # shortcut: a file without a final newline gets one and keeps it when the block goes again;
    # record the original ending if a user reports the extra newline.
    if [ -s "$gitconfig" ] && [ -n "$(tail -c 1 "$gitconfig")" ]; then echo >> "$gitconfig" || exit 1; fi
    printf '# >>> wsmac >>>\n[credential]\n\thelper =\n\thelper = %s\n# <<< wsmac <<<\n' "$git_helper" >> "$gitconfig" || exit 1
else
    $sudo rm -f "$root$git_helper"
fi
) || echo "wsmac-guest-setup: warning: Git credential sharing was not fully set" >&2

# The system proxy follows the host (P4 E2's design): every enabled network service gets the web,
# secure web and automatic proxy and the bypass list. The marker records that WSMac set them, so
# with no proxy only a proxy WSMac set is turned off; a proxy the user set in macOS stays.
# Failures here only warn: nothing else in the setup depends on the proxy.
proxy_marker=$root/usr/local/wsmac/proxy
proxy_bypass_defaults='*.local,169.254/16'   # macOS's own bypass list for a new service
proxy_services() { $sudo networksetup -listallnetworkservices 2>/dev/null | sed 1d | grep -v '^\*'; }
if [ -n "${WSMAC_PROXY_HTTP-}${WSMAC_PROXY_HTTPS-}${WSMAC_PROXY_PAC-}" ]; then
    proxy_services | while IFS= read -r svc; do
        [ -n "$svc" ] || continue
        # set -f: a pattern such as *.corp must reach networksetup as it is, not as a file list.
        # IFS back to default before $sudo ("sudo -n") is split (alpha T2).
        # The host list (10.0.2.2 first) plus macOS's defaults, which "Empty" would drop (A2-7 M1).
        # Before any proxy goes on: a share request made while a proxy is on without 10.0.2.2 in
        # the list goes to the proxy with the share token, and the mount dies (A2-7 M1 T2).
        # Fail closed: without the list this service gets no proxy at all (G2).
        (set -f; IFS=,; set -- ${WSMAC_PROXY_BYPASS-} $proxy_bypass_defaults; unset IFS
         $sudo networksetup -setproxybypassdomains "$svc" "$@") ||
            { echo "wsmac-guest-setup: warning: bypass list not set for $svc; its proxy is not set" >&2; continue; }
        if [ -n "${WSMAC_PROXY_HTTP-}" ]; then
            $sudo networksetup -setwebproxy "$svc" "${WSMAC_PROXY_HTTP%:*}" "${WSMAC_PROXY_HTTP##*:}"
        else $sudo networksetup -setwebproxystate "$svc" off; fi
        if [ -n "${WSMAC_PROXY_HTTPS-}" ]; then
            $sudo networksetup -setsecurewebproxy "$svc" "${WSMAC_PROXY_HTTPS%:*}" "${WSMAC_PROXY_HTTPS##*:}"
        else $sudo networksetup -setsecurewebproxystate "$svc" off; fi
        if [ -n "${WSMAC_PROXY_PAC-}" ]; then $sudo networksetup -setautoproxyurl "$svc" "$WSMAC_PROXY_PAC"
        else $sudo networksetup -setautoproxystate "$svc" off; fi
    done || echo "wsmac-guest-setup: warning: the proxy was not fully set" >&2
    $sudo touch "$proxy_marker" || echo "wsmac-guest-setup: warning: proxy marker not written" >&2
elif [ -e "$proxy_marker" ]; then
    proxy_services | while IFS= read -r svc; do
        [ -n "$svc" ] || continue
        $sudo networksetup -setwebproxystate "$svc" off
        $sudo networksetup -setsecurewebproxystate "$svc" off
        $sudo networksetup -setautoproxystate "$svc" off
        (set -f; IFS=,; set -- $proxy_bypass_defaults; unset IFS
         $sudo networksetup -setproxybypassdomains "$svc" "$@")
    done || echo "wsmac-guest-setup: warning: the proxy was not fully turned off" >&2
    $sudo rm -f "$proxy_marker"
fi

# Passwordless sudo for wsm ([user] passwordlessSudo, on by default). Off: /etc/sudoers.d/wsm goes and
# sudo asks for the password, like on any Mac. Quince's own commands still work: the host sends the
# stored password as their first stdin line (guest_sudo_wrap) and puts the wrapper below first on
# PATH, so their "sudo -n ..." becomes "sudo -A ..." answered by quince-askpass. The file goes only
# once that path is proven (a probe rule that needs the password for /usr/bin/true), so a missing or
# wrong stored password keeps NOPASSWD. Every new file passes visudo -cf before an atomic mv.
# Failures only warn (in a subshell).
quince_payload_sudo() {
cat <<'QUINCE_SUDO_END'
#!/bin/sh
# Quince's sudo wrapper: first on PATH in Quince's own commands only (never in a user's shell).
# "-n" is dropped from sudo's own options, and -A asks quince-askpass, so a password prompt is
# answered instead of refused. Arguments after the command (sort -n) are passed as they are.
opts=1 n=$#
while [ "$n" -gt 0 ]; do
    a=$1; shift; n=$((n - 1))
    if [ "$opts" = 1 ]; then
        case $a in
            -n) continue ;;
            -u|-g|-p|-C|-D|-r|-t|-T|-U)
                [ "$n" -gt 0 ] || { set -- "$@" "$a"; break; }
                set -- "$@" "$a" "$1"; shift; n=$((n - 1)); continue ;;
            --) opts=0 ;;
            -*) ;;
            *) opts=0 ;;
        esac
    fi
    set -- "$@" "$a"
done
exec /usr/bin/sudo -A "$@"
QUINCE_SUDO_END
}
quince_payload_askpass() {
cat <<'QUINCE_ASKPASS_END'
#!/bin/sh
# sudo -A's helper in Quince's own commands: the password the host sent on their stdin.
[ -n "${QUINCE_SUDO_PW-}" ] || exit 1
printf '%s\n' "$QUINCE_SUDO_PW"
QUINCE_ASKPASS_END
}
quince_payload_nopasswd() { printf 'wsm ALL=(ALL) NOPASSWD: ALL\n'; }
quince_payload_probe() { printf 'wsm ALL=(ALL) NOPASSWD: ALL\nwsm ALL=(root) PASSWD: /usr/bin/true\n'; }
(
sudoers=$root/private/etc/sudoers.d/wsm
# put_sudoers <payload function>: checked, then moved in whole (a name with a dot is never read by sudo).
put_sudoers() {
    "$1" > "$tmp/sudoers" && $sudo visudo -cf "$tmp/sudoers" > /dev/null || return 1
    $sudo cp "$tmp/sudoers" "$sudoers.quince" && $sudo chmod 440 "$sudoers.quince" || return 1
    [ -n "$root" ] || $sudo chown root:wheel "$sudoers.quince" || return 1
    $sudo mv -f "$sudoers.quince" "$sudoers"
}
install_payload quince_payload_sudo "$root/usr/local/wsmac/sudo/sudo" 755 || exit 1
install_payload quince_payload_askpass "$libexec/quince-askpass" 755 || exit 1
hash -r   # sh found sudo before the wrapper existed: look it up again, so the probe goes through it
# Only a file Quince wrote (or none) is managed; one changed by hand is left as it is. ("x": keeps the last newline.)
nopasswd=$(quince_payload_nopasswd; echo x) probe=$(quince_payload_probe; echo x) current=
if [ -e "$sudoers" ]; then current=$($sudo cat "$sudoers" && echo x) || exit 1; fi
if [ -n "$current" ] && [ "$current" != "$nopasswd" ] && [ "$current" != "$probe" ]; then
    echo "wsmac-guest-setup: warning: /etc/sudoers.d/wsm was changed outside Quince; Passwordless sudo leaves it as it is" >&2
    exit 0
fi
if [ "${WSMAC_PASSWORDLESS_SUDO-}" = false ]; then
    [ -n "$current" ] || exit 0
    put_sudoers quince_payload_probe || exit 1
    # Through the wrapper when the host sent the password; plain sudo (refused) when it has none.
    if sudo -n -k /usr/bin/true < /dev/null > /dev/null 2>&1; then
        $sudo rm -f "$sudoers" || exit 1
    else
        put_sudoers quince_payload_nopasswd
        echo "wsmac-guest-setup: warning: passwordless sudo kept: Quince's saved password was not accepted" >&2
    fi
else
    [ "$current" = "$nopasswd" ] || put_sudoers quince_payload_nopasswd || exit 1
fi
) || echo "wsmac-guest-setup: warning: passwordless sudo was not fully set" >&2

printf '%s\n' "${WSMAC_VERSION-}" > "$tmp/version"
$sudo cp "$tmp/version" "$root/Library/WSM/wsmac-guest-version" || exit 1
echo "wsmac-guest-setup: done"
