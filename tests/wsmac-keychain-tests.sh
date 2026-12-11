#!/bin/sh
# P4 K1: wsmac-keychain.sh under sh with a stub "security" that logs its argv and, for "-i", its
# stdin. $1: a folder with the stdin files wsmac_keychain_tests wrote (identity, profile, unlock).
set -u
in=$1
base=$(mktemp -d "${TMPDIR:-/tmp}/wsmac-keychain-tests.XXXXXXXX")
cleanup() {
    case "$base" in */wsmac-keychain-tests.*) rm -rf -- "$base" ;; *) exit 1 ;; esac
}
trap cleanup EXIT
fail=0
check() { "$@" || { echo "FAIL ($case): $*"; fail=1; }; }

mkdir -p "$base/bin" "$base/tmp"
# security: find-identity lists what import added; cms -D prints $PROFILE_UUID; -i logs its stdin.
cat > "$base/bin/security" <<'EOF'
#!/bin/sh
printf 'argv:%s\n' "$*" >> "$LOG"
case $1 in
    -i) while IFS= read -r line; do printf 'stdin:%s\n' "$line" >> "$LOG"
            case $line in import*) echo '  1) 0123ABCD "WSMac Test Signing"' >> "$STATE" ;; esac; done
        cp "$(ls -d "$TMPDIR"/wsmac-kc.* | head -n 1)/item" "$KEPT" 2>/dev/null ;;
    find-identity) cat "$STATE" 2>/dev/null; echo "     1 valid identities found" ;;
    cms) echo "$PROFILE_UUID" ;;
esac
exit 0
EOF
printf '#!/bin/sh\ncat\n' > "$base/bin/plutil"
chmod +x "$base/bin/security" "$base/bin/plutil"

# run <case> <stdin file>
run() {
    case=$1
    LOG=$base/$case.log; : > "$LOG"
    out=$(PATH="$base/bin:$PATH" HOME=/home WSMAC_TEST_ROOT="$base/root" TMPDIR="$base/tmp" LOG="$LOG" STATE="$base/$case.state" \
          KEPT="$base/$case.item" PROFILE_UUID="${PROFILE_UUID-}" sh -s < "$2" 2>&1)
    rc=$?
}

# Identity: argv never holds a password; security -i gets the three commands in order.
run identity "$in/identity"
check test "$rc" = 0
check test "$(printf '%s\n' "$out" | tail -n 1)" = 'KEYCHAIN identity WSMac Test Signing'
check test "$(grep -c '^argv:.*secret' "$LOG")" = 0
check grep -qx 'argv:-i' "$LOG"
kc=$base/root/home/Library/Keychains/login.keychain-db
check test "$(grep '^stdin:' "$LOG" | cut -c7- | cut -d' ' -f1 | tr '\n' ' ')" = 'unlock-keychain import set-key-partition-list '
check grep -qF "stdin:unlock-keychain -p \"kc-secret\" \"$kc\"" "$LOG"
check grep -qF -- '-f pkcs12 -P "p12-secret" -T /usr/bin/codesign -T /usr/bin/security' "$LOG"
check grep -qF "stdin:set-key-partition-list -S apple-tool:,apple:,codesign: -s -k \"kc-secret\" \"$kc\"" "$LOG"
check test "$(cat "$base/identity.item")" = 'P12-BYTES'   # the file arrived intact
check test -z "$(ls "$base/tmp")"                          # and its temporary copy is gone

# Profile: copied under its UUID; a UUID like ../x is refused.
PROFILE_UUID=12345678-ABCD-ef01-2345-6789abcdef01 run profile "$in/profile"
check test "$rc" = 0
check test "$(printf '%s\n' "$out" | tail -n 1)" = 'KEYCHAIN profile 12345678-ABCD-ef01-2345-6789abcdef01'
check test "$(cat "$base/root/home/Library/Developer/Xcode/UserData/Provisioning Profiles/12345678-ABCD-ef01-2345-6789abcdef01.mobileprovision")" = 'PROFILE-BYTES'
PROFILE_UUID=../x run badprofile "$in/profile"
check test "$rc" = 2
check test "$(ls "$base/root/home/Library/Developer/Xcode/UserData/Provisioning Profiles" | wc -l)" = 1
check test -z "$(ls "$base/tmp")"

# Unlock: unlock-keychain, then set-keychain-settings without a timeout.
run unlock "$in/unlock"
check test "$rc" = 0 && check test "$out" = 'KEYCHAIN unlocked'
check grep -qF "stdin:set-keychain-settings \"$kc\"" "$LOG"
check test "$(grep -c '^argv:.*secret' "$LOG")" = 0

[ "$fail" = 0 ] && echo "wsmac-keychain-tests: ok"
exit $fail
