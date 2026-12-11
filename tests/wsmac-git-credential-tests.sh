#!/bin/bash
# P4 E3: runs the guest's git-credential-wsmac helper (with sh) against a curl stub. Nothing leaves
# the host, and only fake credentials are used.
set -u
helper=$1
base=$(mktemp -d "${TMPDIR:-/tmp}/wsmac-git-credential-tests.XXXXXXXX")
cleanup() {
    case "$base" in */wsmac-git-credential-tests.*) rm -rf -- "$base" ;; *) exit 1 ;; esac
}
trap cleanup EXIT
fail=0
token=0123456789abcdef0123456789abcdef

mkdir -p "$base/bin" "$base/home/.wsmac" "$base/tmp"
printf '%s\n' "$token" > "$base/home/.wsmac/interop-token"
sed 's/@WSMAC_API_PORT@/17521/' "$helper" > "$base/bin/git-credential-wsmac"
# The curl stub records its argv (one per line), the header file it was given, and stdin.
cat > "$base/bin/curl" <<'EOF'
#!/bin/sh
: > "$STUB_DIR/args"
for a in "$@"; do printf '%s\n' "$a" >> "$STUB_DIR/args"; done
prev=
for a in "$@"; do
    case $prev in -H) case $a in @*) cat "${a#@}" > "$STUB_DIR/header"; echo "${a#@}" > "$STUB_DIR/header-path" ;; esac ;; esac
    prev=$a
done
cat > "$STUB_DIR/stdin"
[ -z "${STUB_SLEEP-}" ] || sleep "$STUB_SLEEP"
printf '%s' "$STUB_REPLY"
EOF
chmod +x "$base/bin/curl"
export STUB_DIR=$base HOME=$base/home WSMAC_CURL=$base/bin/curl TMPDIR=$base/tmp
b64() { printf '%s' "$1" | base64 | tr -d '\n'; }

# get: the request goes base64 in the body, the answer is decoded to stdout.
answer='protocol=https
host=github.com
username=fake-user
password=fake-pass
'
export STUB_REPLY="{\"ok\":true,\"output\":\"$(b64 "$answer")\"}"
request='protocol=https
host=github.com
'
out=$(printf '%s' "$request" | sh "$base/bin/git-credential-wsmac" get); rc=$?
[ $rc -eq 0 ] || { echo "FAIL get: exit $rc"; fail=1; }
[ "$out" = "$(printf '%s' "$answer")" ] || { echo "FAIL get output: [$out]"; fail=1; }
expected="{\"op\":\"get\",\"input\":\"$(b64 "$request")\"}"
[ "$(cat "$base/stdin")" = "$expected" ] || { echo "FAIL body: $(cat "$base/stdin") expected $expected"; fail=1; }
grep -qx 'http://10.0.2.2:17521/api/interop/git-credential' "$base/args" || { echo "FAIL url: $(cat "$base/args")"; fail=1; }
grep -A1 -x -- '--noproxy' "$base/args" | grep -qx '*' || { echo "FAIL proxy: $(cat "$base/args")"; fail=1; }
grep -qx "Authorization: Bearer $token" "$base/header" || { echo "FAIL header file: $(cat "$base/header")"; fail=1; }
[ ! -e "$(cat "$base/header-path")" ] || { echo "FAIL header file left behind"; fail=1; }

# store: the password goes on curl's stdin only, never in its argv; no file keeps it.
export STUB_REPLY='{"ok":true,"output":""}'
printf 'protocol=https\nhost=github.com\nusername=fake-user\npassword=fake-pass\n' |
    sh "$base/bin/git-credential-wsmac" store || { echo "FAIL store"; fail=1; }
grep -q '"op":"store"' "$base/stdin" || { echo "FAIL store op: $(cat "$base/stdin")"; fail=1; }
grep -q 'fake-pass\|ZmFrZS1wYXNz' "$base/args" && { echo "FAIL password in curl argv"; fail=1; }
grep -q "$token" "$base/args" && { echo "FAIL token in curl argv"; fail=1; }
[ -z "$(ls -A "$base/tmp")" ] || { echo "FAIL files left in TMPDIR: $(ls -A "$base/tmp")"; fail=1; }

