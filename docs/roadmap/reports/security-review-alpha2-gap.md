# Security review: alpha.2 changes that no earlier review covers

- Worktree: `H:\Coding\WSMac-seca2`, branch `docs/security-review-alpha2-gap`, from `origin/release/0.1.0-alpha.2` `b2ae3e7`.
- Earlier reviews:
  - `security-review-A2.md`: up to `c24d37e`, plus the L-802 branch.
  - `security-review-beta1-delta.md` (branch `docs/security-review-beta1-delta`, `3759e1d`): `86cacaa..3bfb8fc` on the beta.1 line. That range holds every alpha.2 commit up to `d5bde2e` (the merge base of alpha.2 and `3bfb8fc`).
- Scope: `c24d37e..6c96ff9` (the alpha.2 release candidate build commit), less what the two reports cover, plus:
  - the items the delta report only glanced at (Manager JS, `.github/`, `1d73408`), read again here in full;
  - `c1f9211` (`tests/t2/installer-t2.ps1`), which is after `6c96ff9` on the release branch (merged in `b2ae3e7`), at the caller's request.
- How the set was found: `git log --no-merges c24d37e..b2ae3e7 ^3bfb8fc` gives 9 commits. The 4 merges (`2c4da87`, `ef3a162`, `6c96ff9`, `b2ae3e7`) have no combined diff (`git show --cc`), so no conflict resolution added code. Every other commit in `c24d37e..6c96ff9` is in `86cacaa..3bfb8fc`. `86cacaa` is not an ancestor of alpha.2, so the beta.1-only features (git credential, snapshot, keychain) are not in alpha.2; their findings do not apply to it.
- Line numbers are at `b2ae3e7`. For `src/` they are the same at `6c96ff9`.
- Method: read-only source review of the code, not only the diff. Nothing was built, run or tested; no VM was used. macOS behaviour that was not checked in a VM is marked "needs T2".

## Summary

| ID | Severity | Topic |
| --- | --- | --- |
| G1 | Info (needs T2) | With a PAC proxy, the guest's share traffic to 10.0.2.2 depends on the PAC script; the M1 fix and its T2 cover manual proxies only |
| G2 | Info | Guest setup turns a proxy on even when setting the bypass list failed for that service |
| G3 | Info | CI's concurrency group is the PR branch name, so two PRs with the same branch name cancel each other's runs |
| G4 | Info | `installer-t2.ps1` sends the API token to whatever listens on 127.0.0.1:17521, without checking that it is the installed wsmacd |
| G5 | Info | `installer-t2.ps1` Update step: an error after the paused `wsmac.exe` is started leaves that process suspended |

No High, Medium or Low finding. **Nothing here blocks the alpha.2 release.** G1 is a T2 check worth running; the rest are hardening notes.

## Info

### G1. PAC proxies and the share token (needs T2)

- **Where:**
  - `src/wsm-guest/agent/wsmac-guest-setup.sh:104-113`: the bypass list (10.0.2.2 first) is set, then the web, secure web and automatic (PAC) proxy.
  - `src/wsm-runtime/src/guest_setup.cpp:74`: `WSMAC_PROXY_PAC` is the host's PAC URL.
- **Context:** `e094b9f` fixes the order (bypass list before any proxy goes on). The A2-7 M1 T2 used a manual proxy only (`security-review-A2.md`, M1 "T2 steps").
- **Scenario:** `[proxy] mode = auto` on a host whose WinINet setting is a PAC URL. The guest gets the same PAC URL. If macOS's CFNetwork does not apply the bypass list to PAC results (not verified here), a PAC script that returns `PROXY proxy.corp:8080` for every host sends the WebDAV client's `PROPFIND http://10.0.2.2:<port>/<token>/...` to the proxy. That is the M1 token leak again. Many PAC scripts return `DIRECT` for 10.0.0.0/8, so the trigger depends on the network.
- **Fix:** run the M1 T2 once with a PAC file served on the host that returns `PROXY 127.0.0.1:3999` for every URL. Check that the listener logs 0 requests for `10.0.2.2`. If it logs any, mount the share by a name or address that the PAC cannot route, or say in `limitation.md` that PAC mode can leak the share token.

### G2. A failed bypass command does not stop the proxy

