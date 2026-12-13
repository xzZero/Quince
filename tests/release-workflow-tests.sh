#!/usr/bin/env bash
# P8 W1: lints .github/workflows/release.yml. It may only make a DRAFT release, from the pinned QEMU build,
# with a --release source bundle and verify-release.sh before the release exists. The write token lives only
# in the release job, which runs no build code. The workflow is never run here.
set -u
root=${1:-.}
w=$root/.github/workflows/release.yml q=$root/.github/workflows/qemu-build.yml
rc=0
fail() { echo "FAIL $*"; rc=1; }
[[ -f $w ]] || { echo "FAIL $w missing"; exit 1; }

# The step names, in this order (other steps may sit between them).
names=("Check out source" "Resolve version" "Install build packages (snapshot)" "Install Rust" "Fetch the pinned Rust trees"
  "Fetch the pinned QEMU build" "Unpack the pinned QEMU build" "QEMU ship gate" "Install GUI build packages (snapshot)"
  "Configure" "Build native targets" "Run headless tests" "Fetch pinned AppImage tools" "Lock Ubuntu sources"
  "Make GPL source bundle" "Build AppImage" "Write checksums" "Verify assets" "Create draft release")
mapfile -t got < <(sed -n 's/^ *- name: //p' "$w")
i=0
for g in "${got[@]}"; do [[ $i -lt ${#names[@]} && $g == "${names[$i]}" ]] && i=$((i + 1)); done
[[ $i == "${#names[@]}" ]] || fail "steps: '${names[$i]}' missing or out of order"
line() { grep -n -- "$1" "$w" | grep -vE "^[0-9]+: *#" | head -n1 | cut -d: -f1; }   # first non-comment line of a pattern
# The commands without comment lines, continuation lines joined.
flat=$(grep -vE "^ *#" "$w" | sed -e :a -e "/\\\\$/N; s/\\\\\n *//; ta")
# The two jobs: build (up to "  release:") and release (from it), without comment lines.
rj=$(grep -n '^  release:$' "$w" | cut -d: -f1)
[[ -n $rj ]] || { echo "FAIL no release job"; exit 1; }
build=$(head -n $((rj - 1)) "$w" | grep -vE '^ *#') rel=$(tail -n +"$rj" "$w" | grep -vE '^ *#')
relflat=$(sed -e :a -e "/\\\\$/N; s/\\\\\n *//; ta" <<<"$rel")   # continuation lines joined
grep -q '^  build:$' <<<"$build" || fail "no build job"
grep -q '^    needs: build$' <<<"$rel" || fail "release job does not need build"

grep -q '^    runs-on: ubuntu-24.04$' "$w" && ! grep -E '^    runs-on:' "$w" | grep -vq 'ubuntu-24.04$' || fail "runs-on is not ubuntu-24.04"
! grep -E 'uses:' "$w" | grep -vqE '@[0-9a-f]{40}( |$)' || fail "an action is not pinned by SHA"
! grep -qE 'secrets\.' "$w" || fail "a secret other than GITHUB_TOKEN"

# Permissions: read at the workflow and in build; contents: write only, and only in release.
grep -A1 '^permissions:' "$w" | grep -qx '  contents: read' || fail "workflow permissions are not contents: read"
grep -A1 '^    permissions:' <<<"$build" | grep -qx '      contents: read' || fail "build job permissions are not contents: read"
grep -A1 '^    permissions:' <<<"$rel" | grep -qx '      contents: write' || fail "release job permissions are not contents: write"
! grep -qE 'write-all|: write' <<<"$build" || fail "a write permission in the build job"
! grep -qE "^      actions:" <<<"$build" || fail "build job keeps an actions permission (R-2: QEMU comes from the pin release)"
! grep -E 'write-all|: write' <<<"$rel" | grep -vqx '      contents: write' || fail "a write permission other than contents: write"
# The token only in the release job; the checkouts keep no credentials.
# Two read-only uses: the QEMU pin and the AppImage tools pin downloads.
[[ $(grep -cE 'github\.token|GITHUB_TOKEN|GH_TOKEN' <<<"$build") == 2 && $(grep -cx '          GH_TOKEN: ${{ github.token }}' <<<"$build") == 2 ]] \
  || fail "the build job uses the token anywhere but the two pin release downloads"
n=$(grep -c 'uses: actions/checkout@' "$w")
[[ $n -ge 2 && $(grep -A2 'uses: actions/checkout@' "$w" | grep -c 'persist-credentials: false') == "$n" ]] || fail "a checkout without persist-credentials: false"
! grep -qE 'continue-on-error: *true|always\(\)' "$w" || fail "continue-on-error or always()"
! grep -qE '^  (pull_request_target|workflow_run):' "$w" || fail "pull_request_target or workflow_run trigger"

# No ${{ }} inside run: values reach scripts through env only.
inrun=$(awk '
  inb && (/^ *$/ || match($0, /^ */) && RLENGTH > ind) { print; next }
  { inb = 0 }
  /^ *(- )?run: *[|>]/ { inb = 1; match($0, /^ */); ind = RLENGTH; next }
  /^ *(- )?run: / { print }' "$w")
! grep -qF '${{' <<<"$inrun" || fail "\${{ }} inside a run block"

# Draft only: one gh release call, with --draft, and nothing that publishes, edits or pushes.
[[ $(grep -c 'gh release' <<<"$rel") == 1 && $(grep -c 'gh release create' <<<"$flat") == 1 ]] || fail "not exactly one 'gh release' call in the release job"
! grep 'gh release' <<<"$build" | grep -vq 'gh release download "$PIN_TAG" ' || fail "the build job uses gh release for more than the pin downloads"
grep -qE 'gh release create .* --draft( |$)' <<<"$flat" || fail "gh release create without --draft"
! grep -qE 'gh release (edit|upload|delete)|--draft=false|draft: false|"draft": *false|git push|softprops/' "$w" || fail "a step publishes, edits or pushes"
! grep -qE 'api\.github\.com|gh api .*(-X|--method|-f |-F |--field|--raw-field|--input)' "$w" || fail "a GitHub API write or direct API call"
grep -q 'gh release create .*--target "$GITHUB_SHA" .*--notes-file "docs/release/' <<<"$flat" || fail "release without target or notes file"

# The release job runs repo scripts only: nothing from rustup, cargo, QEMU or the Quince build.
! grep -qE 'rustup|cargo|CARGO_HOME|build-qemu-reims|qemu-gate|make-source-bundle|lock-ubuntu-sources|cmake|ctest|build-appimage.sh "' <<<"$rel" || fail "build code in the release job"
# The release job executes nothing from the artifact: it compares hashes with the build job's outputs only.
grep -q 'SUMS_SHA256: ${{ needs.build.outputs.sums_sha256 }}' <<<"$rel" && grep -q '== "$SUMS_SHA256"' <<<"$rel" \
  && grep -q 'sha256sum --strict -c' <<<"$rel" || fail "release job does not check the assets against the build job's hashes"
grep -q 'sums_sha256: ${{ steps.verify.outputs.sums_sha256 }}' <<<"$build" || fail "build job does not output the SHA256SUMS hash"
! grep -qE 'verify-release|appimage-extract|unsquashfs|chmod|(^ *\(? *|[;&|] *|\$\( *|(bash|sh|source|exec|env|xargs) +|\. +)"?(\./|dl/|\$RUNNER_TEMP/extra)' <<<"$relflat" \
  || fail "the release job executes or verifies a file from the artifact"

# The bundle: --release, never partial.
grep -q 'make-source-bundle.sh .*--release' "$w" || fail "make-source-bundle without --release"
grep -q 'make-source-bundle.sh .*--libs .*--runtime\|make-source-bundle.sh .*--runtime .*--libs' "$w" || fail "make-source-bundle without --libs and --runtime"
! grep -q QUINCE_BUNDLE_PARTIAL "$w" || fail "QUINCE_BUNDLE_PARTIAL appears"
! grep -qE 'QUINCE_BUNDLE_(OFFLINE|TEST_PINS)|QUINCE_UBUNTU_LOCK|--qemu-manifest|--dry-run.*\.AppImage' "$w" || fail "a test or dev override appears"
grep -q 'lock-ubuntu-sources.sh' "$w" && grep -q 'snapshot.ubuntu.com/ubuntu/%s' "$w" || fail "the lock is not made on the runner against the snapshot"
grep -q 'cmp -s .*committed' "$w" || fail "the runner lock is not compared with the committed one"

# Order: gate before the AppImage, lock before the bundle, checksums and verify before upload and release.
g=$(line 'packaging/qemu-gate.sh --dir') a=$(line 'build-appimage.sh .*--sources "$RUNNER_TEMP/bundle"') l=$(line 'lock-ubuntu-sources.sh')
b=$(line 'make-source-bundle.sh') s=$(line 'sha256sum "Quince-') v=$(line 'verify-release.sh') u=$(line 'actions/upload-artifact@')
r=$(line 'gh release create')
for x in g a l b s v u r; do [[ -n ${!x} ]] || fail "order: no line for $x"; done
if [[ $rc == 0 ]]; then
  (( g < a && l < b && b < a && s < v && v < u && u < rj && rj < r )) || fail "order: gate $g, lock $l, bundle $b, AppImage $a, sums $s, verify $v, upload $u, release $r"
fi
grep -q 'verify-release.sh --dir dist --tag "v$VERSION" --excludelist "$TOOLS/excludelist"' "$w" || fail "verify-release does not check dist/"

# Drift: the QEMU build line and the apt snapshot block are the ones qemu-build.yml uses (WSMac A2-14).
# QEMU is downloaded, not built: the pinned run comes from the manifest and the artifact is gated.
! grep -qE "^ +run: scripts/build-qemu-reims.sh --jobs" "$w" || fail "release.yml rebuilds QEMU (L-807: it ships the pinned artifact)"
grep -qE "^ +run: scripts/build-qemu-reims.sh --sources-only" "$w" || fail "no --sources-only step for the Cargo manifests"
# R-2 (D-1): QEMU comes from the owner's non-expiring prerelease qemu-pin-<source_runs[0]>, never from a run's artifact.
# Its SHA256SUMS is checked against the manifest (qemu-gate.sh --sums) before the tar is unpacked; the tree is gated after.
grep -q "jq -r .\.source_runs\[0\]. packaging/qemu-manifest.json" "$w" && grep -qF 'echo "tag=qemu-pin-$run"' "$w" \
  && grep -qF 'gh release download "$PIN_TAG" -R "$GITHUB_REPOSITORY" -p qemu-reims.tar -p SHA256SUMS -D qemu-dl' <<<"$build" \
  || fail "the QEMU build is not fetched from the qemu-pin-<run> release of the manifest"
! grep -q 'actions/download-artifact' <<<"$build" || fail "the build job still downloads an Actions artifact"
sl=$(line 'qemu-gate.sh --sums qemu-dl/SHA256SUMS') xl=$(line 'tar --no-same-owner -xf qemu-dl/qemu-reims.tar')
[[ -n $sl && -n $xl && -n $g ]] && (( sl < xl && xl < g )) || fail "order: SHA256SUMS check ${sl:-none}, unpack ${xl:-none}, tree gate ${g:-none}"
# P8-W1 (L-805): appimagetool and runtime-x86_64 come from the owner's appimage-tools-<date> prerelease, never from an
# upstream "continuous" URL, and every tool is checked against build-appimage.sh's SHA-256 pins before chmod.
! grep -q '/continuous/' <<<"$flat" || fail "a tool is fetched from an upstream \"continuous\" URL (L-805)"
grep -qE '^ +PIN_TAG: appimage-tools-[0-9]{8}$' <<<"$build" \
  && grep -qF 'gh release download "$PIN_TAG" -R "$GITHUB_REPOSITORY" -p appimagetool-x86_64.AppImage -p runtime-x86_64 -D "$t"' <<<"$build" \
  || fail "the AppImage tools are not fetched from an appimage-tools-<date> pin release"
for k in APPIMAGETOOL RUNTIME EXCLUDELIST; do grep -qF "\$(pin ${k}_SHA256)" <<<"$flat" || fail "no SHA-256 check for $k"; done
hl=$(line '"$t/excludelist" | sha256sum --strict -c$') cl=$(line 'chmod 755 "$t/appimagetool-x86_64.AppImage"')
[[ -n $hl && -n $cl ]] && (( hl < cl )) || fail "order: tool hash check ${hl:-none}, chmod ${cl:-none}"
apt() { sed -n '/sudo rm -f \/etc\/apt\/sources.list.d\/\*/,/check-apt-snapshot.sh packages/p' "$1"; }
[[ -n $(apt "$q") && "$(apt "$w")" == "$(apt "$q")" ]] || fail "apt snapshot block differs from qemu-build.yml"
# C1: the GUI -dev packages are not in the shared block and are installed only after the ship gate (QEMU's SDL3
# detects backends from what is installed), from the snapshot; Quince is configured after them, as Release (I1).
gui=$(line 'libwebkitgtk-6.0-dev') cfg=$(line 'cmake -S . -B build/quince')
for x in libwebkitgtk-6.0-dev libadwaita-1-dev libgtk-4-dev; do
  ! grep -q -- "$x" <<<"$(apt "$w")" || fail "$x is in the shared apt block"
  [[ $(line "$x") == "$gui" ]] || fail "$x is not installed by the GUI step"
done
[[ -n $gui && -n $cfg && -n $g ]] && (( g < gui && gui < cfg )) || fail "order: gate $g, GUI packages ${gui:-none}, configure ${cfg:-none}"
grep -qE 'apt-get install --snapshot "\$UBUNTU_SNAPSHOT" .*libwebkitgtk-6.0-dev' "$w" || fail "the GUI packages are not from the snapshot"
grep -qE 'cmake -S . -B build/quince .*-DCMAKE_BUILD_TYPE=Release' "$w" || fail "Quince is not configured as Release"
# M2: rustup-init by a pinned SHA-256, never a script piped from the network.
! grep -qE 'sh\.rustup\.rs|\| *sh( |$)' "$w" || fail "rustup is piped into sh"
grep -qE '^ *echo "[0-9a-f]{64}  \$RUNNER_TEMP/rustup-init" \| sha256sum --strict -c$' "$w" || fail "rustup-init is not checked against a pinned SHA-256"
grep -qx '      RUSTUP_HOME: /home/runner/rustup' "$w" && grep -qx '      CARGO_HOME: /home/runner/cargo' "$w" || fail "RUSTUP_HOME/CARGO_HOME differ from qemu-build.yml"

# R-4: ci.yml builds no draft PR and no docs-only PR; a PR that leaves draft is built; main is always built.
c=$root/.github/workflows/ci.yml
pr=$(sed -n '/^  pull_request:/,/^  [a-z_]*:$/p' "$c" | sed '$d')
grep -qE '^    types: \[.*ready_for_review.*\]' <<<"$pr" || fail "ci.yml: a PR leaving draft is not built (types lacks ready_for_review)"
for p in "'docs/**'" "'**.md'"; do grep -qF -- "- $p" <<<"$pr" || fail "ci.yml: pull_request paths-ignore lacks $p"; done
! sed -n '/^  push:/,/^  [a-z_]*:$/p' "$c" | grep -q paths-ignore || fail "ci.yml: push to main ignores paths (the docs lints must run there)"
grep -qxF "    if: github.event_name != 'pull_request' || !github.event.pull_request.draft" "$c" || fail "ci.yml: the job runs on draft PRs"

exit $rc