# P2 X3: the helper sends control characters (CR, \001, an injected protocol line) on byte for
# byte; it never strips or splits them. The stub only replies as the host would: the host's
# refusal itself is proven by the C++ vectors (git_credential_input, wsmac_git_credential_tests).
export STUB_REPLY='{"ok":false,"error":"The credential request has a control character."}'
inject=$(printf 'protocol=https\nhost=github.com\r\x01\nprotocol=http\n')
out=$(printf '%s' "$inject" | sh "$base/bin/git-credential-wsmac" get 2>/dev/null); rc=$?
[ $rc -eq 1 ] && [ -z "$out" ] || { echo "FAIL inject: exit $rc [$out]"; fail=1; }
[ "$(cat "$base/stdin")" = "{\"op\":\"get\",\"input\":\"$(b64 "$inject")\"}" ] || { echo "FAIL inject body: $(cat "$base/stdin")"; fail=1; }

# An unknown operation is ignored (git's protocol): exit 0, curl not run.
rm -f "$base/args"
sh "$base/bin/git-credential-wsmac" capability < /dev/null; rc=$?
[ $rc -eq 0 ] && [ ! -e "$base/args" ] || { echo "FAIL unknown op: exit $rc"; fail=1; }

# A refusal (sharing off on the host): the message, exit 1, nothing on stdout.
export STUB_REPLY='{"ok":false,"error":"Git credential sharing is off. Set [interop] gitCredentials=true in quince.conf."}'
out=$(printf 'protocol=https\nhost=github.com\n' | sh "$base/bin/git-credential-wsmac" get 2>"$base/err"); rc=$?
[ $rc -eq 1 ] && [ -z "$out" ] || { echo "FAIL refused: exit $rc [$out]"; fail=1; }
grep -q 'gitCredentials=true' "$base/err" || { echo "FAIL refused message: $(cat "$base/err")"; fail=1; }

# S2 (S1 follow-up): TERM or HUP while curl runs: the helper still removes the header file.
for sig in TERM HUP; do
    rm -f "$base/header-path"
    (STUB_SLEEP=1 exec sh "$base/bin/git-credential-wsmac" get </dev/null) & pid=$!
    i=0
    while [ ! -s "$base/header-path" ] && [ $i -lt 200 ]; do sleep 0.05; i=$((i + 1)); done
    kill -$sig $pid
    wait $pid
    [ -s "$base/header-path" ] && [ ! -e "$(cat "$base/header-path")" ] || { echo "FAIL $sig: header file left behind"; fail=1; }
done

# S2 (S1 follow-up): an error with JSON-escaped quotes and backslashes is printed whole.
export STUB_REPLY='{"ok":false,"error":"a \"b c\" d\\e: refused"}'
out=$(printf 'protocol=https\nhost=github.com\n' | sh "$base/bin/git-credential-wsmac" get 2>&1); rc=$?
[ $rc -eq 1 ] && [ "$out" = 'git-credential-wsmac: a "b c" d\e: refused' ] || { echo "FAIL escaped error: exit $rc [$out]"; fail=1; }

# No reply (curl fails): exit 1.
export STUB_REPLY=''
out=$(printf 'protocol=https\nhost=github.com\n' | sh "$base/bin/git-credential-wsmac" get 2>&1)
[ $? -eq 1 ] && [ "$out" = "git-credential-wsmac: no reply from Quince on the host" ] || { echo "FAIL no reply: [$out]"; fail=1; }

# No token: exit 1 with a message, curl not run.
rm -f "$base/home/.wsmac/interop-token" "$base/args"
printf 'protocol=https\nhost=github.com\n' | sh "$base/bin/git-credential-wsmac" get 2>/dev/null; rc=$?
[ $rc -eq 1 ] && [ ! -e "$base/args" ] || { echo "FAIL no token: exit $rc"; fail=1; }

[ $fail -eq 0 ] && echo "wsmac-git-credential-tests: ok"
exit $fail