- **Where:** `src/wsm-guest/agent/wsmac-guest-setup.sh:104-107`. The subshell that runs `networksetup -setproxybypassdomains` has no `|| continue`. The loop goes on to `-setwebproxy` and `-setsecurewebproxy` for the same service. The only signal is the loop-wide warning at `:114`, which reflects the last command only.
- **Scenario:** `-setproxybypassdomains` fails for one service and the next `networksetup` call succeeds. The service then has a proxy without 10.0.2.2 in its bypass list: the M1 leak. Both calls use the same `sudo -n` and service name, so this needs a failure specific to the bypass call. It is unlikely, and whether `networksetup` returns non-zero on such a failure is not verified here.
- **Fix:** `( ... ) || { echo "wsmac-guest-setup: warning: bypass list not set for $svc; proxy left off" >&2; continue; }`. Add a case to `tests/wsmac-guest-setup-tests.sh` where the fake `networksetup` fails the bypass call and the test expects no `-setwebproxy` for that service.

### G3. CI runs of two PRs with the same branch name cancel each other

- **Where:** `.github/workflows/ci.yml:17`, `group: wsmac-ci-${{ github.head_ref || github.ref }}` with `cancel-in-progress: true`.
- **Scenario:** a PR from a fork branch `fix-1` and a PR from the repository's own branch `fix-1` share one group. Each push to one cancels the other's run. `head_ref` is the branch name without the owner. The repository is private, so only collaborators can open such PRs. No branch protection requires the check (`ci.yml:3-5`). The impact is a missing CI result, not a security bypass.
- **Fix:** `group: wsmac-ci-${{ github.event.pull_request.number || github.ref }}`.
- Checked, no other issue: `ci.yml` stays on `pull_request` (not `pull_request_target`). It has `permissions: contents: read` and `persist-credentials: false`, and it uses no secret. `head_ref` is used only in the concurrency key, never in a `run:` step, so no script injection. `qemu-build.yml` is `workflow_dispatch` only, `contents: read`, no secret. `release.yml` is unchanged in the range. `dependabot.yml` keeps the github-actions ecosystem; action SHA pins are unchanged. `ISSUE_TEMPLATE/config.yml` only drops WSM's Discord link.

### G4. installer-t2.ps1 trusts the port, not the process

- **Where:** `tests/t2/installer-t2.ps1:100-108` (`Api`). The script decrypts the API token (CurrentUser DPAPI) and sends it as `Authorization: Bearer` to `http://127.0.0.1:17521`. `FirstRun` checks that the installed `wsmacd.exe` runs and that something listens on 17521 (`:190`). It does not check that the listener is that process. `Before` checks the port is free only at the start of the run (`:164`).
- **Scenario:** between the steps, another program binds 127.0.0.1:17521: an older dist wsmacd, or a process of another local user. The `Storage` step (`:248-253`) then sends the installed wsmacd's token to it. The script is manual, for the owner's PC, and the token is for a test install that the run uninstalls. That is why this is Info.
- **Fix:** before the first `Api` call, `Get-NetTCPConnection -LocalPort 17521 -State Listen` and check that its `OwningProcess` is the installed `wsmacd.exe` from `Procs "$InstallDir\bin"`. Otherwise stop.

### G5. installer-t2.ps1 can leave a suspended wsmac.exe

- **Where:** `tests/t2/installer-t2.ps1:283-301`. `StartPaused` starts `wsmac.exe --ssh-proxy`, then suspends it with `NtSuspendProcess`. The only cleanup is `$session.Kill()` at `:301`. With `$ErrorActionPreference = 'Stop'` (`:27`), an error between `:284` and `:301` ends the script and skips it. For example, `Select-String` throws at `:296` when the installer wrote no `update.log`.
- **Scenario:** the installer fails early. The suspended `wsmac.exe` stays and holds `$InstallDir\bin\wsmac.exe`, so the next Update or Uninstall run cannot replace or remove the file. This is a cleanup gap, not a security issue: the process is the user's own and does nothing while suspended.
- **Fix:** wrap `:291-300` in `try { ... } finally { if ($session -and -not $session.HasExited) { $session.Kill() } }`.

## installer-t2.ps1: deletion and cleanup paths

The caller asked for an explicit check here, because the script runs with the user's rights.

- **Delete commands:** the script has no `Remove-Item`, no `rd`/`del`, and no `-Recurse` delete. Its writes:
  - `New-Item -ItemType Directory -Force` for `$OutDir` (`:29`), the snapshot folders (`:118`) and `$StoreDir` (`:224`);
  - `Set-Content`/`Add-Content` for files inside `$OutDir`.
