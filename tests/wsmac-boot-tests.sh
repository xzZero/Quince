#!/bin/bash
# Runs the guest boot hook (with sh) against fixture /etc/wsmac.conf files under WSMAC_TEST_ROOT.
set -u
umask 022   # the script refuses a group-writable conf; Ubuntu defaults to 002
script=$1
base=$(mktemp -d "${TMPDIR:-/tmp}/wsmac-boot-tests.XXXXXXXX")
cleanup() {
    case "$base" in */wsmac-boot-tests.*) rm -rf -- "$base" ;; *) exit 1 ;; esac
}
trap cleanup EXIT
export WSMAC_TEST_ROOT=$base
mkdir -p "$base/etc" "$base/var/log"
fail=0

# No conf file: nothing runs, no log.
sh "$script" || { echo "FAIL no conf: exit $?"; fail=1; }
[ ! -e "$base/var/log/wsmac-boot.log" ] || { echo "FAIL no conf: log written"; fail=1; }

# Conf without boot.command (and a command key in another section): nothing runs.
printf '[interop]\nenabled=false\n[other]\ncommand=touch "$WSMAC_TEST_ROOT/wrong"\n' > "$base/etc/wsmac.conf"
sh "$script" || { echo "FAIL no key: exit $?"; fail=1; }
[ ! -e "$base/wrong" ] || { echo "FAIL no key: other section ran"; fail=1; }
[ ! -e "$base/var/log/wsmac-boot.log" ] || { echo "FAIL no key: log written"; fail=1; }

# boot.command runs through sh -c, CRLF and spaces tolerated, output appended to the log.
printf '# c\r\n[boot]\r\n  command = touch "$WSMAC_TEST_ROOT/booted"; echo hi; exit 3  \r\n' > "$base/etc/wsmac.conf"
sh "$script"; rc=$?
[ $rc -eq 3 ] || { echo "FAIL command: exit $rc"; fail=1; }
[ -e "$base/booted" ] || { echo "FAIL command: did not run"; fail=1; }
grep -q '^hi$' "$base/var/log/wsmac-boot.log" || { echo "FAIL command: output not logged"; fail=1; }
grep -q 'exit 3' "$base/var/log/wsmac-boot.log" || { echo "FAIL command: rc not logged"; fail=1; }

# L8: the conf must belong to root (the test user under WSMAC_TEST_ROOT) and not be group or
# other writable; otherwise nothing runs. A stub ls reports the owner and mode.
mkdir -p "$base/stub"
uid=$(id -u)
for listing in "-rw-rw-r-- 1 $uid 0" "-rw-r--rw- 1 $uid 0" "-rw-r--r-- 1 4242 0"; do
    printf '#!/bin/sh\nprintf "%%s\\n" "%s 10 Dec 1 00:00 conf"\n' "$listing" > "$base/stub/ls"
    chmod +x "$base/stub/ls"
    rm -f "$base/booted" "$base/var/log/wsmac-boot.log"
    PATH="$base/stub:$PATH" sh "$script"
    [ ! -e "$base/booted" ] || { echo "FAIL owner/mode $listing: command ran"; fail=1; }
    grep -q 'boot.command skipped' "$base/var/log/wsmac-boot.log" 2>/dev/null || { echo "FAIL owner/mode $listing: not logged"; fail=1; }
done

[ $fail -eq 0 ] && echo "wsmac-boot-tests: ok"
exit $fail
