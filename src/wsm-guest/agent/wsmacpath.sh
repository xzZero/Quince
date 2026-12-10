#!/bin/sh
# wsmacpath [-u|-w|-m] <path>: maps Windows paths inside WSMac's shares to guest paths and back,
# like WSL's wslpath.
#   -u  Windows to guest (default): H:\WSMac-share\a -> /Volumes/WSMac-share/a (C:\a -> /Volumes/C/a
#       when the whole C: drive is shared); /Users/wsm/Windows/<share>/a when /Volumes/<share> is not
#       C2's link (a real macOS volume of that name, L-215)
#   -w  guest to Windows: /Volumes/<share>/a, ~/Windows/<share>/a, /Users/wsm/Windows/<share>/a
#   -m  guest to Windows with forward slashes: H:/WSMac-share/a
# The shares come from ${WSMAC_SHARES:-/usr/local/wsmac/shares}, one "name<TAB>Windows root" per
# line (installed by wsmac-guest-setup.sh); for -u the longest matching root wins, ASCII without case.
# No other file access (works without Full Disk Access) but readlink on /Volumes/<share>. Must match wsm/guest_paths.hpp; both are
# tested against tests/fixtures/wsmac_paths_vectors.tsv with tests/fixtures/wsmac_shares.tsv.
set -f
usage() { echo "usage: wsmacpath [-u|-w|-m] <path>" >&2; exit 2; }
mode=u
case ${1-} in -u|-w|-m) mode=${1#-}; shift ;; -*) usage ;; esac
[ $# -eq 1 ] || usage
p=$1
table=${WSMAC_SHARES:-/usr/local/wsmac/shares}
fail() { printf 'wsmacpath: %s is not shared with macOS; add it in WSMac Settings > Sharing\n' "$p" >&2; exit 1; }
# L-215: /Volumes/<name> is the share only while it is C2's link to it; a real macOS volume can
# have the same name. The share itself is always /Users/wsm/Windows/<name>.
mounts=/Users/wsm/Windows
is_share_link() { [ "$(readlink "/Volumes/$1" 2>/dev/null)" = "$mounts/$1" ]; }
# Backslash kept in a variable: its escaping inside case brackets differs between shells.
bs='\'
nl='
'
tab=$(printf '\t')
cr=$(printf '\r')
case $p in *"$nl"*|*[[:cntrl:]]*) fail ;; esac
[ -r "$table" ] || fail

upper() { printf %s "$1" | tr abcdefghijklmnopqrstuvwxyz ABCDEFGHIJKLMNOPQRSTUVWXYZ; }
# A share root without trailing backslashes, except a drive root, which keeps "C:\".
trim_root() {
    r=$1
    while [ ${#r} -gt 3 ]; do
        case $r in *"$bs") r=${r%?} ;; *) break ;; esac
    done
}

# Sets out to the segments of $1 (split on /) joined by $2; empty segments dropped.
# Fails on ".", "..", ":" or a backslash (which would be a separator on Windows).
join_segments() {
    out=
    IFS=/
    for seg in $1; do
        case $seg in '') continue ;; .|..|*:*|*"$bs"*) fail ;; esac
        out=$out$2$seg
    done
    unset IFS
}

if [ "$mode" = u ]; then
    case $p in
        [ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz]:/*) ;;
        [ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz]:"$bs"*) ;;
        *) fail ;;
    esac
    letter=$(upper "${p%"${p#?}"}")
    rest=$(printf %s "${p#???}" | tr "$bs$bs" /)
    join_segments "$rest" "$bs"
    win=$letter:${out:-$bs}
    uwin=$(upper "$win")
    while IFS="$tab" read -r name root; do
        root=${root%"$cr"}
        [ -n "$name" ] && [ -n "$root" ] || continue
        trim_root "$root"
        ur=$(upper "$r")
        case $uwin in
            "$ur") ;;
            "$ur"*) case $r in *"$bs") ;; *) case $uwin in "$ur$bs"*) ;; *) continue ;; esac ;; esac ;;
            *) continue ;;
        esac
        # The longest matching root wins (a share inside another share), like the host.
        [ ${#r} -gt ${best_len:-0} ] || continue
        best_len=${#r}
        best_name=$name
    done < "$table"
    [ -n "${best_len-}" ] || fail
    # Drop as many characters as the root has; what is left keeps its own case.
    tail=$win
    i=0
    while [ $i -lt "$best_len" ]; do tail=${tail#?}; i=$((i + 1)); done
    tail=$(printf %s "$tail" | tr "$bs$bs" /)
    tail=${tail#/}
    vol=/Volumes
    is_share_link "$best_name" || vol=$mounts
    printf '%s/%s%s\n' "$vol" "$best_name" "${tail:+/$tail}"
    exit 0
fi

case $p in
    /Volumes/*) rest=${p#/Volumes/} ;;
    "~/Windows/"*) rest=${p#"~/Windows/"} ;;
    /Users/wsm/Windows/*) rest=${p#/Users/wsm/Windows/} ;;
    *) fail ;;
esac
want=${rest%%/*}
[ -n "$want" ] || fail
while IFS="$tab" read -r name root; do
    root=${root%"$cr"}
    [ "$name" = "$want" ] && [ -n "$root" ] || continue
    case $p in /Volumes/*)
        is_share_link "$want" || {
            printf 'wsmacpath: /Volumes/%s is a macOS volume, not the WSMac share; use ~/Windows/%s\n' "$want" "$want" >&2
            exit 1
        } ;;
    esac
    trim_root "$root"
    join_segments "${rest#"$want"}" "$bs"
    case $r in *"$bs") res=${r%?}$out ;; *) res=$r$out ;; esac
    [ -n "$out" ] || res=$r
    [ "$mode" = m ] && res=$(printf %s "$res" | tr "$bs$bs" /)
    printf '%s\n' "$res"
    exit 0
done < "$table"
fail
