# Security review A2-7: changes since the P3-P8a review

- Worktree: `H:\Coding\WSMac-secrev`, branch `docs/security-review-a2`, from `origin/main` `c24d37e`.
- Previous reviews: `security-review-P3-P8a.md` (fixes up to `8dfe528`), which names the earlier settings-fda, dynamic-resources and ui-plan review as out of its scope.
- Scope:
  - `git diff 8dfe528 c24d37e` (45 commits): PR #6, #7 (FDA pane URL), #8 (storage-move rollback), #13 (verify-release.ps1 and its key-block allowlist), #14 (guest fixes: `wsmac` quoting, login-window restart, repair of an import), #15 (Orchard style), #16 (alpha.1 into main). All of these are merged now.
  - Open branches: `origin/fix/l802-full-sources` (`83d1173`), `origin/feature/q2-pin-check` (`6b550d1`, docs only), `origin/feature/reims-ctl-from-source` (`c469fdc`, gate and workflow changes).
  - Not in scope: the Q-CI workflow changes (not on `main` or on these branches).
- Method: read-only source review. Nothing was built, run or tested; no VM was used. Findings marked "needs T2" depend on macOS behaviour that was not checked in a VM.
- Fixes: branch `feature/a2-security-fixes` (from `origin/main` `c24d37e`, this report merged in), one commit per finding. Host only: Release build, full ctest, the packaging tests and fork hygiene. No VM was used, so M1's real-guest check is T2 pending. I3 and L4 are notes for other branches; nothing was changed for them here.

## Summary

| ID | Severity | Topic |
| --- | --- | --- |
| M1 | Medium (needs T2) | The guest proxy settings never bypass 10.0.2.2, so the WebDAV share URL (with its token) can go to the proxy |
| L1 | Low | verify-release.ps1 test overrides (`-KnownKeySha256`, `-Manifest`, `-Msys2Lock`) are silent: the run still prints "All release checks passed" |
| L2 | Low | The 11 key-block pins apply to every file, not to the two files that carry them |
| L3 | Low | verify-release.ps1 runs the downloaded `wsmac.exe`, also after earlier checks failed |
| L4 | Low | reims-ctl-from-source: verify-release.ps1 does not check `reims_bin`, and `reims_bin` comes from one runner run |
| I1 | Info | Secret-scan blind spots: UTF-16 text, encrypted PEM keys, PuTTY keys, the installer without innoextract |
| I2 | Info | The allowlist comment calls the 11 pinned PRIVATE KEY blocks "public keys" |
| I3 | Info | verify-release.ps1 checks the 9 GitHub source archives by name only, not by SHA-256 |

No High finding. No change in scope lets the guest reach a new host API.

## Medium

### M1. The guest proxy settings never bypass 10.0.2.2, so the WebDAV share URL (with its token) can go to the proxy

- **Where:**
  - `src/wsm-runtime/src/guest_setup.cpp:67-72`: `WSMAC_PROXY_BYPASS` is the user's bypass list only.
  - `src/wsm-guest/agent/wsmac-guest-setup.sh:107-109`: `networksetup -setproxybypassdomains` replaces macOS's list with it. When the list is empty, it sets `Empty`, so macOS's defaults (`*.local`, `169.254/16`) are also removed.
  - `src/wsm-runtime/include/wsm/host_proxy.hpp:122-127`: `no_proxy_list` is `localhost,127.0.0.1` plus that list. It has no `10.0.2.2`.
  - `src/wsm-runtime/include/wsm/webdav_server.hpp:46`: the share URL is `http://10.0.2.2:<port>/<token>/`.
  - `src/wsm-runtime/src/window_streamer.cpp:625`: `mount_webdav` mounts that URL.
- **Context:**
  - Before this diff, the bypass command did not run, because `IFS=,` also split `$sudo`. Commit `9fbe9cc` fixes that, so the replacement now takes effect.
  - Commit `b6a86a7` adds `--noproxy '*'` to the interop shim. Before it, a `wsmac` session's `http_proxy` sent the shim's request, with its `Authorization: Bearer` interop token, to the proxy. That fix is right, but it covers only that one curl call.
