#!/bin/bash
# Runs the guest interop shim (with sh) against a curl stub on PATH. Nothing leaves the host.
set -u
shim=$1
base=$(mktemp -d "${TMPDIR:-/tmp}/wsmac-interop-tests.XXXXXXXX")
cleanup() {
    case "$base" in */wsmac-interop-tests.*) rm -rf -- "$base" ;; *) exit 1 ;; esac
}
trap cleanup EXIT
fail=0
token=0123456789abcdef0123456789abcdef

mkdir -p "$base/bin" "$base/home/.wsmac" "$base/etc" "$base/x" "$base/tmp"
printf '%s\n' "$token" > "$base/home/.wsmac/interop-token"
sed 's/@WSMAC_API_PORT@/17521/' "$shim" > "$base/bin/xdg-open"
cp "$base/bin/xdg-open" "$base/bin/code"
# The curl stub records its argv (one per line), the header file it was given, and stdin.
cat > "$base/bin/curl" <<'EOF'
#!/bin/sh
: > "$STUB_DIR/args"
for a in "$@"; do printf '%s\n' "$a" >> "$STUB_DIR/args"; done
prev=
for a in "$@"; do
    case $prev in -H) case $a in @*) cat "${a#@}" > "$STUB_DIR/header"; stat -c %a "${a#@}" > "$STUB_DIR/header-mode"
                                    echo "${a#@}" > "$STUB_DIR/header-path" ;; esac ;; esac
    prev=$a
done
cat > "$STUB_DIR/stdin"
[ -z "${STUB_SLEEP-}" ] || sleep "$STUB_SLEEP"
printf '%s' "$STUB_REPLY"
EOF
chmod +x "$base/bin/curl"
export STUB_DIR=$base HOME=$base/home WSMAC_TEST_ROOT=$base WSMAC_CURL=$base/bin/curl TMPDIR=$base/tmp

# xdg-open . in a folder: base64 cwd and argv, token only in the header file, file removed after.
export STUB_REPLY='{"ok":true,"pid":42}'
(cd "$base/x" && sh "$base/bin/xdg-open" .); rc=$?
[ $rc -eq 0 ] || { echo "FAIL ok: exit $rc"; fail=1; }
cwd64=$(printf '%s' "$base/x" | base64 | tr -d '\n')
expected="{\"cwd\":\"$cwd64\",\"argv\":[\"eGRnLW9wZW4=\",\"Lg==\"]}"
[ "$(cat "$base/stdin")" = "$expected" ] || { echo "FAIL body: $(cat "$base/stdin") expected $expected"; fail=1; }
grep -q "$token" "$base/args" && { echo "FAIL token in curl argv"; fail=1; }
grep -qx "Authorization: Bearer $token" "$base/header" || { echo "FAIL header file: $(cat "$base/header")"; fail=1; }
[ ! -e "$(cat "$base/header-path")" ] || { echo "FAIL header file left behind"; fail=1; }
[ "$(cat "$base/header-mode")" = 600 ] || { echo "FAIL header file mode: $(cat "$base/header-mode")"; fail=1; }

# S1 (D2 minor): TERM or HUP while curl runs: the shim still removes the header file.
for sig in TERM HUP; do
    rm -f "$base/header-path"
    (cd "$base/x" && STUB_SLEEP=1 exec sh "$base/bin/xdg-open" .) & pid=$!
    i=0
    while [ ! -s "$base/header-path" ] && [ $i -lt 200 ]; do sleep 0.05; i=$((i + 1)); done
    kill -$sig $pid
    wait $pid
    [ -s "$base/header-path" ] && [ ! -e "$(cat "$base/header-path")" ] || { echo "FAIL $sig: header file left behind"; fail=1; }
done
grep -qx 'http://10.0.2.2:17521/api/interop/exec' "$base/args" || { echo "FAIL url: $(cat "$base/args")"; fail=1; }
# Alpha T2: a wsmac session sets http_proxy; the host is never reached through a proxy.
grep -A1 -x -- '--noproxy' "$base/args" | grep -qx '*' || { echo "FAIL proxy: $(cat "$base/args")"; fail=1; }