- **Process kills:**
  - `Stop-Process -Id $id` (`:287`) and `$session.Kill()` (`:301`) touch only the `wsmac.exe` the script itself started.
  - `Quit-ByTray` (`:77-90`) only posts the tray's own Quit to the `wsmacd.exe` whose path is under `<root>\bin`; nothing is force-killed.
  - `Procs` (`:66-69`) matches by full path prefix with a trailing `\`, so `H:\WSMac-installed` does not match `H:\WSMac-installed-store`.
- **Uninstall:** the `Uninstall` step runs only the `unins*.exe` found in `$InstallDir` (`:305-307`). If none is found, `$un.FullName` is null and `Start-Process` throws; nothing else runs. `packaging/wsm-setup.iss` has no `[UninstallDelete]` or `[InstallDelete]` section and no `DelTree` call. So the uninstaller removes only the files its log records. A wrong `-InstallDir` that holds user files cannot make it delete them. The remaining files are listed, not deleted (`:315-320`).
- **Secrets:** the API token is decrypted in memory and used only in a header (`:103-107`); it is never printed or written. The snapshot files record file names, registry values, `PATH` and a SHA-256 of `~\.ssh\config`, not its content. They stay in `$OutDir`, and `c1f9211` commits none of them.
- **Inputs:** `-Version`, `-OutDir`, `-InstallDir` and `-StoreDir` are the tester's own arguments. A path with `..` writes only where the same user could write anyway.

## Checked, no finding

- **`e094b9f` (guest proxy order):** the bypass list is now set before the web, secure web and PAC proxies, so a share request in between no longer goes to the proxy. The quoting is unchanged: `set -f`, `IFS=,` in a subshell, `unset IFS` before `$sudo` is split, `"$svc"` quoted. The turn-off path (`:116-124`) is unchanged. Residual notes: G1, G2.
- **`15aa420` (Recovery ack colour):** the blue threshold drops from `b > g + 40` to `b > g + 20` (`recovery_script.hpp:81`). Ack only means "still running" (`provisioner.cpp:466`); it never starts the next step. Green and Red are tested first, and their thresholds are unchanged. A false Ack can at worst hold a retry until the timeout. It cannot make a failed command count as a success. The pixel loop bounds are unchanged (`px.size() < total * 3` refuses short buffers).
- **`1d73408` (GPU probe pins the Vulkan DLLs):** it pins only modules that appeared during `vkCreateInstance` (`host_probe.cpp:349-357`). `K32EnumProcessModules` gets a 1024-entry buffer, and the result is clamped to it. The pinned modules were already loaded in the process, so nothing new runs. Not in this range, so not a finding: `LoadLibraryW(L"vulkan-1.dll")` (`host_probe.cpp:284`) uses the default DLL search order. On a host without a Vulkan runtime in System32, the search reaches the current folder and `PATH`. Exploiting that needs a write the same user could do anyway. `LoadLibraryExW(..., LOAD_LIBRARY_SEARCH_SYSTEM32)` would remove the question.
- **`bf374a4` (Alt+F4 closes):** Alt+F4 (`WM_SYSKEYDOWN`, context bit 29, first press only) posts `WM_CLOSE` to the compositor's own window (`compositor.cpp:748-753`). That is the same path as the taskbar's Close. No guest input path is added. The Alt release still goes to macOS, which balances the Alt press macOS already got.
- **`85927e0` (per-version button geometry):**
  - `geometry_` is written in `watch_loop` (`window_streamer.cpp:815-819`) and read in `apply_window_list` (`:1159`), `on_mouse_button` (`:1842-1843`) and `hit_caption` (`:1975-1976`), always under `mu_`.
  - `hit_caption` takes `mu_` and releases it before `frame_mu_`, so it adds no lock-order pair.
  - The values come from the compiled-in profile table (`macos_profile.cpp:28-34`), chosen by the instance's recorded slug. Unknown slugs fall back to Tahoe (`instance_profile`, `:51-53`), so the guest cannot choose them.
  - The "user close" region (which can lead to quitting the app when its last window goes, `:1122-1124`) is now smaller on Sonoma and Sequoia (72x32, was 90x44). Fewer clicks count as a close.
- **A2-6 Manager JS (`d28a390`):** all four `innerHTML` changes only add `aria-hidden="true"` to static markup. The only interpolations are `${b.icon}` from the built-in table and `${SYSTEM_APPS.length}`, both unchanged. The new menu code (`app.js:423-442`) moves focus only between the menu's own buttons and back to the element that opened it. It builds no markup from data. `index.html` changes one template attribute.
- **`2fa7fcf` (conformance probe):** this is a T2 test script. It passes `pgrep -f` and the pattern as separate words, and the pattern is built from a random number.
- **Docs commits:** `65e6e41`, `0da97d7` and `2992ce0` change only `STATUS.md`, `limitation.md` and `security-review-A2.md`. They show no token, password or key, only method, host and port lines.

## Coverage

### Reviewed here

| Commit | Item |
| --- | --- |
| `e094b9f` | Guest proxy bypass before proxy (A2-7 M1 follow-up) |
| `15aa420` | Tahoe Recovery ack colour |
| `bf374a4` | A2-5, Alt+F4 sends WM_CLOSE (L-119) |
| `85927e0` | A2-5, per-version window button geometry (L-313) |
| `2fa7fcf` | T2 conformance pgrep probe |
| `65e6e41`, `0da97d7`, `2992ce0` | Docs (gates 1-4, A2-5 T2) |
| `c1f9211` | `tests/t2/installer-t2.ps1` and RC docs (after `6c96ff9`, merged in `b2ae3e7`) |
| `2c4da87`, `ef3a162`, `6c96ff9`, `b2ae3e7` | Merges; no combined diff |
| `d28a390` | A2-6 Manager JS. Also in the delta report's range, which only glanced at it; read in full here |
| `f7c11a9` | CI workflows (Q-CI). Also in the delta report's range, which only glanced at it; read in full here |
| `1d73408` | GPU probe pins Vulkan DLLs. The delta report gave one line; read again here |

### Skipped: already covered

| Commit(s) | Item | Covered by |
| --- | --- | --- |
| `928d718`, `3ca1aa1`, `668fd13`, `3d13d74`, `e1e2ed6`, `9961def`, `44b17ae`, `7955712` | A2-7 security fixes and their report | `security-review-A2.md` (fixed-in lines) and `security-review-beta1-delta.md` (present at `3bfb8fc`) |
| `eabdac9`, `64b7d43` | L-211 interop writable-share refusal (A2-4) | `security-review-beta1-delta.md` |
| `d8b1bcb` | L-214 `[::1]` port check (A2-4) | `security-review-beta1-delta.md` |
| `cdf0938` | L-227 CLI Ctrl+C (A2-4) | `security-review-beta1-delta.md` |
| `b1c71c6` | L-118 free space from nearest folder (A2-4) | `security-review-beta1-delta.md` |
| `5c82dd8`, `41829b3` | L-201 Git bash discovery in the build (A2-4) | `security-review-beta1-delta.md` |
| `8dd844f` | L-318 setup routes use the selected instance (A2-4) | `security-review-beta1-delta.md` |
| `5e02a54`, `9b2536c`, `4ac7ded`, `6de0e88`, `c2ea37f` | L-17 doc links, A2-4 batch docs | `security-review-beta1-delta.md` range (docs only) |
| `3d312d9`, `83d1173` | L-802 packaging (full sources, licences) | `security-review-A2.md` (L-802 branch) and `security-review-beta1-delta.md` |
| `474842e` | `release-local.ps1`, release drift test (A2-13, A2-14) | `security-review-beta1-delta.md` |
| `a1997b2` | A2-6 docs | Docs only |
| `7d2625a`, `d5bde2e`, `e35a7b3` | Build rename, test fixes | `security-review-beta1-delta.md` range |
| `0e23cbf`, `f49bf14`, `37caf31`, `6b550d1`, `ea34841`, `9b9a2f0`, `412d260`, `e38f5e3`, `0292966` | Plans and reports | Docs only, `security-review-beta1-delta.md` range |

### Carried over, not fixed on alpha.2

- `security-review-beta1.md` I1 (unbounded guest output in `run_guest_script`) was fixed (`c26b206`) on the beta.1 line only. `run_guest_script` is in alpha.2 (`runtime_password.cpp:31`) without the cap. It is Info and needs a compromised guest, so it does not block alpha.2.
- `security-review-beta1-delta.md` DI1 (window streamer buffers) applies to alpha.2's window streamer as well. It is also Info.

## Release verdict

Nothing in the gap blocks `0.1.0-alpha.2`. The gap holds no High, Medium or Low finding. G1 is a T2 check of the PAC case, which the existing M1 T2 does not cover. G2-G5 are optional hardening.
