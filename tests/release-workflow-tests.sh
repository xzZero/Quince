#!/usr/bin/env bash
# P8 W1: lints .github/workflows/release.yml. It may only make a DRAFT release, from the pinned QEMU build,
# with a --release source bundle and verify-release.sh before the release exists. The workflow is never run here.
set -u
root=${1:-.}
w=$root/.github/workflows/release.yml q=$root/.github/workflows/qemu-build.yml
rc=0
fail() { echo "FAIL $*"; rc=1; }
[[ -f $w ]] || { echo "FAIL $w missing"; exit 1; }

# The step names, in this order (other steps may sit between them).
names=("Check out source" "Resolve version" "Install build packages (snapshot)" "Configure" "Build native targets"
  "Run headless tests" "Build patched QEMU" "QEMU ship gate" "Fetch pinned AppImage tools" "Lock Ubuntu sources"
  "Make GPL source bundle" "Build AppImage" "Write checksums" "Verify assets" "Create draft release")
mapfile -t got < <(sed -n 's/^ *- name: //p' "$w")
i=0
for g in "${got[@]}"; do [[ $i -lt ${#names[@]} && $g == "${names[$i]}" ]] && i=$((i + 1)); done
[[ $i == "${#names[@]}" ]] || fail "steps: '${names[$i]}' missing or out of order"
line() { grep -n -- "$1" "$w" | grep -vE "^[0-9]+: *#" | head -n1 | cut -d: -f1; }   # first non-comment line of a pattern
# The commands without comment lines, continuation lines joined.
flat=$(grep -vE "^ *#" "$w" | sed -e :a -e "/\\\\$/N; s/\\\\\n *//; ta")

grep -q '^    runs-on: ubuntu-24.04$' "$w" || fail "runs-on is not ubuntu-24.04"
grep -qE '^(  )?permissions:' "$w" || fail "no permissions at workflow or job level"
! grep -qE 'write-all|(actions|packages|id-token|pull-requests|issues|deployments|attestations): write' "$w" || fail "permission broader than contents: write"
! grep -E 'uses:' "$w" | grep -vqE '@[0-9a-f]{40}( |$)' || fail "an action is not pinned by SHA"
! grep -qE 'secrets\.' "$w" || fail "a secret other than GITHUB_TOKEN"

# Draft only: one gh release call, with --draft, and nothing that publishes, edits or pushes.
[[ $(grep -c 'gh release' <<<"$flat") == 1 ]] || fail "not exactly one 'gh release' call"
grep -qE 'gh release create .* --draft( |$)' <<<"$flat" || fail "gh release create without --draft"
! grep -qE 'gh release (edit|upload|delete)|--draft=false|draft: false|git push|gh api|softprops/' "$w" || fail "a step publishes, edits or pushes"
grep -q 'gh release create .*--target "$GITHUB_SHA" .*--notes-file "docs/release/' <<<"$flat" || fail "release without target or notes file"

# Untrusted input reaches scripts only through env.
! grep -E 'inputs\.version|github\.ref_name|github\.head_ref' "$w" | grep -vqE '^ +[A-Z_]+: \$\{\{' || fail "an input is expanded inside a script"

# The bundle: --release, never partial.
grep -q 'make-source-bundle.sh .*--release' "$w" || fail "make-source-bundle without --release"
grep -q 'make-source-bundle.sh .*--libs .*--runtime\|make-source-bundle.sh .*--runtime .*--libs' "$w" || fail "make-source-bundle without --libs and --runtime"
! grep -q QUINCE_BUNDLE_PARTIAL "$w" || fail "QUINCE_BUNDLE_PARTIAL appears"
! grep -qE 'QUINCE_BUNDLE_(OFFLINE|TEST_PINS)|QUINCE_UBUNTU_LOCK|--qemu-manifest|--dry-run.*\.AppImage' "$w" || fail "a test or dev override appears"
grep -q 'lock-ubuntu-sources.sh' "$w" && grep -q 'snapshot.ubuntu.com/ubuntu/%s\|snapshot.ubuntu.com/ubuntu/\$UBUNTU_SNAPSHOT' "$w" || fail "the lock is not made on the runner against the snapshot"

# Order: gate before the AppImage, lock before the bundle, checksums and verify before the release.
g=$(line 'packaging/qemu-gate.sh') a=$(line 'build-appimage.sh .*--sources "$RUNNER_TEMP/bundle"') l=$(line 'lock-ubuntu-sources.sh')
b=$(line 'make-source-bundle.sh') s=$(line 'sha256sum Quince-') v=$(line 'verify-release.sh') r=$(line 'gh release create')
for x in g a l b s v r; do [[ -n ${!x} ]] || fail "order: no line for $x"; done
if [[ $rc == 0 ]]; then
  (( g < a && l < b && b < a && s < v && v < r )) || fail "order: gate $g, lock $l, bundle $b, AppImage $a, sums $s, verify $v, release $r"
fi
grep -q 'verify-release.sh --dir dist --tag "v$VERSION"' "$w" || fail "verify-release does not check dist/"

# Drift: the QEMU build line and the apt snapshot block are the ones qemu-build.yml uses (WSMac A2-14).
bl() { grep -E '^ +run: scripts/build-qemu-reims.sh' "$1"; }
[[ -n $(bl "$q") && "$(bl "$w")" == "$(bl "$q")" ]] || fail "QEMU build line differs from qemu-build.yml"
apt() { sed -n '/sudo rm -f \/etc\/apt\/sources.list.d\/\*/,/check-apt-snapshot.sh packages/p' "$1"; }
[[ -n $(apt "$q") && "$(apt "$w")" == "$(apt "$q")" ]] || fail "apt snapshot block differs from qemu-build.yml"
grep -qx '      RUSTUP_HOME: /home/runner/rustup' "$w" && grep -qx '      CARGO_HOME: /home/runner/cargo' "$w" || fail "RUSTUP_HOME/CARGO_HOME differ from qemu-build.yml"

exit $rc
