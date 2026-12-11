#!/bin/sh
# quincepath [-g|-l] <path>: maps Linux host paths inside Quince's shares to guest paths and back.
# (WSL's wslpath -u/-w/-m describe Windows forms; Quince has none.)
#   -g  host to guest (default): /home/u/Quince-share/a -> /Volumes/Quince-share/a;
#       /Users/wsm/Windows/<share>/a when /Volumes/<share> is not C2's link (a real macOS volume of
#       that name, L-215)
#   -l  guest to host: /Volumes/<share>/a, ~/Windows/<share>/a, /Users/wsm/Windows/<share>/a
# The shares come from ${WSMAC_SHARES:-/usr/local/wsmac/shares}, one "name<TAB>host root" per line
# (installed by wsmac-guest-setup.sh); for -g the deepest matching root wins, byte-exact. Symlinks are
# not resolved. No other file access (works without Full Disk Access) but readlink on /Volumes/<share>.
# Must match wsm/guest_paths.hpp; both are tested against tests/fixtures/wsmac_paths_vectors.tsv with
# tests/fixtures/wsmac_shares.tsv.
set -f
usage() { echo "usage: quincepath [-g|-l] <path>" >&2; exit 2; }
mode=g
case ${1-} in -g|-l) mode=${1#-}; shift ;; -*) usage ;; esac
[ $# -eq 1 ] || usage
p=$1
table=${WSMAC_SHARES:-/usr/local/wsmac/shares}
fail() { printf 'quincepath: %s: not in a shared folder\n' "$p" >&2; exit 1; }
# L-215: /Volumes/<name> is the share only while it is C2's link to it; a real macOS volume can
# have the same name. The share itself is always /Users/wsm/Windows/<name>.
mounts=/Users/wsm/Windows
is_share_link() { [ "$(readlink "/Volumes/$1" 2>/dev/null)" = "$mounts/$1" ]; }
nl='
'
tab=$(printf '\t')
cr=$(printf '\r')
case $p in *"$nl"*|*[[:cntrl:]]*) fail ;; esac
[ -r "$table" ] || fail

# A share root without trailing slashes, except "/" itself.
trim_root() {
    r=$1
    while [ ${#r} -gt 1 ]; do
        case $r in */) r=${r%/} ;; *) break ;; esac
    done
}

# Sets out to the segments of $1 (split on /), each prefixed with /; empty segments dropped.
# Fails on "." or "..".
join_segments() {
    out=
    IFS=/
    for seg in $1; do
        case $seg in '') continue ;; .|..) fail ;; esac
        out=$out/$seg
    done
    unset IFS
}

if [ "$mode" = g ]; then
    case $p in /*) ;; *) fail ;; esac
    join_segments "$p"
    host=${out:-/}
    while IFS="$tab" read -r name root; do
        root=${root%"$cr"}
        [ -n "$name" ] && [ -n "$root" ] || continue
        trim_root "$root"
        case $host in
            "$r") ;;
            "$r"/*) ;;
            *) [ "$r" = / ] || continue ;;
        esac
        # The deepest matching root wins (a share inside another share), like the host.
        [ ${#r} -gt ${best_len:-0} ] || continue
        best_len=${#r}
        best_name=$name
        best_root=$r
    done < "$table"
    [ -n "${best_len-}" ] || fail
    tail=${host#"$best_root"}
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
            printf 'quincepath: /Volumes/%s is a macOS volume, not the Quince share; use ~/Windows/%s\n' "$want" "$want" >&2
            exit 1
        } ;;
    esac
    trim_root "$root"
    join_segments "${rest#"$want"}"
    [ "$r" = / ] && [ -n "$out" ] && r=
    printf '%s\n' "$r$out"
    exit 0
done < "$table"
fail
