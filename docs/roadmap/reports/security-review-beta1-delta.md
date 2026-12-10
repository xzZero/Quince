# Security review: beta.1 integration branch, delta after the beta.1 review

- Worktree: `H:\Coding\WSMac-secb1`, branch `docs/security-review-beta1-delta`, from `origin/release/0.1.0-beta.1` `3bfb8fc`.
- Previous review: `security-review-beta1.md` (up to `86cacaa`, fixes `ce529e0` .. `84d7490`).
- Scope: `git diff 86cacaa..origin/release/0.1.0-beta.1` (67 commits), code only: `src/`, `packaging/`, the guest scripts, plus a glance at `.github/` and the Manager JS. The delta holds:
  - the fixes of the beta.1 review (M1, L1-L4, I1, I2);
  - the alpha.2 work merged in: the A2-7 fixes (`928d718`, `3ca1aa1`, `668fd13`, `3d13d74`, `e1e2ed6`, `9961def`), L-211, L-214, L-227, L-118, L-201, L-318, L-802 packaging, `release-local.ps1`, the P6 N1/N3/U4 input and diagnostics work;
  - `1d73408` (GPU probe keeps Vulkan drivers loaded), `7d2625a` (rename), `3bfb8fc` (iOS platform download flag).
- Line numbers are at `3bfb8fc`.
- Method: read-only source review of the code itself, not only the diff. Nothing was built, run or tested; no VM. Behaviour of Git for Windows and QEMU on Windows is stated from their documented design and marked where it was not verified here.

## Summary

| ID | Severity | Topic | Fix (branch `fix/beta1-delta-security`) |
| --- | --- | --- | --- |
| DL1 | Low | Snapshot, restore and clone do not refuse while setup runs; setup restarts QEMU itself, past the L3 maintenance marker | `602f49d`: 409 "macOS is still being set up." in the request and in the job (`setup_busy`); test in `wsmac_wsmd_routes_tests` |
| DL2 | Low | The L3 fix leaves a start-versus-job race: `ensure_running` reads the marker outside its lock, and the job's re-check reads `qemu.pid` before a start in progress writes it | `602f49d`: `RuntimeHost::set_maintenance` under `mu_`, marker re-checked under `mu_` in `ensure_running`; test `mark_waits_for_start` in `wsmac_resource_change_tests` |
| DI1 | Info | The I1 cap covers `run_guest_script` only; the window streamer's guest-output buffers are still unbounded | `489817b`: `GuestLines` for `guest_exec` lines, `append_guest_output` caps kept output at 4 MiB (`kMaxGuestOutput`); test in `wsmac_guest_setup_tests` |
| DI2 | Info | Export and unregister still check "not running" only at request time (carried over from L3, out of its scope) | `602f49d`: export and unregister jobs take the maintenance mark and the DL1 setup check; request-time setup check tested in `wsmac_wsmd_routes_tests` |

Fix note (DL1): for serial jobs `as_job` already refused a request while `provisioner.busy()` ("Busy, try again."); the fix adds the instance's setup marker, a clear message, and the same check inside the job, under its mark.

No High or Medium finding. The earlier fixes are all present in the integrated tree and match their reports (see "Earlier findings"). The other focus items are clean; see "Checked, no finding".

## Low

### DL1. Instance jobs do not refuse during setup

- **Where:**
  - `src/wsm-runtime/src/wsmd_routes.cpp:1045-1057` (snapshot request) and `:1084-1097` (clone request): they check the storage move, the names, the registry and `running_instance`. They do not check `ctx.provisioner.busy()` or `vm.setup_running()`.
  - `:382-387` (`start_instance_job`): the job re-checks only `running_instance`.
  - `src/wsm-runtime/src/provisioner.cpp:359`, `:906`, `:1161`, `:1523` (and `start_with_gpu_fallback` at `:692`): setup stops and starts QEMU through `reims` directly. It never goes through `RuntimeHost::ensure_running`, so it never reads the maintenance marker (`runtime_host.cpp:167`).
  - The other direction is guarded: `/api/setup/begin` and `/api/setup/repair` refuse while a serial job runs (`wsmd_routes.cpp:535`, `:582`).