- **Scenario:** `[proxy] mode = auto` on a corporate PC with a WinINet proxy `proxy.corp:8080`. Guest setup sets that proxy as the guest's system HTTP proxy, with no bypass for 10.0.2.2. macOS's WebDAV client then mounts `~/Windows` through the system proxy. If it honours the system proxy (likely, not verified here), it sends `GET http://10.0.2.2:<port>/<webdav token>/...` to `proxy.corp`. That has two effects:
  1. The mount fails.
  2. The share token is written to the proxy's logs.

  The same applies to any guest program that reaches the host at 10.0.2.2 through the system proxy or `http_proxy`.
- **Impact:** the WebDAV share token goes to a third-party proxy. The proxy cannot reach the share itself, because 10.0.2.2 is QEMU's slirp address. A token leak is still a credential disclosure, and it also breaks sharing.
- **Fix:**
  - Always prepend `10.0.2.2` to the guest bypass list in `guest_setup_stdin` and to `no_proxy_list`, and keep macOS's defaults (`*.local`, `169.254/16`) instead of `Empty`.
  - Add a unit test (`wsmac_host_proxy_tests`, `wsmac-guest-setup-tests.sh`).
  - T2: start the guest with a manual proxy set to a closed port, and confirm that `~/Windows` still mounts.
