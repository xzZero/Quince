#!/usr/bin/env bash
# P8 N1: NOTICE, THIRD_PARTY_NOTICES.md and docs/LEGAL.md say what Quince ships; copy-notices.sh stages the licences.
set -u
root=${1:-.}
rc=0
fail() { echo "FAIL $*"; rc=1; }
tp=$root/THIRD_PARTY_NOTICES.md
for n in Quince WSMac WSM; do grep -qw "$n" "$root/NOTICE" || fail "NOTICE does not name $n"; done
! grep -qi 'webview2' "$root/NOTICE" "$tp" || fail "WebView2 still named"
! grep -q 'WSM 0\.2\.6' "$tp" || fail "WSM 0.2.6 claim in THIRD_PARTY_NOTICES.md"
for r in SDL3 'Rust crates' 'Ubuntu libraries' type2-runtime WebKitGTK libadwaita; do
  grep -q "^| .*$r" "$tp" || fail "no row for $r"
done
! grep -qi 'wl-clipboard' "$tp" || fail "wl-clipboard row"
qrow=$(grep '^| QEMU' "$tp")
for p in $(grep -o '[a-z0-9-]*\.patch' "$root/packaging/patches/QEMU-SOURCES.txt" | sort -u); do
  grep -q -- "$p" <<<"$qrow" || fail "QEMU row lacks $p"
done
grep -q 'gpl-sources.tar.xz' "$root/docs/LEGAL.md" || fail "LEGAL.md lacks gpl-sources.tar.xz"
! grep -qi 'not done yet' "$root/docs/LEGAL.md" || fail "LEGAL.md says not done yet"
grep -q 'libfuse' "$root/docs/LEGAL.md" || fail "LEGAL.md lacks the runtime/libfuse source offer"

# copy-notices.sh on a fake stage, lock, doc tree and cargo metadata.
t=${TMPDIR:-$HOME/Working_2/.quince-dev/tmp}/notices.$$; rm -rf "$t"; mkdir -p "$t/doc/libfoo1" "$t/doc/libbar2" "$t/common" "$t/stage"
echo "foo licence" >"$t/doc/libfoo1/copyright"
printf 'bar licence\nSee /usr/share/common-licenses/LGPL-2.1 and common-licenses/GPL-2.\n' >"$t/doc/libbar2/copyright"
echo "lgpl text" >"$t/common/LGPL-2.1"; echo "gpl text" >"$t/common/GPL-2"
# the last lock line has no trailing newline
printf 'libfoo.so.1 libfoo1 foo 1.2-3 https://example.invalid/foo.dsc aaaa\nlibbar.so.2 libbar2 bar 4.5-6 https://example.invalid/bar.dsc bbbb' >"$t/lock"
echo '{"packages":[{"name":"zeta","version":"1.0.0","license":"MIT"},{"name":"alpha","version":"0.1.0","license":null}]}' >"$t/meta.json"
echo '{"packages":[{"name":"util","version":"2.0.0","license":"GPL-2.0"},{"name":"zeta","version":"1.0.0","license":"MIT"}]}' >"$t/meta2.json"
run() { QUINCE_NO_FIRMWARE=${NOFW-1} QUINCE_UBUNTU_LOCK=${LOCK:-$t/lock} QUINCE_DOC_DIR=$t/doc QUINCE_COMMON_LICENSES=$t/common \
  QUINCE_CARGO_METADATA_JSON="$t/meta.json $t/meta2.json" bash "$root/packaging/copy-notices.sh" "$t/stage" 9.9.9; }
run >"$t/out" 2>&1 || { fail "copy-notices failed: $(cat "$t/out")"; }
d=$t/stage/usr/share/quince/licenses
for f in LICENSE NOTICE THIRD_PARTY_NOTICES.md LICENSES/GPL-2.0-or-later.txt LICENSES/third-party/QEMU-COPYING.txt LICENSES/third-party/type2-runtime-LICENSE.txt \
  LICENSES/third-party/LGPL-2.1.txt ubuntu/libfoo1/copyright ubuntu/libbar2/copyright common-licenses/LGPL-2.1 common-licenses/GPL-2 GPL-SOURCES.txt rust-crates.txt ubuntu-libraries.md; do
  [[ -s $d/$f ]] || fail "staged $f missing"
done
[[ $(cat "$d/rust-crates.txt" 2>/dev/null) == $'alpha 0.1.0 UNKNOWN\nutil 2.0.0 GPL-2.0\nzeta 1.0.0 MIT' ]] || fail "rust-crates.txt content (two manifests merged)"
grep -q 'UNKNOWN' "$t/out" || fail "no UNKNOWN warning"
grep -q 'Quince-9.9.9-gpl-sources.tar.xz' "$d/GPL-SOURCES.txt" 2>/dev/null || fail "GPL-SOURCES.txt asset name"
grep -q 'releases/download/v9.9.9/' "$d/GPL-SOURCES.txt" 2>/dev/null || fail "GPL-SOURCES.txt url"
grep -q 'libfuse' "$d/GPL-SOURCES.txt" 2>/dev/null || fail "GPL-SOURCES.txt lacks the runtime and libfuse"
grep -q 'libbar.so.2.*libbar2.*4.5-6' "$d/ubuntu-libraries.md" 2>/dev/null || fail "last lock line without newline dropped"
# failure paths
expect_fail() { # name, needle, then the env/command via run
  rm -rf "$t/stage"; if run >"$t/out" 2>&1; then fail "$1: did not fail"; else grep -q -- "$2" "$t/out" || fail "$1: message lacks '$2'"; fi; }
: >"$t/empty"; LOCK=$t/empty expect_fail "empty lock" "no libraries"
printf '# only a comment' >"$t/comment"; LOCK=$t/comment expect_fail "comment-only lock" "no libraries"
printf 'libx.so.1 ../evil x 1 u s\n' >"$t/bad"; LOCK=$t/bad expect_fail "bad package name" "bad package name"
mv "$t/common/GPL-2" "$t/common/gone"; expect_fail "missing common licence" "GPL-2"; mv "$t/common/gone" "$t/common/GPL-2"
NOFW= expect_fail "no firmware notices" "edk2-licenses.txt"
mkdir -p "$t/stage/opt/qemu/share"; echo fw >"$t/stage/opt/qemu/share/edk2-licenses.txt"
NOFW= run >"$t/out" 2>&1 || fail "firmware run failed: $(cat "$t/out")"; [[ -s $d/firmware/edk2-licenses.txt ]] || fail "firmware notices not copied"
rm "$t/doc/libbar2/copyright"; expect_fail "missing copyright" "libbar2"
rm -rf "$t"
exit $rc