- **Scenario:** setup is installing macOS on instance X. The installer reboots the guest, or the runtime stops and setup restarts it (`provisioner.cpp:354-360`, `:904-907`). In that gap no `qemu.pid` process is alive. The user runs a snapshot restore of X from the CLI (the Manager shows the setup page, but the API and CLI take the request). The request check and the job re-check both pass. `qemu-img snapshot -a` writes `disk.qcow2` while setup starts QEMU on the same file a moment later. QEMU on Windows takes no image lock (QEMU's `file-win32` driver has no lock support; not verified here), so neither process notices. The result is a damaged disk image or a setup on a half-restored disk. This is a data-integrity risk; it needs the API token, so it is not reachable from the guest or another user.
- **Fix:** in the snapshot and clone request handlers and in `start_instance_job`, refuse with 409 "macOS is still being set up." when `ctx.provisioner.busy()` is true or `vm.setup_running()` exists (as the GPU settings route does at `:1663` and the disk settings route at `:2195`). Pass `ctx` or the provisioner state to `start_instance_job` so the job checks it under its mark.

### DL2. The L3 marker and a start can still interleave

- **Where:**
  - `src/wsm-runtime/src/runtime_host.cpp:167-171`: `ensure_running` checks `maintenance_running()` before it takes `mu_` (`:194`). It then runs `apply_profile`, `ensure_free_ssh_port` and `start_with_gpu_fallback` (`:215-219`); `qemu.pid` appears only once `reims-ctl start` has started QEMU.
  - `src/wsm-runtime/src/wsmd_routes.cpp:369-387`: the job writes the marker, then calls `running_instance`, which looks only for a live `qemu.pid` process (`vm_paths.cpp:72-85`).
  - `/api/vm/start` is a serial job (`wsmd_routes.cpp:1141`), so it is serialised with instance jobs. The other callers of `ensure_running` are not: app launch (`/api/apps/launch`, `:1864`), the app installer and the window streamer.
- **Scenario:** the default instance is stopped. The user starts a restore and, at about the same moment, opens a Mac app from the Start menu. The launch passes the marker check (no marker yet). The job writes its marker and re-checks: `qemu.pid` does not exist yet, because QEMU is still being started. Both proceed: QEMU boots on the disk that `qemu-img snapshot -a` is writing. The window is the time from the marker check to QEMU writing its pid (profile, port and GPU checks, then `reims-ctl start`); typically under a few seconds. Same impact as DL1; the earlier report already noted that the job-start re-check is untested.
- **Fix:** make the marker and the start one critical section. Move the marker check in `ensure_running` after `std::lock_guard l(mu_)` (`:194`). Add a `RuntimeHost` method that writes the marker while holding `mu_`, and use it in `MaintenanceMark`. Then either the start finished first (its `qemu.pid` exists, so the job's re-check refuses), or the start begins after the marker exists and refuses. A unit test can hold `mu_` through a fake `reims` start and check that the job refuses.

## Info

### DI1. Other guest output buffers are still unbounded

`GuestLines` (`src/wsm-runtime/include/wsm/guest_setup.hpp:51-78`) now bounds `run_guest_script` (`guest_setup.cpp:126`), and `keep_devtools_line` bounds the devtools job. The window streamer, which reads guest output over ssh, still appends without a cap:

- `src/wsm-runtime/src/window_streamer.cpp:881`: `acc` for the window reporter. It lives for the whole session and is only cut at a newline.
- `:280-285` (`quick` scripts) and `:366` (the shell session): `buf` grows until the timeout or the `__WSM_RC__` line.

A compromised guest (for example root, which can change what these ssh sessions run) can stream output with no newline and grow wsmacd's memory. This is the I1 class in unchanged code; the port watcher already shows the pattern to reuse (`port_forwarder.cpp:140`, drops a buffer with no newline after 64 KiB). Fix: feed these reads through `GuestLines` or cut at `kMaxGuestLine`.

### DI2. Export and unregister keep the request-time check

`/api/instances/unregister` (`wsmd_routes.cpp:890-924`) and `/api/instances/export` (`:926-1008`) check `running_instance` in the request (`:920`, `:952`) and do not write the maintenance marker in their job. An export reads the disk for a long time; a start meanwhile gives an inconsistent archive. The beta.1 review left these out of L3 on purpose. When DL1 and DL2 are fixed, use the same mark for these two routes.

## Earlier findings (beta.1 review): status in the integrated tree

All fix commits are ancestors of `origin/release/0.1.0-beta.1` (`git merge-base --is-ancestor`). The code was read at `3bfb8fc`, not only checked for presence.

| ID | Fix | Status at `3bfb8fc` |
| --- | --- | --- |
| M1 | `ce529e0` | Present and correct. `interop.gitCredentialHosts` parses only `[a-z0-9.-]` names with an optional `:port` (1-65535), lower case, no wildcard (`wsmac_config.hpp:100-118`); it is not in `kWsmacSettableKeys` (`:161-172`), so only the file sets it. The route refuses any host not on the list with 403 before git runs, for get, store and erase (`wsmd_routes.cpp:1279-1285`); an empty list refuses everything. Two `host` or `protocol` lines are refused (`git_credential.hpp:47-55`), so git and the allow-list read the same host. Only `username`, `password` and `password_expiry_utc` return (`git_credential_output`, used at `wsmd_routes.cpp:1303`). Default `interop_git_credentials = false` (`wsmac_config.hpp:31`). |
| L1 | `78985c9` | Present and correct. git runs in its own kill-on-close job, assigned while suspended and nested in wsmacd's job (`git_credential.cpp:36-44`, `port_forwarder.cpp:194-245`); an assignment failure kills the child. The watchdog waits on an event, not on the launcher, and calls `TerminateJobObject` at the timeout (`git_credential.cpp:52-59`); output is cleared and 255 returned. `CloseHandle(job)` ends anything left. One call at a time with `try_to_lock`, 429 otherwise (`wsmd_routes.cpp:1264`, `:1286-1288`); the lock is taken after the allow-list check, so a refused host never waits. |
| L2 | `cb276e9` | Present and correct. `share_protected_paths` adds `%USERPROFILE%\.gitconfig`, `%USERPROFILE%\.config\git`, `%HOME%\...` and `%XDG_CONFIG_HOME%\git` (`share_policy.cpp:361-376`). git starts in `<root>\cache\tmp` (protected) with `GIT_CEILING_DIRECTORIES=<root>\cache` (`git_credential.cpp:28-30`, `wsmd_routes.cpp:1296`). |
| L3 | `e04963d` | Present; works for `/api/vm/start` (serial) and for starts that begin after the mark. Gaps: DL1 (setup bypasses the marker) and DL2 (marker check outside `mu_`). Crash leftovers are removed at wsmacd start (`wsmd.cpp:175-182`). |
| L4 | `c7e98b5` | Present and correct. Right after the copy, the clone's guest folder (inheritable) and `id_ed25519` get a protected one-entry DACL; failure removes the clone (`instance_archive.cpp:281-285`, `fail` at `:259-265`). |
| I1 | `c26b206` | Present and correct for `run_guest_script` and the devtools job (`guest_setup.cpp:126`, `wsmd_routes.cpp:2248`). Same class remains in the window streamer: DI1. |
| I2 | `84d7490` | Present: L-404 in `docs/roadmap/limitation.md:471`. |

The A2-7 fixes merged into this branch are present too: the guest always bypasses the proxy for 10.0.2.2 (`host_proxy.hpp:122-128`, `guest_setup.cpp:70-76`, `wsmac-guest-setup.sh:124-152`), and `verify-release.ps1` has no override parameters, binds key pins to files, scans UTF-16 and encrypted keys, never runs `wsmac.exe`, and now checks each source archive's SHA-256 (A2-7 I3).

## Checked, no finding

- **New and changed API routes (auth):**
  - `/api/devtools/install` (`wsmd_routes.cpp:2229`), `/api/diagnostics/show` (`:667`), `/api/quit` (`:2330`), `/api/keychain/import` and `/unlock`, `/api/instances/snapshot`, `/api/instances/clone`: none sets `guest_reachable` or `is_public`, so the guest gets 403 before the token check (`api_router.cpp:156`) and everyone else needs the API token. Only `/api/interop` (`:1254`) and `/api/interop/git-credential` (`:1305`) are guest-reachable, each with the interop token only and no Origin (`api_router.cpp:158-159`).
  - `/api/diagnostics/show` takes no input. It shows the path the last successful export returned (kept in wsmacd, `:655-683`), through `SHOpenFolderAndSelectItems`; nothing is run. The Manager shows the path with `textContent` (`app.js`, `setup.js`).
  - `/api/devtools/install` still requires `accept_license: true` and runs the compiled-in pinned Homebrew check (unchanged since the beta.1 review).
- **Guest-to-host boundary:**
  - The delta adds no guest-reachable route.
  - L-211 (`interop.hpp:62-79`): a Microsoft-signed program whose folder lies in a read-write share (compared as written and by final path, so junctions and 8.3 names are caught) is refused; an unresolvable program folder is refused.
  - L-214 (`ssh_port.hpp:34-57`): a port held on `[::1]` now counts as busy, so the forwarder no longer takes an IPv4 port that a host service owns on IPv6.
  - L-318 (`wsmd_routes.cpp:1715-1748`): setup frame, click and key use the selected instance's QMP socket. They are not guest-reachable.
- **Snapshot, restore, clone paths:** instance, new and snapshot names pass `valid_instance_name` (a-z, 0-9, `-`) in the request (`:1049`, `:1089`), so no traversal. The marker lives in the instance config folder, which is a protected share path. `qemu-img` arguments are WSMac's own paths (Windows paths cannot hold `"`). Marker races: DL1, DL2.
- **Keychain import and unlock:** `keychain.cpp`, `keychain.hpp`, `wsmac-keychain.sh` and the CLI password read are unchanged since `86cacaa`; the beta.1 review's analysis stands (passwords only on ssh stdin as non-exported shell variables, `mktemp -d` under `umask 077`, no argv, no log). The keychain job keeps only the `KEYCHAIN` and `ERROR` lines.
- **Shell quoting in the guest scripts:**
  - `wsmac-guest-setup.sh:124-152`: the bypass list reaches `networksetup` through `set -f` and `IFS=,` in a subshell, so `*.local` is not globbed; IFS is reset before `$sudo` is split. The values come from `guest_shell_quote` (`guest_setup.cpp:70-76`) and from `parse_host_proxy`, which refuses quotes, spaces and control characters.
  - `wsm-install.sh:42`: only a constant flag was added.
- **Git credential allow-list default:** empty list means no host and no git call (`git_credential_host_allowed` returns false for an empty list). Duplicates are dropped; malformed items are ignored with a warning, never widened. Request host compare is case-insensitive and exact; `github.com:443` does not match `github.com`.
  - Not verified here: older Git for Windows releases also read `%PROGRAMDATA%\Git\config`, which a standard user can create when that folder is absent; current releases are documented to ignore it unless an administrator owns it. It would matter only with a read-write share of `C:\` plus E3 on. When the owner runs the E3 T2 test, check `git config --show-origin --list` from `<root>\cache\tmp` to confirm.
- **Job objects and kill paths:** see L1 in the table. Job creation, `SetInformationJobObject` and assignment failures all fail closed (-1 or the child is terminated). The writer thread cannot hang: when the job ends, the stdin pipe's read end closes and `WriteFile` fails. `GIT_CEILING_DIRECTORIES` and `GIT_TERMINAL_PROMPT` are set process-wide (`git_credential.cpp:30`, `:33`); other children inherit them, which changes nothing for them.
- **Input map (P6 N1, N3):**
  - `vk_to_qcode` (`input_map.hpp:24-65`) returns literals, or `f13`-`f24` built from a checked numeric range. No guest or user text reaches the QMP JSON.
  - Wheel events come only from the in-process compositor's `WM_MOUSEWHEEL`/`WM_MOUSEHWHEEL` (`compositor.cpp:715-728`, `wsmd.cpp:251`). The delta is a `short` divided by 120, so at most 273 notches per message, and the loop is bounded by it. The button names are literals. No buffer indexing.
- **Packaging:**
  - `release-local.ps1` pins every input: the QEMU artifact against its `SHA256SUMS` and then `qemu-gate.ps1` against `qemu-manifest.json`'s pins; reims files and Inno Setup binaries by SHA-256. It refuses an output folder inside a git checkout and never uploads.
  - `make-source-bundle.ps1` and `stage-utils.ps1` check each archive and MSYS2 source package against its pin; a malformed lock line throws.
- **Manager JS:** new UI text uses `textContent`; the `innerHTML` changes add only `aria-hidden` to static markup.
- **CI workflows:** `ci.yml` uses `pull_request` (not `pull_request_target`), so no secret reaches PR code; `qemu-build.yml` is now manual-only.
- **Other:** `host_probe.cpp` (pins the Vulkan driver DLLs loaded by the probe), L-227 (`SetConsoleCtrlHandler(nullptr, FALSE)` in the CLI) and L-118 (`existing_ancestor`) carry no security impact.