- **Fixed in:** `928d718` (T1 done, **T2 pending**: the VM lanes were busy), then `e094b9f` after T2 found an ordering gap.
  - **T2 (2026-12-10, `sonoma-t`, alpha.2 build, listener logging method and host:port only):** the first run with `928d718` failed: 4990 `PROPFIND` requests to `10.0.2.2:17522` reached the proxy in 30 s, and the share never mounted. Cause: `wsmac-guest-setup.sh` turned the web proxy on before it set the bypass list, and share requests made in between (setup's own `/Volumes` work on a live mount) went to the proxy. Shown over direct ssh: proxy on, traffic, then bypass sent 4980 requests to the proxy and killed the mount; bypass first, then proxy, with the same traffic sent 0 (twice). macOS's WebDAV client does honour the bypass list. Fix `e094b9f`: the bypass list is set before any proxy goes on (test: `wsmac-guest-setup-tests.sh` checks the call order; red first).
  - **Rerun with the fix (all steps):** the guest lists `10.0.2.2`, `*.local`, `169.254/16` and web proxy `10.0.2.2:3999`; `~/Windows` mounts and files cross both ways; the listener logged **0** requests for `10.0.2.2` (only Apple `CONNECT`s); in a `wsmac` session `no_proxy=localhost,127.0.0.1,10.0.2.2`; `code .` works. With `mode = off` and a restart: proxies off, bypass `*.local`, `169.254/16`, marker gone. The guest's own proxy settings were then put back exactly as before the test. Evidence `H:\Coding\alpha-t2\a2gates\m1-*`. **M1 closed.**
  - `guest_setup_stdin` sends `WSMAC_PROXY_BYPASS='10.0.2.2,<user list>'` whenever a proxy is set.
  - `no_proxy_list` is `localhost,127.0.0.1,10.0.2.2` plus the user list.
  - `wsmac-guest-setup.sh` appends macOS's defaults (`*.local`, `169.254/16`) to the list it sets, and sets those defaults (not `Empty`) when it turns off a proxy it set.
  - Tests: `wsmac_host_proxy_tests` (no_proxy), `wsmac_guest_setup_tests` (the stdin variable) and `wsmac-guest-setup-tests.sh` (the exact `networksetup -setproxybypassdomains` arguments, on and off).
  - **T2 steps** (one guest, host-side capture only; never print the token):
    1. On the host, start a listener on a free port, for example a PowerShell `TcpListener` on `127.0.0.1:3999`. For each connection it writes only the method and the `host:port` of the request line to a file, never the path (the path would hold the share token), and then closes the connection. A closed port also works, but the listener shows whether anything reached it.
    2. In `.wsmacconfig` (or Settings > Network > Manual) set `[proxy] mode = manual`, `server = 127.0.0.1:3999`, `bypass =` (empty). Start the guest; guest setup runs at start.
    3. In the guest, `networksetup -getproxybypassdomains <service>` for each enabled service lists `10.0.2.2`, `*.local` and `169.254/16`. `networksetup -getwebproxy <service>` shows `10.0.2.2` port `3999`.
    4. Share mounts: `ls ~/Windows` lists the shared folders, and a file written there from the guest appears on the host, and the reverse.
    5. Token not sent to the proxy: after the mount and the file copies, the listener's log has no line for `10.0.2.2` (`(Select-String -SimpleMatch '10.0.2.2' <log>).Count` is 0). A line there means a share request, with its token, went to the proxy.
    6. In a `wsmac` session, `echo "$no_proxy"` starts with `localhost,127.0.0.1,10.0.2.2`, and `wsmac code .` (interop) still works.
    7. Set `[proxy] mode = off` and restart: the guest's bypass list is `*.local` and `169.254/16` again, and the web proxy is off.

## Low

### L1. verify-release.ps1 test overrides are silent

- **Where:** `packaging/verify-release.ps1:12-18`, `:23`, `:169`; on `fix/l802-full-sources` also `-Msys2Lock`.
  - `-KnownKeySha256` adds key-block pins to the 11 pinned ones.
  - `-Manifest` replaces `qemu-manifest.json`, which drives the QEMU gate, the per-file QEMU pins and the patch list.
  - `-Msys2Lock` replaces the MSYS2 source pins.
  - None of these is printed. The run ends with "All release checks passed" and exit code 0 (`:226-228`).
- **Scenario:** a wrapper script, the planned local release script (A2-14) or an agent passes `-KnownKeySha256 <hash of a leaked key block>` or `-Manifest <a test manifest>` to make a failing check pass. The evidence recorded for the checklist ("all checks pass") reads the same as a real verification.
- **Assessment:** this is not a bypass of an enforced control. Anyone who can pass a parameter can also edit the script. The risk is evidence that looks valid but is not. Only `packaging/tests/verify-release-tests.ps1:81-83` uses the overrides.
- **Fix:** keep the overrides for the tests, but make them visible and keep the run from passing:
  - When any override is given, print `TEST OVERRIDE: <name>=<value>` first.
  - End such a run with `TEST MODE: not a release verification` and exit 2 instead of 0. The tests then expect 2 for a "pass".
- **Fixed in:** `3ca1aa1`, the preferred fix (parameters removed).
  - `verify-release.ps1` has only `-Dir` and `-Tag`. It always reads `qemu-manifest.json` and the new `packaging/release-key-pins.psd1` next to it, so a run that passes is always a real verification, and a run with `-Manifest` or `-KnownKeySha256` stops with a parameter error.
  - `verify-release-tests.ps1` copies `verify-release.ps1`, `stage-utils.ps1`, `qemu-gate.ps1`, `make-source-bundle.ps1`, `patches\` and `CMakeLists.txt` into a temp repository, writes its own `qemu-manifest.json` and `release-key-pins.psd1` there, and runs that copy. New tests: both old parameters are refused; the real pins file parses and holds the 11 pins.
  - `-Msys2Lock` is not on `main`. **When `fix/l802-full-sources` merges**, drop its `-Msys2Lock` the same way: the tests copy their `msys2-sources.lock` into the temp `packaging\` folder.

### L2. The 11 key-block pins apply to every file

- **Where:** `packaging/verify-release.ps1:153-169`, `:183-188`. `$knownKeys` is one list for the whole package. The comments say the blocks are in `cache\cargo\bin\reims-ctl.exe` (3) and `runtime\reims-ctl\qemu\current\bin\libgnutls-30.dll` (8), as L-811 also records.
- **Scenario:** a build-machine file that should not ship, such as a copied test fixture, holds one of the gnutls self-test keys. The check passes, because the pin is not bound to a file. A pinned block cannot hide a different key: a different key has a different SHA-256. So the exposure is limited to these 11 published keys showing up in a new place.
- **Fix:** pin per file, for example `@{ 'cache\cargo\bin\reims-ctl.exe' = @(<3 hashes>); 'runtime\reims-ctl\qemu\current\bin\libgnutls-30.dll' = @(<8 hashes>) }`, using the path relative to the unpacked package. A block counts as pinned only in its own file. Add a test with a pinned block in the wrong file.
- **Fixed in:** `668fd13`. `release-key-pins.psd1` maps `cache\cargo\bin\reims-ctl.exe` to its 3 pins and `runtime\reims-ctl\qemu\current\bin\libgnutls-30.dll` to its 8. A path is relative to the zip's `WSMac-<version>-win64` folder or to the installer's `app` folder (innoextract output). A pinned block in any other file, including the source bundle, fails. Tests: "pinned key block in another file fails", "pinned key block passes at its package path".

### L3. verify-release.ps1 runs the downloaded `wsmac.exe`, also after earlier checks failed

- **Where:** `packaging/verify-release.ps1:193-213`. The `version` step starts `bin\wsmac.exe --version` from the downloaded zip, as the owner, with only `WSMAC_ROOT` redirected. `Step` continues after a FAIL (`:29-36`), so the binary runs even when `checksums` or `package` failed.
- **Scenario:** a draft whose assets were replaced, through a compromised GitHub token or a mistaken upload. The script exists to detect that, but it runs the replaced `wsmac.exe` on the owner's PC before the owner reads the FAIL lines. `SHA256SUMS` sits next to the assets, so it does not stop a full replacement (L-115).
- **Fix:** read the version without running the file: `(Get-Item $wsmac).VersionInfo.ProductVersion`, if the build sets it, or the version string from the bytes. If it must run, run it only when every earlier step passed and the zip's SHA-256 equals the local build's (`dist\`).
- **Fixed in:** `3d13d74`. The build did not set a version resource on `wsmac.exe`, so `src/wsmac-cli/wsmac-version.rc.in` adds one (ProductVersion and FileVersion = `PROJECT_VERSION`, compiled with rc.exe as `wsm.rc` is). The `version` step compares `(Get-Item).VersionInfo.ProductVersion` with the tag and never starts the file; a missing ProductVersion fails. Tests: ctest `wsmac_cli_product_version` checks the built exe; `verify-release-tests.ps1` checks a mismatch, a missing ProductVersion, and that the fake `wsmac.exe` (which writes a marker file when run) is never run.

### L4. reims-ctl-from-source: verify-release.ps1 does not check `reims_bin`, and `reims_bin` comes from one runner run

- **Where:**
  - `origin/feature/reims-ctl-from-source`, `packaging/qemu-manifest.json` (`reims_bin`, `reims_bin_source_runs: ["48396306427"]`), and `packaging/qemu-gate.ps1 -ReimsBin`. The gate is called from `build-release.ps1` only.
  - The branch's merge base with `main` is `e74bdc15`, which is older than #13, so `packaging/verify-release.ps1` does not exist on the branch. On `main`, its `package` step checks only the QEMU folder (`:73-95`), never `cache\cargo\bin\reims-ctl.exe` or `reims-util.exe`.
  - The manifest comment says that the second runner build, to confirm the binaries reproduce, "is still to run". Pin policy step 2 requires two bit-identical runs.
- **Scenario:** after the merge, a draft whose `reims-ctl.exe` is not the pinned runner build passes `verify-release.ps1`. Example: a local stage that still holds WSM 0.2.6's copy, packed by a script path that skips the gate. reims-ctl starts QEMU with the user's rights on every start.
- **Fix:**
  - When merging, add a `reims_bin` check to the `package` step of `verify-release.ps1`, the same as `Assert-Pinned` on `cache\cargo\bin` (exactly these two files, each SHA-256).
  - Do not ship or merge the pin until a second `qemu-build.yml` run gives the same two hashes.
  - Confirm that the 3 reims-ctl LocalPolicy key-block pins (L2) still match in the runner-built `reims-ctl.exe`.
- **Fixed in:** not fixed here: no code now. **Merge checklist for `feature/reims-ctl-from-source`:**
  1. Merge `main` (with `verify-release.ps1` and this branch's fixes) into it first.
  2. Add a `reims_bin` check to the `package` step of `verify-release.ps1`: `cache\cargo\bin` holds exactly `reims-ctl.exe` and `reims-util.exe`, each matching its `reims_bin` SHA-256 in `qemu-manifest.json`, like `qemu-gate.ps1 Assert-Pinned`. Add a test with a changed `reims-ctl.exe` and one with an extra file.
  3. Get a second `qemu-build.yml` run that gives the same two hashes, and add its run id to `reims_bin_source_runs`. Do not ship or merge the pin before that.
  4. Re-check the 3 LocalPolicy key-block pins in `release-key-pins.psd1` (bound to `cache\cargo\bin\reims-ctl.exe` since L2) against the runner-built `reims-ctl.exe`. If a block differs, the owner decides on new pins as for L-811.

## Info

### I1. Secret-scan blind spots

- **Where:** `packaging/verify-release.ps1:139-189`.
- **What the scan misses:**
  - The content scan reads bytes as Latin-1, so a token or key stored as UTF-16 (common in Windows resources and `.reg` exports) does not match.
  - `$keyHead` needs 40 base64 characters right after `BEGIN ... PRIVATE KEY-----`. A legacy encrypted PEM key (`Proc-Type: 4,ENCRYPTED` / `DEK-Info:` lines first) does not match, and neither does a PuTTY `.ppk` key.
  - The installer is scanned only when innoextract is on PATH (already recorded in the checklist).
- **Fix (optional):**
  - Also scan with a UTF-16LE decode.
  - Let `$keyHead` allow the RFC 1421 header lines.
  - Add `PuTTY-User-Key-File-` and `*.ppk` patterns.
  - Make innoextract a requirement for a release run (`SKIP` becomes `FAIL` unless `-AllowNoInstallerScan`, which is printed).
- **Fixed in:** `e1e2ed6`.
  - Contents are scanned as Latin-1 and as UTF-16LE at both byte alignments.
  - `$keyHead` allows RFC 1421 header lines (`Proc-Type: 4,ENCRYPTED`, `DEK-Info:`). `ENCRYPTED PRIVATE KEY` already matched; it now has a test.
  - `PuTTY-User-Key-File-<n>: ` in contents and `*.ppk` by name fail.
  - Tests: UTF-16LE token (also at an odd offset), UTF-16LE key block, pinned UTF-16LE key block passes, `ENCRYPTED PRIVATE KEY`, `Proc-Type: 4,ENCRYPTED`, PuTTY key, `.ppk` file. All but the `ENCRYPTED PRIVATE KEY` test failed against the previous script.
  - Not changed: without innoextract on PATH the installer is still not scanned (SKIP, as the checklist says). A new `-AllowNoInstallerScan` parameter would bring back an override that L1 removed; making innoextract required is left to the owner (innoextract cannot read Inno 6.7 setups, L-811).

### I2. The allowlist comment calls the pinned PRIVATE KEY blocks "public keys"

- **Where:** `packaging/verify-release.ps1:150` ("Public keys that upstream binaries embed on purpose") and L-811 ("public upstream keys"). The regex matches only `BEGIN ... PRIVATE KEY` blocks. The pinned blocks are private keys that their projects publish: the reims-vgpu LocalPolicy chain keys and the gnutls self-test keys.
- **Why it matters:** anyone can sign with these keys. Nothing in WSMac should treat a LocalPolicy signature by them as proof of origin. The wording makes that easy to overlook.
- **Fix:** say "published private keys (not secret)" in the comment and in L-811.
- **Fixed in:** `9961def`: `release-key-pins.psd1` (where the comment now lives), L-811, the alpha checklist and the test name now say published private keys, and L-811 says a signature by one of them is no proof of origin.

### I3. verify-release.ps1 checks the 9 GitHub source archives by name only

- **Where:** `fix/l802-full-sources`, `packaging/verify-release.ps1` GPL step. The MSYS2 source packages are hash-checked against `msys2-sources.lock`. The 9 `archives\*.tar.gz` are checked only for a name that ends in their revision. Their SHA-256 values are in `make-source-bundle.ps1`, and the secret scan skips them.
- **Impact:** a wrong or truncated archive in a draft passes. This is a GPL-compliance risk only: nothing runs these archives.
- **Fix:** parse `Sha256 = '...'` next to each `Rev` in `make-source-bundle.ps1` (as `$revs` is parsed now) and compare.
- **Fixed in:** not fixed here; left to the owner of `fix/l802-full-sources` (that branch was not edited). **When it merges:** add the per-archive SHA-256 check to the GPL step and a test with a changed archive. The merge also meets L1 (drop `-Msys2Lock`; the tests copy their own lock file) and L2/I1 (the secret scan changed shape: keep the `archives\*.tar.gz` skip and the per-file key pins).

## Checked, no finding

- **`wsmac` argument quoting (L-323, `src/wsmac-cli/src/cli_args.cpp:21-51`, `main.cpp:113-116`, `remote_command.cpp:92-97`):**
  - `quoted_words` follows the UCRT split. argv[0] toggles on quotes with no escapes. Later words: 2n backslashes plus a quote give a toggle, 2n+1 give a literal quote, and `""` inside quotes is a literal quote.
  - The flags are used only when the word count equals `__argc`, and they are taken from the end, where `o.args` is argv's tail (`cli_args.cpp:194`, `:200`).
  - A word flagged as quoted is wrapped with `guest_shell_quote` (single quotes, NUL refused), and the whole line is quoted again for `-c`. The change only adds quoting, so a disagreement with the CRT can at worst fall back to the earlier WSL-style unquoted join. That join is interpreted by the guest shell by design.
  - A literal `\"` counts as quoted, which is also safe (more literal).
  - `--exec` is unchanged.
- **kcpassword decode and repair (L-320, `runtime_password.hpp:13-34`, `provisioner.cpp:1333-1348`, `wsm-offline-setup.sh:48-55`, `:154-158`):**
  - The guest output is read over the pinned-host-key SSH with `sudo -n /usr/bin/od` and capped at 512 bytes.
  - Parsing is strict: only 2-digit hex words, a length that is a multiple of 12, 1-128 printable characters.
  - Neither the password nor the `od` text is logged; the log lines are fixed strings.
  - It is stored with `write_secret_file` (DPAPI).
  - The Manager gets it JSON-escaped (`wsm_manager_launcher.cpp:66-71`) and shows it in an input's `.value`.
  - Password scripts pass it base64-encoded (`runtime_password.cpp:115-118`, `:166-187`).
  - A hostile imported disk can choose this password. It could already run anything in its own guest, and the value cannot inject on the host.
  - `password-new` is a marker with no secret.
- **Guest reach:**
  - `wsmd_routes.cpp` has 93 routes at `8dfe528` and at `c24d37e`; no route was added and no flag changed.
  - The only new data that flows from guest to host is the `od` text above.
  - `set_active_instance` in `wait_for_guest` (`cli_control.cpp:369-372`) takes the name from wsmacd's token-authenticated status, and `vm_paths.cpp:103-106` re-checks it with `valid_instance_name`.
- **Orchard style route (`wsmd_routes.cpp:1321-1369`):** `style` must be a string equal to `fluent` or `orchard`. The read-back of the theme file is not checked, but the Manager clamps it (`app.js` `root.dataset.style = ... === "orchard" ? ...`). The new CSS uses only `data:` URIs, and no new `innerHTML` takes data.
- **Import changes (`instance_archive.cpp`):**
  - `OVMF_CODE.fd` is a sixth exact-name member, covered by the name, type (M1) and reparse-point checks. It is guest firmware on a raw pflash, so it has no backing-file risk.
  - The MAC is always new and the SSH port is the caller's free port.
  - The macOS slug is kept only when `macos_profile` knows it.
- **Storage-move rollback (`storage_move.cpp:239-269`):** it deletes the same journal paths as before and adds error checks. Keeping the journal and retrying adds no new path. Deleting by path in a destination that another local user could write to (a junction swapped into `to`) was possible before this change and is not made worse by it.
- **`.wsmacconfig` open (`wsmd_routes.cpp:1227-1240`):** `AssocQueryStringW` only decides between the registered handler, as before, and `%SystemRoot%\notepad.exe` by full path.
- **Logs (`window_streamer.cpp:52-62`, `:556-570`):** the guest-setup messages carry an exit code or a fixed `invalid_argument` text (`guest_setup.cpp:30-62`), never the interop token or proxy values.
- **FDA pane (#7, `file_access.hpp`):** this is the URL and instructions only. WSMac still never writes TCC. Giving `sshd-keygen-wrapper` Full Disk Access has the same effect as the "remote users" switch, and the UI already warns about it.
- **L-802 downloads (`make-source-bundle.ps1`, `stage-utils.ps1 Get-Msys2SourcePins`):**
  - Every archive is checked against its SHA-256 before it is used, and a mismatch throws. A bad file stays in the cache, and every later run fails until someone deletes it.
  - Nothing downloaded is run or unpacked; it is only copied into the bundle.
  - Lock names match `^mingw-w64-[A-Za-z0-9+._-]+\.src\.tar\.zst$` and are URL-escaped, so they cannot traverse paths.
- **reims-ctl gate (`qemu-gate.ps1 Assert-Pinned`):** fails closed: exact file set, a 64-hex pin required, case-insensitive keys. `release.yml` still checks the WSM 0.2.6 installer's SHA-256 before it runs it (on a throwaway runner, for the GPU files only).
- **Q-2 report:** docs only. It contains no tokens or secrets, and its text says nothing downloaded was run.
