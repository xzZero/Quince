#!/bin/bash
# Runs scripts/porting-map-check.sh against a throwaway git repo.
set -u
check=$(realpath "${1:-scripts/porting-map-check.sh}")
scratch=${QUINCE_TMP:-$HOME/Working_2/.quince-dev/tmp}
mkdir -p "$scratch"
repo=$(mktemp -d "$scratch/porting-map-test.XXXXXX")
trap 'rm -rf "$repo"' EXIT
fail=0
cd "$repo" && git init -q . || exit 1
mkdir -p src/a tests/fixtures/f scripts
touch src/a/x.cpp src/a/old.rc tests/fixtures/f/1.ppm tests/fixtures/f/2.ppm scripts/k.sh other.txt
git add -A

run() { out=$("$check" "$repo/map.md" 2>"$repo/err"); code=$?; }

: > map.md
run
[ $code -eq 1 ] || { echo "FAIL empty map: exit $code"; fail=1; }
for f in src/a/x.cpp src/a/old.rc tests/fixtures/f/1.ppm scripts/k.sh; do
    grep -qx "no row: $f" <<<"$out" || { echo "FAIL empty map: $f not listed"; fail=1; }
done
grep -q other.txt <<<"$out" && { echo "FAIL file outside the trees listed"; fail=1; }

cat > map.md <<'EOF'
| Path | Verdict | Phase | Notes |
| --- | --- | --- | --- |
| `src/a/x.cpp` | port | P1 | |
| `tests/fixtures/f/` | builds | P0 | directory row |
| `scripts/k.sh` | builds | P0 | |
| `scripts/b1.sh` | builds | P0 | added by Task B1 |
| `src/a/old.rc` | delete | P0 | |
| `src/a/gone.hpp` | delete | P0 | |
EOF
run
[ $code -eq 1 ] || { echo "FAIL delete row present: exit $code"; fail=1; }
[ "$out" = "delete row still exists: src/a/old.rc" ] || { echo "FAIL delete output: [$out]"; fail=1; }
grep -q 'warning: no such file: scripts/b1.sh' "$repo/err" || { echo "FAIL missing-file warning"; fail=1; }

git rm -qf src/a/old.rc
run
[ $code -eq 0 ] || { echo "FAIL complete map: exit $code [$out]"; fail=1; }

echo '| `src/a/x.cpp` | keep | P1 | |' >> map.md
run
grep -q 'bad verdict' <<<"$out" && [ $code -eq 1 ] || { echo "FAIL bad verdict accepted"; fail=1; }

[ $fail -eq 0 ] && echo "porting-map-check-tests: ok"
exit $fail
