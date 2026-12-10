#!/bin/sh
# WSMac guest helpers (P2 C2). wsmacd runs this as the runtime user with "sh -s": the host sends
# the variables below, the payload functions and then this script on stdin, so no secret is in
# any command line. Idempotent: running it again only updates what changed.
#
# From the host (guest_setup.hpp):
#   WSMAC_SHARES         the share table, "name<TAB>Windows root" per line; empty removes every link
#   WSMAC_APPEND_PATH    "false" leaves the interop shims off PATH ([interop] appendWindowsPath)
#   WSMAC_TOKEN          the interop token (32 hex), stored in ~/.wsmac/interop-token, mode 600
#   WSMAC_API_PORT       wsmacd's API port, for the interop shim
#   WSMAC_VERSION        written to /Library/WSM/wsmac-guest-version when everything is done
#   WSMAC_PROXY_HTTP, WSMAC_PROXY_HTTPS   "host:port" for the system web and secure web proxy
#   WSMAC_PROXY_BYPASS   comma list of host patterns;  WSMAC_PROXY_PAC   automatic proxy URL
#                        (all empty: no proxy. [proxy] in .wsmacconfig; the host's proxy by default)
#   wsmac_payload_wsmacpath, wsmac_payload_interop, wsmac_payload_boot, wsmac_payload_plist
#                        functions that print the files to install
# Host tests only: WSMAC_TEST_ROOT prefixes every absolute path, and WSMAC_SUDO replaces "sudo -n".
set -u
root=${WSMAC_TEST_ROOT-}
sudo=${WSMAC_SUDO-sudo -n}
mounts=/Users/wsm/Windows   # where the WebDAV share is mounted; each share is a folder in it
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

$sudo mkdir -p "$bin" "$shims" "$libexec" "$root/etc/paths.d" "$root/Library/WSM" "$root/Library/LaunchDaemons" || exit 1

install_payload wsmac_payload_wsmacpath "$bin/wsmacpath" 755 || exit 1

# The interop shim: one file, called through links named after the Windows programs.
wsmac_payload_interop_port() { wsmac_payload_interop | sed "s/@WSMAC_API_PORT@/$WSMAC_API_PORT/g"; }
install_payload wsmac_payload_interop_port "$shims/wsmac-interop" 755 || exit 1
for name in code code.exe explorer.exe; do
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

# The share table for wsmacpath ("name<TAB>Windows root" per line).
wsmac_payload_shares() { printf '%s' "${WSMAC_SHARES-}"; }
install_payload wsmac_payload_shares "$root/usr/local/wsmac/shares" 644 || exit 1

# /Volumes/<name> -> /Users/wsm/Windows/<name> for each share. Only links named like the share
# folder they point to are created, replaced or removed; anything else in /Volumes stays (G5).
names=$(printf '%s' "${WSMAC_SHARES-}" | cut -f1)
for path in "$root"/Volumes/* "$root"/Volumes/.[!.]* "$root"/Volumes/..?*; do   # dot names too (L3)
    [ -L "$path" ] || continue   # also skips an unmatched pattern
    name=${path##*/}
    [ "$(readlink "$path")" = "$mounts/$name" ] || continue
    printf '%s\n' "$names" | grep -Fxq -- "$name" && continue
    $sudo rm -f "$path"
done
printf '%s\n' "$names" | while IFS= read -r name; do
    [ -n "$name" ] || continue
    link=$root/Volumes/$name
    if [ -e "$link" ] || [ -L "$link" ]; then
        [ -L "$link" ] || continue   # a real volume with the same name: leave it
        [ "$(readlink "$link")" = "$mounts/$name" ] || continue
    fi
    $sudo ln -sfn "$mounts/$name" "$link" || exit 1
done || exit 1

# The guest's interop token: readable by the runtime user only.
mkdir -p "$root$HOME/.wsmac" && chmod 700 "$root$HOME/.wsmac" || exit 1
(umask 077 && printf '%s\n' "$WSMAC_TOKEN" > "$root$HOME/.wsmac/interop-token") || exit 1

# The system proxy follows the host (P4 E2's design): every enabled network service gets the web,
# secure web and automatic proxy and the bypass list. The marker records that WSMac set them, so
# with no proxy only a proxy WSMac set is turned off; a proxy the user set in macOS stays.
# Failures here only warn: nothing else in the setup depends on the proxy.
proxy_marker=$root/usr/local/wsmac/proxy
proxy_services() { $sudo networksetup -listallnetworkservices 2>/dev/null | sed 1d | grep -v '^\*'; }
if [ -n "${WSMAC_PROXY_HTTP-}${WSMAC_PROXY_HTTPS-}${WSMAC_PROXY_PAC-}" ]; then
    proxy_services | while IFS= read -r svc; do
        [ -n "$svc" ] || continue
        if [ -n "${WSMAC_PROXY_HTTP-}" ]; then
            $sudo networksetup -setwebproxy "$svc" "${WSMAC_PROXY_HTTP%:*}" "${WSMAC_PROXY_HTTP##*:}"
        else $sudo networksetup -setwebproxystate "$svc" off; fi
        if [ -n "${WSMAC_PROXY_HTTPS-}" ]; then
            $sudo networksetup -setsecurewebproxy "$svc" "${WSMAC_PROXY_HTTPS%:*}" "${WSMAC_PROXY_HTTPS##*:}"
        else $sudo networksetup -setsecurewebproxystate "$svc" off; fi
        if [ -n "${WSMAC_PROXY_PAC-}" ]; then $sudo networksetup -setautoproxyurl "$svc" "$WSMAC_PROXY_PAC"
        else $sudo networksetup -setautoproxystate "$svc" off; fi
        # set -f: a pattern such as *.corp must reach networksetup as it is, not as a file list.
        # IFS back to default before $sudo ("sudo -n") is split (alpha T2).
        (set -f; IFS=,; set -- ${WSMAC_PROXY_BYPASS-}; unset IFS; [ $# -gt 0 ] || set -- Empty
         $sudo networksetup -setproxybypassdomains "$svc" "$@")
    done || echo "wsmac-guest-setup: warning: the proxy was not fully set" >&2
    $sudo touch "$proxy_marker" || echo "wsmac-guest-setup: warning: proxy marker not written" >&2
elif [ -e "$proxy_marker" ]; then
    proxy_services | while IFS= read -r svc; do
        [ -n "$svc" ] || continue
        $sudo networksetup -setwebproxystate "$svc" off
        $sudo networksetup -setsecurewebproxystate "$svc" off
        $sudo networksetup -setautoproxystate "$svc" off
        $sudo networksetup -setproxybypassdomains "$svc" Empty
    done || echo "wsmac-guest-setup: warning: the proxy was not fully turned off" >&2
    $sudo rm -f "$proxy_marker"
fi

printf '%s\n' "${WSMAC_VERSION-}" > "$tmp/version"
$sudo cp "$tmp/version" "$root/Library/WSM/wsmac-guest-version" || exit 1
echo "wsmac-guest-setup: done"
