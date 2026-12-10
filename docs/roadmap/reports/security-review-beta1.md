# Security review: beta.1 host work (P4, P5, P6) before merge

- Worktree: `H:\Coding\WSMac-secrev2`, branch `docs/security-review-beta1`, from `origin/main` `c24d37e`.
- Scope, each diffed against `origin/main` `c24d37e` (`git diff origin/main...<branch>`):
  - `origin/feature/beta1-p6-host` `c789cf7` (P6 input map, wheel, keys, diagnostics Show in folder);
  - `origin/feature/beta1-p4p5-host` `02be141` (P4 D1/K1/X1/V1/V2, P5 quit, bench, stream);
  - `origin/feature/beta1-p4e3-p5w` `86cacaa` (P4 E3 Git credential sharing, P5 W; contains `p4p5-host`).
- Line numbers: `wsmd_routes.cpp` and the other P4/P5 files at `86cacaa`; P6 files at `c789cf7`; unchanged files (`api_router.cpp`, `http_server.hpp`, `share_policy.cpp`, `runtime_host.cpp`) at `c24d37e`.
- Method: read-only source review. Nothing was built, run or tested; no VM. Behaviour of Git for Windows, Git Credential Manager (GCM) and macOS tools is stated from their documented design and marked where it was not verified here.

## Summary

| ID | Severity | Topic |
| --- | --- | --- |
| M1 | Medium | Git credential sharing is not scoped: any guest-user process can read, overwrite or delete the host's credential for any https host (L-403) |
| L1 | Low | The git-credential call is not bounded: the 120 s timeout kills only Git's wrapper, and the guest can run 32 calls at once (host API DoS, GCM windows) |
| L2 | Low | The host's Git config is not a protected share path; with a writable profile share and E3 on, the guest gets immediate host command execution |
| L3 | Low | Snapshot, restore and clone check "not running" once, before the job; a start during the job runs qemu-img on a live disk |
| L4 | Low | A clone's copy of the guest private key keeps inherited permissions until the clone is first used |
| I1 | Info | Guest output read by `run_guest_script` and the devtools job is unbounded |
| I2 | Info | Keychain unlock removes the auto-lock; imported identities sign without a prompt |

No High or Critical finding. The other focus items were checked and are clean; see "Checked, no finding".

## Medium

### M1. Git credential sharing is not scoped to hosts (L-403)

- **Where:**
  - `src/wsm-runtime/include/wsm/git_credential.hpp:29-61`: `git_credential_input` accepts any non-empty `host` with `protocol=https`, for `get`, `store` and `erase`.
  - `src/wsm-runtime/src/wsmd_routes.cpp:1214-1243`: the route runs `git credential fill|approve|reject` for it and returns git's whole stdout (`:1240`).
  - `src/wsm-guest/agent/wsmac-guest-setup.sh` (E3 block): the token the route checks is `~/.wsmac/interop-token`, readable by every process of the guest user.
- **Scenario:** gitCredentials is on. A malicious npm `postinstall` (or any code) running as the guest user runs
  `printf 'protocol=https\nhost=github.com\n\n' | /usr/local/wsmac/bin/git-credential-wsmac get`
  and receives the Windows user's GitHub token from GCM, without a prompt when GCM has it stored. It repeats this for `dev.azure.com`, `gitlab.com`, `bitbucket.org` and internal Git servers. With `store` it overwrites the host's stored credential for a host with its own; with `erase` it deletes it. For a host GCM has no credential for, GCM opens its sign-in window on the Windows desktop. The user did not start that sign-in, but may complete it, and the new token then goes to the guest. GCM may also probe an unknown host over HTTPS from the host (provider auto-detection; not verified here).
