#!/bin/sh
# Guest interop shim, installed as /usr/local/wsmac/bin/wsmac-interop with links named after the
# allowlisted Linux host programs (xdg-open, code). It asks quinced on the host to start
# the program named by $0 with these arguments; the host decides what is allowed (P2 D1).
# Only $PWD and the arguments are sent, never file contents. The token travels in a header file,
# never in argv. WSMAC_TEST_ROOT and WSMAC_CURL exist for host tests only.
port=@WSMAC_API_PORT@
curl=${WSMAC_CURL:-/usr/bin/curl}
conf=${WSMAC_TEST_ROOT-}/etc/wsmac.conf
name=$(basename "$0")

if [ -r "$conf" ]; then
    cr=$(printf '\r')
    section=
    while IFS= read -r line || [ -n "$line" ]; do
        line=$(printf '%s' "${line%"$cr"}" | sed 's/^[[:space:]]*//; s/[[:space:]]*$//')
        case $line in
            '['*']') section=$(printf '%s' "${line#?}" | sed 's/\]$//; s/^[[:space:]]*//; s/[[:space:]]*$//'); continue ;;
            *=*) ;;
            *) continue ;;
        esac
        key=$(printf '%s' "${line%%=*}" | sed 's/[[:space:]]*$//')
        value=$(printf '%s' "${line#*=}" | sed 's/^[[:space:]]*//')
        if [ "$section.$key" = interop.enabled ] && [ "$value" = false ]; then
            echo "$name: Linux interop is turned off in $conf" >&2
            exit 1
        fi
    done < "$conf"
fi

token=$(cat "$HOME/.wsmac/interop-token" 2>/dev/null)
if [ -z "$token" ]; then
    echo "$name: no interop token in ~/.wsmac/interop-token; run Quince guest setup" >&2
    exit 1
fi

# L-215: the host maps /Volumes/<share> by name. A real macOS volume with a share's name is not
# that share: only C2's link (to /Users/wsm/Windows/<name>) counts.
on_real_volume() {
    case $1 in /Volumes/*) ;; *) return 1 ;; esac
    v=${1#/Volumes/}
    v=${v%%/*}
    [ "$(readlink "/Volumes/$v" 2>/dev/null)" != "/Users/wsm/Windows/$v" ]
}
cwd=$PWD
on_real_volume "$cwd" && cwd=/   # relative arguments then map to nothing on the host
for a in "$@"; do
    if on_real_volume "$a"; then
        echo "$name: $a: not a path on a shared folder" >&2
        exit 1
    fi
done

b64() { printf '%s' "$1" | base64 | tr -d '\n'; }
body="{\"cwd\":\"$(b64 "$cwd")\",\"argv\":[\"$(b64 "$name")\""
for a in "$@"; do body="$body,\"$(b64 "$a")\""; done
body="$body]}"

header=
trap '[ -z "$header" ] || rm -f "$header"' EXIT
trap 'exit 1' INT TERM HUP   # through the EXIT trap: sh skips it when a signal ends the shell
header=$( (umask 077; mktemp "${TMPDIR:-/tmp}/wsmac-interop.XXXXXXXX") ) || exit 1
printf 'Authorization: Bearer %s\n' "$token" > "$header"
# --noproxy: a wsmac session exports http_proxy (alpha T2), and 10.0.2.2 is never behind it.
reply=$(printf '%s' "$body" | "$curl" -sS -m 15 --noproxy '*' -H "@$header" -H 'Content-Type: application/json' \
    --data-binary @- "http://10.0.2.2:$port/api/interop/exec")

case $reply in
    *'"ok":true'*) exit 0 ;;
esac
# The JSON string up to its first unescaped quote, then \" and \\ unescaped (BSD and GNU sed -E).
error=$(printf '%s' "$reply" | sed -nE 's/.*"error":"(([^"\\]|\\.)*)".*/\1/p' | sed 's/\\\(.\)/\1/g')
printf '%s: %s\n' "$name" "${error:-no reply from Quince on the host}" >&2   # not echo: some sh echo builtins read backslash escapes
exit 1