# Arguments with spaces, quotes and newlines are encoded whole.
(cd "$base/x" && sh "$base/bin/xdg-open" -n "a \"b\"
c") || { echo "FAIL odd args"; fail=1; }
odd64=$(printf '%s' "a \"b\"
c" | base64 | tr -d '\n')
grep -q "\"LW4=\",\"$odd64\"" "$base/stdin" || { echo "FAIL odd args body: $(cat "$base/stdin")"; fail=1; }

# L-215: an argument on a real macOS volume named like a share is refused before curl runs;
# C2's link of the same name passes. readlink is a stub here (this host has no /Volumes).
cat > "$base/bin/readlink" <<'EOF'
#!/bin/sh
case $1 in /Volumes/WSMac-share) printf '/Users/wsm/Windows/WSMac-share\n' ;; /Volumes/E) printf '/elsewhere\n' ;; *) exit 1 ;; esac
EOF
chmod +x "$base/bin/readlink"
rm -f "$base/args"
out=$(cd "$base/x" && PATH="$base/bin:$PATH" sh "$base/bin/xdg-open" /Volumes/E/x 2>&1); rc=$?
[ $rc -eq 1 ] && [ ! -e "$base/args" ] || { echo "FAIL real volume: exit $rc"; fail=1; }
case $out in *"/Volumes/E/x: not a path on a shared folder"*) ;; *) echo "FAIL real volume: message [$out]"; fail=1 ;; esac
(cd "$base/x" && PATH="$base/bin:$PATH" sh "$base/bin/xdg-open" /Volumes/WSMac-share/y) || { echo "FAIL share link"; fail=1; }
grep -q "\"$(printf '%s' /Volumes/WSMac-share/y | base64 | tr -d '\n')\"" "$base/stdin" || { echo "FAIL share link body"; fail=1; }

# A refusal: the error is printed, exit 1.
export STUB_REPLY='{"ok":false,"error":"--install-extension: option not allowed for code"}'
out=$(cd "$base/x" && sh "$base/bin/code" --install-extension x 2>&1); rc=$?
[ $rc -eq 1 ] || { echo "FAIL refused: exit $rc"; fail=1; }
case $out in *"option not allowed"*) ;; *) echo "FAIL refused: message [$out]"; fail=1 ;; esac

# A host error is printed as is, exit 1.
export STUB_REPLY='{"ok":false,"error":"no graphical session"}'
out=$(cd "$base/x" && sh "$base/bin/xdg-open" . 2>&1); rc=$?
[ $rc -eq 1 ] && [ "$out" = "xdg-open: no graphical session" ] || { echo "FAIL no session: exit $rc [$out]"; fail=1; }

# S1 (D2 minor): an error with JSON-escaped quotes and backslashes is printed whole.
export STUB_REPLY='{"ok":false,"error":"a \"b c\" d\\e: not a path in a shared folder"}'
out=$(cd "$base/x" && sh "$base/bin/xdg-open" . 2>&1); rc=$?
[ $rc -eq 1 ] && [ "$out" = 'xdg-open: a "b c" d\e: not a path in a shared folder' ] || { echo "FAIL escaped error: exit $rc [$out]"; fail=1; }

# No reply (curl fails): exit 1.
export STUB_REPLY=''
out=$(cd "$base/x" && sh "$base/bin/xdg-open" . 2>&1); rc=$?
[ $rc -eq 1 ] && [ "$out" = "xdg-open: no reply from Quince on the host" ] || { echo "FAIL no reply: exit $rc [$out]"; fail=1; }

# [interop] enabled=false in /etc/wsmac.conf: refused before curl runs.
export STUB_REPLY='{"ok":true,"pid":1}'
rm -f "$base/args"
printf '[interop]\r\n  enabled = false\r\n' > "$base/etc/wsmac.conf"
out=$(cd "$base/x" && sh "$base/bin/xdg-open" . 2>&1); rc=$?
[ $rc -eq 1 ] || { echo "FAIL disabled: exit $rc"; fail=1; }
[ ! -e "$base/args" ] || { echo "FAIL disabled: curl ran"; fail=1; }
case $out in *"interop is turned off"*) ;; *) echo "FAIL disabled: message [$out]"; fail=1 ;; esac

# No token file: exit 1 with a message, curl not run.
rm -f "$base/etc/wsmac.conf" "$base/home/.wsmac/interop-token"
out=$(cd "$base/x" && sh "$base/bin/xdg-open" . 2>&1); rc=$?
[ $rc -eq 1 ] && [ ! -e "$base/args" ] || { echo "FAIL no token: exit $rc"; fail=1; }
[ "$out" = "xdg-open: no interop token in ~/.wsmac/interop-token; run Quince guest setup" ] || { echo "FAIL no token: message [$out]"; fail=1; }

[ $fail -eq 0 ] && echo "wsmac-interop-shim-tests: ok"
exit $fail
