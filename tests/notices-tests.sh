#!/usr/bin/env bash
# P8 N1: NOTICE, THIRD_PARTY_NOTICES.md and docs/LEGAL.md say what Quince ships; copy-notices.sh stages the licences.
set -u
root=${1:-.}
rc=0
fail() { echo "FAIL $*"; rc=1; }
tp=$root/THIRD_PARTY_NOTICES.md
for n in Quince WSMac WSM; do grep -q "$n" "$root/NOTICE" || fail "NOTICE does not name $n"; done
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

# copy-notices.sh on a fake stage, lock, doc tree and cargo metadata.
t=${TMPDIR:?}/notices.$$; rm -rf "$t"; mkdir -p "$t/doc/libfoo1" "$t/doc/libbar2" "$t/stage"
echo "foo licence" >"$t/doc/libfoo1/copyright"; echo "bar licence" >"$t/doc/libbar2/copyright"
cat >"$t/lock" <<'L'
libfoo.so.1 libfoo1 foo 1.2-3 https://example.invalid/foo.dsc aaaa
libbar.so.2 libbar2 bar 4.5-6 https://example.invalid/bar.dsc bbbb
L
echo '{"packages":[{"name":"zeta","version":"1.0.0","license":"MIT"},{"name":"alpha","version":"0.1.0","license":null}]}' >"$t/meta.json"
run() { QUINCE_UBUNTU_LOCK=$t/lock QUINCE_DOC_DIR=$t/doc QUINCE_CARGO_METADATA_JSON=$t/meta.json bash "$root/packaging/copy-notices.sh" "$t/stage" 9.9.9; }
run >"$t/out" 2>&1 || { fail "copy-notices failed: $(cat "$t/out")"; }
d=$t/stage/usr/share/quince/licenses
for f in LICENSE NOTICE THIRD_PARTY_NOTICES.md LICENSES/GPL-2.0-or-later.txt LICENSES/third-party/QEMU-COPYING.txt ubuntu/libfoo1/copyright ubuntu/libbar2/copyright GPL-SOURCES.txt rust-crates.txt ubuntu-libraries.md; do
  [[ -s $d/$f ]] || fail "staged $f missing"
done
[[ $(cat "$d/rust-crates.txt" 2>/dev/null) == $'alpha 0.1.0 UNKNOWN\nzeta 1.0.0 MIT' ]] || fail "rust-crates.txt content"
grep -q 'Quince-9.9.9-gpl-sources.tar.xz' "$d/GPL-SOURCES.txt" 2>/dev/null || fail "GPL-SOURCES.txt asset name"
grep -q 'releases/download/v9.9.9/' "$d/GPL-SOURCES.txt" 2>/dev/null || fail "GPL-SOURCES.txt url"
grep -q 'libfoo.so.1.*libfoo1.*1.2-3' "$d/ubuntu-libraries.md" 2>/dev/null || fail "ubuntu-libraries.md row"
rm "$t/doc/libbar2/copyright"; rm -rf "$t/stage"
if run >"$t/out" 2>&1; then fail "missing copyright did not fail"; else grep -q 'libbar2' "$t/out" || fail "failure does not name libbar2"; fi
rm -rf "$t"
exit $rc
