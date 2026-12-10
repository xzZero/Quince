#!/bin/sh
# WSMac keychain helper (P4 K1). wsmacd runs this as the runtime user with "sh -s"; the variables
# and the file come first on stdin (keychain.hpp), so no password is ever in a command line: the
# passwords reach "security -i" on its stdin only.
#
#   WSMAC_KC_MODE       identity (.p12/.pfx), profile (.mobileprovision/.provisionprofile) or unlock
#   WSMAC_KC_PASSWORD   the login keychain's password (the runtime password)
#   WSMAC_P12_PASSWORD  the identity file's password (identity only)
#   wsmac_kc_file       a function that prints the file, base64 (identity and profile)
#
# Output: "KEYCHAIN identity <name>", "KEYCHAIN profile <UUID>" or "KEYCHAIN unlocked"; on failure
# "ERROR <text>" and exit 1 (2 for bad input).
# Host tests only: WSMAC_TEST_ROOT prefixes $HOME's keychain and profile folders.
set -u
umask 077
root=${WSMAC_TEST_ROOT-}
kc=$root$HOME/Library/Keychains/login.keychain-db
die() { printf 'ERROR %s\n' "$2"; exit "$1"; }

case ${WSMAC_KC_MODE-} in identity|profile|unlock) ;; *) die 2 "Unknown keychain request." ;; esac

tmp=$(mktemp -d "${TMPDIR:-/tmp}/wsmac-kc.XXXXXXXX") || die 1 "Could not make a temporary folder."
trap 'rm -rf "$tmp"' EXIT
if [ "$WSMAC_KC_MODE" != unlock ]; then
    # macOS base64 decodes with -D; GNU (host tests) with -d.
    if base64 -D </dev/null >/dev/null 2>&1; then dec='base64 -D'; else dec='base64 -d'; fi
    wsmac_kc_file | $dec > "$tmp/item" || die 1 "The file did not arrive intact."
fi

identities() {
    security find-identity -p codesigning "$kc" 2>/dev/null | sed -n 's/^ *[0-9][0-9]*) [0-9A-F]* "\(.*\)".*$/\1/p' | sort -u
}
# The first line of security's output that reports a failure, if any.
failed_line() { grep -iE 'error|fail|incorrect|not correct' "$tmp/out" | head -n 1; }

case $WSMAC_KC_MODE in
identity)
    identities > "$tmp/before"
    # One security -i session; its stdin holds the three commands and both passwords.
    printf '%s\n' \
        "unlock-keychain -p \"$WSMAC_KC_PASSWORD\" \"$kc\"" \
        "import \"$tmp/item\" -k \"$kc\" -f pkcs12 -P \"$WSMAC_P12_PASSWORD\" -T /usr/bin/codesign -T /usr/bin/security" \
        "set-key-partition-list -S apple-tool:,apple:,codesign: -s -k \"$WSMAC_KC_PASSWORD\" \"$kc\"" \
        | security -i > "$tmp/out" 2>&1
    [ -z "$(failed_line)" ] || die 1 "security could not import the identity: $(failed_line)"
    identities > "$tmp/after"
    name=$(comm -13 "$tmp/before" "$tmp/after" | head -n 1)
    [ -n "$name" ] || name=$(head -n 1 "$tmp/after")
    printf 'KEYCHAIN identity %s\n' "$name"
    ;;
profile)
    uuid=$(security cms -D -i "$tmp/item" 2>/dev/null | plutil -extract UUID raw -o - - 2>/dev/null)
    printf '%s\n' "$uuid" | grep -Eqx '[0-9A-Fa-f-]{36}' || die 2 "The profile has no valid UUID."
    dir="$root$HOME/Library/Developer/Xcode/UserData/Provisioning Profiles"
    mkdir -p "$dir" && cp "$tmp/item" "$dir/$uuid.mobileprovision" || die 1 "The profile could not be saved."
    printf 'KEYCHAIN profile %s\n' "$uuid"
    ;;
unlock)
    # set-keychain-settings without -t: the keychain no longer locks after a timeout.
    printf '%s\n' "unlock-keychain -p \"$WSMAC_KC_PASSWORD\" \"$kc\"" "set-keychain-settings \"$kc\"" \
        | security -i > "$tmp/out" 2>&1
    [ -z "$(failed_line)" ] || die 1 "security could not unlock the keychain: $(failed_line)"
    printf 'KEYCHAIN unlocked\n'
    ;;
esac