- **Assessment:** L-403 documents this, and the feature is opt-in and file-only. Still, one compromised guest dependency then exposes every Git credential of the Windows account, not only the ones the guest's repositories need. The approve and reject verbs also let the guest change the host's credential store.
- **Fix:** scope it (recommended for beta.1):
  1. Add a file-only key `interop.gitCredentialHosts`: a comma list of exact host names (with an optional `:port`), not in `kWsmacSettableKeys`, and empty by default. In `git_credential_input`, refuse with 403 any `host` that is not on the list. An empty list keeps the route off even with `gitCredentials=true`.
  2. Return only the `protocol`, `host`, `username`, `password` and `password_expiry_utc` lines of git's output (drop any other field a helper returns).
  3. Optional: allow `store` and `erase` only for a listed host. Log refused hosts by name only, as today.
- **Fixed in:** `ce529e0`. `[interop] gitCredentialHosts` (file-only, not settable from the Manager, empty by default: nothing is shared until a host is listed); any other host gets 403 before git runs, logged by name. Decision on store and erase: allowed only for a listed host, so a renewed or revoked token for that host still reaches Windows. Only `username`, `password` and `password_expiry_utc` return to the guest. Also: a request with two `host` or `protocol` lines is refused (git uses the last one, the allow-list check the first). `docs/settings.md` and L-403 updated. Tests: `wsmac_config_tests`, `wsmac_git_credential_tests`, `wsmac_wsmd_routes_tests`. T2 pending (the owner's one live test, HUMAN-QUEUE P4 E3, now with `gitCredentialHosts = github.com`).

## Low

### L1. The git-credential call is not bounded in time or number

- **Where:**
  - `src/wsm-runtime/src/git_credential.cpp:31`: the spawned program is `<Git>\cmd\git.exe` (`git_for_windows_exe`, `:11-19`).
  - `:39-41`: the watchdog calls `TerminateProcess` on that process only.
  - `:44-45`: the read loop waits for EOF on the stdout pipe.
  - `src/wsm-runtime/src/wsmd_routes.cpp:1242`: the route has a 130 s timeout, is not exclusive, and has no limit on concurrent calls.
  - `src/wsm-runtime/src/api_router.cpp:55`: `kMaxStuckHandlers = 8`; `src/wsm-runtime/include/wsm/http_server.hpp:19`: `max_connections = 32`.
- **Scenario:** Git for Windows' `cmd\git.exe` is a launcher that starts `mingw64\bin\git.exe` with the same inherited std handles (Git for Windows `git-wrapper`; not verified on this host). A guest sends `get` for unknown hosts, so GCM opens a window and waits. After 120 s the watchdog kills only the launcher. The real git and GCM still hold the pipe's write end, so `ReadFile` keeps blocking. At 130 s the router abandons the handler and counts it as stuck. Eight such calls make every route without `ignores_stuck_cap` answer 503, so the Manager and the CLI stop working until the GCM windows close. Even with a working timeout, the guest can hold all 32 connections for 120 s at a time and open up to 32 GCM windows.
- **Fix:**
  - Put git in its own job object (`CreateJobObject` with `JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE`, assigned while suspended as `spawn_owned` already does). On timeout, call `TerminateJobObject`, and `CancelIoEx` or close the read handle.
  - Allow one git-credential call at a time: a mutex with try-lock, answering 429 when busy.
- **Fixed in:** `78985c9`. git runs in its own job object (kill-on-close, assigned while suspended, nested in wsmacd's job). The watchdog waits on the read, not on the launcher, and on timeout calls `TerminateJobObject`, so the real git and its helper release the pipe; closing the job ends anything left. One call at a time: another request meanwhile gets 429 at once. Tests: `wsmac_git_credential_tests` (a helper that sleeps 40 s returns 255 in about 3 s; before the fix it took 40 s), `wsmac_wsmd_routes_tests` (429 while one call waits). T2 pending: a real Git Credential Manager window.

### L2. The host's Git config is not protected from the share

- **Where:** `src/wsm-runtime/src/share_policy.cpp:354-374` (`share_protected_paths`). It covers `.wsmacconfig`, the Startup folders, Start menu programs and PowerShell profiles, but not `%USERPROFILE%\.gitconfig` or `%USERPROFILE%\.config\git\`. `git_credential.cpp:31` runs git with wsmacd's environment and current directory, so git reads that global config.
- **Scenario:** the user shares their profile folder, or `C:\`, read-write. This is not the default (`default_share_access` makes the profile read-only) and shows a warning. gitCredentials is on. The guest appends `[credential] helper = "!<command>"` to `.gitconfig` through the share. It then POSTs `/api/interop/git-credential`, and git runs `<command>` on Windows as the user at once. Without E3, the same write only runs when the user next uses git, as with the PowerShell profiles the list already protects.
- **Fix:**
  - Add `%USERPROFILE%\.gitconfig`, `%USERPROFILE%\.config\git` and `%XDG_CONFIG_HOME%\git` (when set) to `share_protected_paths`.
  - Start git with a fixed current directory (for example `<root>\cache\tmp`), so a repository's `.git\config` around wsmacd's working directory is never read.
- **Fixed in:** `cb276e9`. `share_protected_paths` adds `%USERPROFILE%\.gitconfig`, `%USERPROFILE%\.config\git`, and when set `%HOME%\.gitconfig`, `%HOME%\.config\git` and `%XDG_CONFIG_HOME%\git`. git runs in `<root>\cache\tmp` (a protected path) with `GIT_CEILING_DIRECTORIES` at its parent, so no repository around it or around wsmacd's own working folder is read. Tests: `wsmac_webdav_tests` (a share of the profile refuses those paths; only paths are resolved, no Git config is opened), `wsmac_git_credential_tests` (a repository whose `.git\config` names a helper, as wsmacd's working folder and around the given folder: the helper never runs).

### L3. Snapshot, restore and clone check "not running" only before the job

- **Where:**
  - `src/wsm-runtime/src/wsmd_routes.cpp:1009` (snapshot) and `:1044` (clone): `running_instance(...) == name` in the request handler. The `serial_job` work (`:991-1001`, `:1016-1036`) runs later and does not check again.
  - `src/wsm-runtime/src/runtime_host.cpp:155-167`: `ensure_running` refuses during setup (`setup_running`) and a storage move, but not during an instance job. App launch, `/api/vm/start` and the app installer all call it.
- **Scenario:** the user restores a snapshot of the default instance while it is stopped. During the job they open a Mac app from the Start menu. `ensure_running` boots QEMU on `disk.qcow2` while `qemu-img snapshot -a` writes it. A clone can take hours (`qemu-img convert`) and reads a disk that is being written. This is a data-integrity risk, not a confidentiality one. The same pattern already exists in the export and unregister routes.
- **Fix:** while an instance job runs, write a marker for its VM (as `setup-running` does) and have `ensure_running` refuse with "WSMac is changing this instance". Check `running_instance` again at the start of the job.
- **Fixed in:** `e04963d`. Snapshot, restore and clone jobs write `<instance config>\maintenance-running` (the clone on its source) for their run; `ensure_running` refuses with "WSMac is changing this instance. Try again when it is done." Under the marker the job checks `running_instance` again. wsmacd removes markers a crash left at its start. The export and unregister routes keep the old pattern (not in scope). Tests: `wsmac_resource_change_tests` (`ensure_running` refuses with the marker), `wsmac_wsmd_routes_tests` (the marker exists during a snapshot job and not after). Not tested: the job-start re-check (no deterministic hook for a start between the request check and the job).

### L4. A clone's private key keeps inherited permissions

- **Where:** `src/wsm-runtime/src/instance_archive.cpp:277-280`: `fs::copy(src.guest_dir(), dst.guest_dir(), recursive)`. The copy does not keep the source key's protected DACL, so the new file inherits the ACL of `runtime\config\instances\<name>`. The key is only restricted when it is first used through `ssh_private_key_path` (`ssh_private_key.hpp:68-73`), and only for the active instance.
- **Scenario:** on a PC with several Windows accounts, the WSMac root is under a folder whose inherited ACL lets other users read. This is the default for a new folder at the root of a secondary drive (Authenticated Users). After a clone, the copied `id_ed25519` is readable by those users until the clone becomes active and is started. The key is the source instance's key, so another local user can `ssh -p <port> wsm@127.0.0.1` into the running source macOS, and the `wsm` account has passwordless sudo. The saved password is DPAPI-protected (`write_secret_file`) and is not exposed.
- **Fix:** after the copy, call `restrict_to_current_account(dst.guest_dir(), true)` and `restrict_to_current_account(dst.guest_dir() / "id_ed25519")`. Fail the clone (and remove `dst`) if either call fails.
- **Fixed in:** `c7e98b5`. Right after the guest folder is copied, `restrict_to_current_account` runs on the folder (inheritable) and on `id_ed25519`; if either fails, the clone fails and its folders are removed. Test: `wsmac_instance_archive_tests` (the clone's folder and key have a protected one-entry DACL). Note: on a drive without ACLs (FAT, exFAT) a clone now fails; not tested.

## Info

### I1. Unbounded guest output

`src/wsm-runtime/src/guest_setup.cpp:128` appends to `pending` until a newline arrives. `wsmd_routes.cpp:2183` keeps every devtools line in `lines` for up to an hour. A compromised guest's `sh` can stream output with no newline, or endless lines, and grow wsmacd's memory. Fix: cap a line at 64 KiB (drop the rest), and keep only the `ERROR` and `DEVTOOLS` lines plus the last few others.

Fixed in: `c26b206`. `GuestLines` cuts a guest line at 64 KiB and drops the rest; `run_guest_script` uses it. The devtools job keeps only the last `ERROR` and the last `DEVTOOLS` line (what `devtools_result` reads); `STAGE` lines still drive progress as they arrive and are not kept. Test: `wsmac_guest_setup_tests`.

### I2. Keychain unlock is permanent

`src/wsm-guest/agent/wsmac-keychain.sh:60` runs `set-keychain-settings` without `-t`, and `:43` sets the partition list for `codesign:`. After `--keychain-unlock` or an import, any guest process can sign with the imported identity without a prompt. This is the intent (codesign over ssh), but `limitation.md` does not say so. Document it next to L-403.

Fixed in: `84d7490`. Documented as L-404 next to L-403 (`limitation.md`). No code change.

## Checked, no finding

- **E3 input to the host:**
  - git's argv is fixed: `credential` plus a verb from a three-entry map (`git_credential.hpp:18-23`).
  - stdin is rebuilt from `protocol`, `host`, `path`, `username` and, for store/erase, `password` only. `url`, `wwwauth[]`, `capability[]` and other keys are dropped, so a request cannot widen the match or switch the auth type.
  - Every byte below 0x20 except LF, and 0x7F, is refused (`:34-35`). That covers CR and NUL, so there is no line injection. The 8 KiB cap applies before parsing, and the base64 decode refuses NUL (`interop.hpp:121`).
  - `protocol` must be `https`; a `get` with a password is refused.
- **E3 default and switch:** `interop_git_credentials = false` (`wsmac_config.hpp:31`). The key is not in `kWsmacSettableKeys`, so the Settings route refuses it. `.wsmacconfig` is in `share_protected_paths`, and the config is read on each request. The guest cannot reach the Settings routes (`guest_reachable` false). The route is registered only inside `if (!ctx.interop_token.empty())` with `guest_token` set, so only the interop token authenticates, and requests with an Origin header are refused (`api_router.cpp:158`).
- **E3 secrets in logs:**
  - The route logs only `op`, `host` and the exit code (`wsmd_routes.cpp:1234-1235`). The host has no control characters, so it cannot inject log lines.
  - The router logs method and path only.
  - The guest helper keeps the token in a mode-600 header file. The credential goes only through stdin, stdout and the HTTP body.
  - `GIT_TERMINAL_PROMPT=0` is set; GCM's GUI is covered under L1.
- **K1 keychain:**
  - Passwords travel only in `/bin/sh -s` stdin, as non-exported shell variables, and reach `security -i` through the `printf` builtin, so no argv and no environment holds them.
  - `"`, `\` and control characters are refused (`keychain.cpp:17-21`). Single quotes are escaped for sh.
  - The temporary folder comes from `mktemp -d` under `umask 077` and is removed by a trap. The `.p12` is written there encrypted, as given.
  - The CLI reads the password from the console with echo off, or from redirected stdin, never from argv (`wsmac-cli/src/main.cpp:231-257`). Job errors carry `security`'s error line, not the passwords.
- **D1 Homebrew:**
  - The SHA-256 and team ID are compiled into wsmacd (`devtools.hpp:22-27`). The hash is checked before `pkgutil --check-signature` and the install, and the leaf certificate must end in `(927JGANW46)`.
  - The pkg is in a `mktemp -d` folder (mode 700). Only the same guest user could swap it between check and `sudo installer`, and that user already has passwordless sudo, so a swap gains nothing.
- **X1 Xcode:**
  - The host never parses the `.xip`: it is copied into the guest (`app_installer.cpp:249-292`) and expanded there.
  - A guest that swaps the file in a writable share between the host's check and the copy only changes what gets installed in itself. A non-ASCII path is hard-linked into `cache\tmp`, which the share protects.
  - Licence consent: `wsmac --xcode-install` requires `--accept-license`. The API default `accept_license=true` for the Manager drop-in is the owner's decision (Q-P4-2). `/api/apps/install` is not guest-reachable.
- **V1/V2 paths:**
  - Instance, new and snapshot names all pass `valid_instance_name` (a-z, 0-9, `-`), so there is no traversal. qemu-img arguments are built from WSMac's own paths.
  - The snapshot UEFI copy lives under `<vm_dir>\snapshots\`. VM folders are protected share paths, so the guest cannot plant a junction there.
  - The clone keeping the source's guest key, password and host-key pin is decision D-5 (see L4 for the key's ACL).
- **P5 `POST /api/quit`** (`wsmd_routes.cpp:2265-2269`): not `guest_reachable`, so the guest gets 403 before the token check. It needs the API token, and Origin is checked. It only sets the tray's Quit request.
- **P5 bench and stream diagnostics:**
  - `wsmac-bench` sends the API token only to the local API, reads only hardware, settings, stream counters and frame counts, and writes only where `--out` says. The `/tmp/wsmac-bench.command` it makes runs in the guest only.
  - `latency_json` and `debug_json` add counters only.
  - The P5-bench README holds no user data.
- **P6:**
  - `POST /api/diagnostics/show` (`wsmd_routes.cpp:638-653` at `c789cf7`) takes no input. It shows the path the last export saved, through `SHOpenFolderAndSelectItems`, which selects the file and runs nothing. The UI sets the path with `textContent`.
  - The input map (`input_map.hpp`) returns fixed qcode literals; F13-F24 come from a numeric range. Wheel events use fixed button names. No guest or user text reaches the QMP JSON.
- **New routes:** snapshots, snapshot, clone, devtools/install, keychain/import, keychain/unlock, quit and diagnostics/show are all not guest-reachable and need the API token. Only `/api/interop/git-credential` is guest-reachable, with the interop token.
- **Diagnostic report:** `export_diagnostics` (`wsmd_routes.cpp:163-236`) is unchanged on all three branches. It does not include `logs\runtime.log`, where the E3 host lines and the clock lines go. No beta.1 change adds a secret to it.
