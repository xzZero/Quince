# P0 Bootstrap the fork: Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Turn `H:\Coding\WSMac` into a full-history fork of WSM that builds, passes CI, installs and runs side by side with WSM, after proving WSM itself runs on this PC.

**Architecture:** Part A runs interactively in the owner's session (installs, logins, licence clicks, the feasibility gate). Part B runs in the P0 workflow: repository, baseline build, fork-hygiene renames of externally visible identifiers only, dead-code removal, CI, side-by-side test, PR. Internal identifiers (`src/wsm-*` directories, `wsm::` namespace, guest-side names) stay unchanged to keep upstream merges cheap.

**Tech Stack:** C++20, CMake ≥ 3.25, MSVC (VS 2022 Build Tools), WebView2 SDK 1.0.4370.26, Inno Setup, GitHub Actions `windows-2022`, PowerShell, Git Bash.

**Spec:** [docs/superpowers/specs/2026-12-06-wsmac-roadmap-design.md](../specs/2026-12-06-wsmac-roadmap-design.md) (phase P0, sections 9 and 10). Reference: [docs/wsm-analysis/WSM-architecture.md](../../wsm-analysis/WSM-architecture.md) section 10 (fork hygiene) and section 9 (TD items).

## Global Constraints

- Upstream: `https://github.com/mxhm11cr/WSM.git`, branch `main`, remote name `upstream`. Origin: `https://github.com/xzZero/WSMac.git`.
- Phase branch: `phase/P0-bootstrap`. Agents push only feature branches (`phase/*`, `feature/*`) and open PRs; never push `main`, tags, or releases. The owner merges PRs to `main`.
- Tools: CMake `H:\Tools\CMake\bin`, GitHub CLI `H:\Tools\GitHubCLI`, VS Build Tools `H:\Tools\VS2022BuildTools` (prepend to `PATH` if a shell does not see them).
- VM disks and runtime storage on `H:` only. One macOS VM running at a time.
- Toolchain installs allowed only for the list in Task A1 (owner approval 2026-12-06). Rust is not approved.
- Keep Apache-2.0 `LICENSE`, `NOTICE`, `THIRD_PARTY_NOTICES.md`, `LICENSES/` intact (P8 owns their content).
- Do not edit `README.md`, `NOTICE`, `THIRD_PARTY_NOTICES.md`, `LICENSES/` in P0 (owned by P8a).
- New externally visible identifiers (exact values):

| Item | WSM value | WSMac value |
|---|---|---|
| Executables | `wsmd.exe`, `WsmManager.exe`, `wsmlaunch.exe`, `wsm.exe` | `wsmacd.exe`, `WsmacManager.exe`, `wsmaclaunch.exe`, `wsmacdbg.exe` |
| HTTP API port | 17421 | 17521 |
| WebDAV port | 17422 | 17522 |
| VNC | `127.0.0.1:15` (TCP 5915) | `127.0.0.1:25` (TCP 5925) |
| SSH default / fallback range | 2222 / 52222-52321 | 2322 / 53222-53321 |
| VM name | `wsm-default` | `wsmac-default` |
| Data root, env var, fallback | `%LOCALAPPDATA%\WSM`, `WSM_ROOT`, `C:\WSM` | `%LOCALAPPDATA%\WSMac`, `WSMAC_ROOT`, `C:\WSMac` |
| Install dir | `%LOCALAPPDATA%\Programs\WSM` | `%LOCALAPPDATA%\Programs\WSMac` |
| SSH key copy dir | `%LOCALAPPDATA%\WSM\ssh\` | `%LOCALAPPDATA%\WSMac\ssh\` |
| Window classes | `WsmNativeManagerWindow`, `WSM.Runtime.Tray`, `WsmSessionWatcher`, `WsmRootlessWindowClass` | `WsmacNativeManagerWindow`, `WSMac.Runtime.Tray`, `WsmacSessionWatcher`, `WsmacRootlessWindowClass` |
| Registry Run value | `HKCU\...\Run\WSM` | `HKCU\...\Run\WSMac` |
| ProgIDs | `WSM.MacDiskImage`, `WSM.MacPackage`, `WSM.MacAppBundle` | `WSMac.MacDiskImage`, `WSMac.MacPackage`, `WSMac.MacAppBundle` |
| AUMID prefix | `WSM.App.` | `WSMac.App.` |
| Start Menu folder | `WSM Apps` | `WSMac Apps` |
| Inno Setup AppId | `{FC777B63-3C0A-4B29-9E05-817D50AA8BA9}` | `{F35671EF-8D87-4244-AB57-4A9C0E15009A}` |
| Inno AppName / output | `WSM` / `WSM-Setup-<ver>` | `WSMac` / `WSMac-Setup-<ver>` |
| Package name | `WSM-<ver>-win64` | `WSMac-<ver>-win64` |
| Updater feed / winget id | `mxhm11cr/WSM`, `mxhm11cr.WSM` | `xzZero/WSMac`, `xzZero.WSMac`; updater disabled in P0 |
| Version | `0.2.5` / `0.1.0` (drift, TD-36) | `0.1.0` everywhere, single source |
| CMake project | `WSM` | `WSMac` |

- `.dmg/.pkg/.app` file associations: registered only when `<root>\runtime\config\file-associations` exists (opt-in; default off).
- Unchanged on purpose: source directories, `wsm::` namespace, CMake target names other than output names, guest user `wsm`, guest paths (`/Library/WSM`, `~/Windows`, `com.wsm.firstlogin`), per-VM socket names.

## Review Focus

1. **WSM installed and running while WSMac starts:** WSMac must not attach to WSM's API, VM, QEMU process, or files. Pinned by Task B6 T2 check and Task B3 hygiene scan.
2. **Leftover WSM identifier in a string built at runtime** (e.g. `L"WSM" + suffix`, JS `localhost:17421`): the scan covers `.cpp/.hpp/.inc/.js/.html/.iss/.ps1/.sh/.json` (Task B3 test).
3. **Existing user's data root:** `WSMAC_ROOT` unset, `%LOCALAPPDATA%\WSM` present → WSMac must not read it (Task B3 `paths` test).
4. **Updater invoked from UI or tray in P0:** must report disabled, never contact GitHub (Task B3 updater test).
5. **Removed routes still referenced by the UI JS** → broken buttons. Task B4 greps `app.js`/`setup.js`/`index.html` for every removed route.

---

## Part A: interactive prerequisites (owner present, run in the owner's session)

### Task A1: Toolchain

**Files:** none in repo. Record results in `docs/roadmap/STATUS.md` in Task B1.

- [ ] **Step 1: Install** (UAC prompts are the owner's to accept)

```bash
winget install --id Microsoft.VisualStudio.2022.BuildTools -e --override "--wait --passive --add Microsoft.VisualStudio.Workload.VCTools --add Microsoft.VisualStudio.Component.Windows11SDK.22621 --includeRecommended"
winget install --id Kitware.CMake -e
winget install --id GitHub.cli -e
```

- [ ] **Step 2: Verify.** In a new shell: `cmake --version` ≥ 3.25; `gh --version` prints; `"C:/Program Files (x86)/Microsoft Visual Studio/Installer/vswhere.exe" -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath` prints a path. Expected: all three succeed.

Inno Setup is installed later (P8). WebView2 SDK is fetched per build by Task B2's script, not installed.

### Task A2: GitHub access (owner)

- [ ] **Step 1:** Owner runs `gh auth login` (GitHub.com, HTTPS, browser).
- [ ] **Step 2:** `gh repo view xzZero/WSMac` — if it fails with "not found", run `gh repo create xzZero/WSMac --private --description "Windows Subsystem for macOS, fork of WSM"`. Private until the alpha legal sign-off (owner makes it public). Expected: `gh repo view xzZero/WSMac` succeeds.

### Task A3: Feasibility gate (spec section 9)

**Files:** results go to `docs/roadmap/reports/P0-feasibility.md` (written in Task B1).

- [ ] **Step 1: Host checks.** `powershell -Command "(Get-CimInstance Win32_ComputerSystem).HypervisorPresent"` → `True`. Owner runs elevated `Get-WindowsOptionalFeature -Online -FeatureName HypervisorPlatform` → `Enabled`. If disabled: owner enables it and reboots; record that.
- [ ] **Step 2: Download** `https://github.com/mxhm11cr/WSM/releases/download/v0.2.6/WSM-Setup-0.2.6.exe` into `H:\Downloads\wsm-0.2.6\` (own empty folder). (2026-12-06: 0.2.5 failed on this host. Its bundled QEMU lacks `qemu-whpx-win10-compat.patch`, so on Windows 10 19045 `whpx_init_vcpu` fails with `hr=80070057`; reproduced with a bare `-accel whpx -m 512 -smp 1` run. Upstream fixed it in 0.2.6, issue #138. Expected SHA-256 `73bf6480ac82cfd4bf2d0f4846e66cf7f0cef5e4c4b8addfc5293d68ee719562`, matched.) Record its SHA-256 (`certutil -hashfile <file> SHA256`) and compare with the digest on the GitHub release page if one is published.
- [ ] **Step 3: Install and set up.** Owner runs the installer, opens WSM, accepts the licences in the wizard (agents never accept licences), chooses runtime storage `H:\WSM-gate` (owner actually used `H:\software\WSM`; WSM appends `WSM-Runtime`). WSL2 and Docker stay running.
- [ ] **Step 4: Watch.** Poll `GET http://127.0.0.1:17421/api/setup/progress` every 60 s; record phase timestamps. Timeout 4 h.
- [ ] **Step 4b: Windows 10 WHPX check.** Before trusting any QEMU build (WSM's or ours), run `qemu-system-x86_64.exe -accel whpx -nodefaults -display none -m 512 -smp 1 -S` for 8 s: it must not print `Failed to create a virtual processor`. The owner's host is Windows 10 19045; this check guards every later phase. Also run it with `-device reims-graphics-pci,romfile=<rom>` added: it must not print `rvg_graphics_device_create`. On the owner's PC the GTX 1050 Ti is refused and the Intel UHD 630 works (TD-52), so the gate VM uses `--gpu 2`.
- [ ] **Step 5: Verify.** Launch Terminal and Calculator from the WSM library; type in Terminal. Record: setup duration, peak RAM (Task Manager), disk use on `H:`, whether app windows appear and accept input.
- [ ] **Step 6: Decide.** Pass = setup completes and one app runs with input. Fail = stop P0, write the failure (logs from `%LOCALAPPDATA%\WSM\logs\`, `provision.log`) to the report and `HUMAN-QUEUE.md`, re-plan per spec section 9. Keep WSM installed afterwards: Task B6 needs it.

---

## Part B: P0 workflow (agents)

### Task B1: Repository and roadmap files

**Files:**
- Create: `docs/roadmap/STATUS.md`, `docs/roadmap/HUMAN-QUEUE.md`, `docs/roadmap/reports/P0-feasibility.md`, `CHANGELOG.md`

- [x] **Step 1: Init and fetch.**

```bash
cd /h/Coding/WSMac
git init -b main
git remote add upstream https://github.com/mxhm11cr/WSM.git
git remote add origin https://github.com/xzZero/WSMac.git
git fetch upstream
```

- [x] **Step 2: Check overlap, then check out.** Compare `git ls-tree -r --name-only upstream/main` with the existing files (`AGENTS.md`, `CLAUDE.md`, `.qodo/`, `docs/wsm-analysis/`, `docs/superpowers/`). Expected: no path in both; if any, stop and write HUMAN-QUEUE. Then, without `--force` (git refuses to overwrite untracked files, a second safety net):

```bash
git checkout -b main upstream/main
git checkout -b phase/P0-bootstrap
```

- [x] **Step 3: Verify** `git status --short` lists only `AGENTS.md`, `CLAUDE.md`, `.qodo/`, `docs/wsm-analysis/`, `docs/superpowers/` as untracked, and `git log --oneline -1` matches upstream HEAD.
- [x] **Step 4: Write** STATUS (table: phase, milestone, state, last tests, links), HUMAN-QUEUE (empty, with entry template: what, why, options, recommendation, date), the feasibility report from Task A3, `CHANGELOG.md` with an `Unreleased` section.
- [x] **Step 5: Commit** `docs: add roadmap, analysis, agent instructions` with all untracked files above. `.qodo/` is excluded unless it contains files (it holds only empty folders: git ignores it).
- [x] **Step 6: Push.** `git push -u origin phase/P0-bootstrap` (agents never push `main`). The PR in Task B6 needs `main` on origin equal to `upstream/main`, and origin is empty: add a HUMAN-QUEUE item asking the owner to run `git push origin upstream/main:refs/heads/main` from `H:\Coding\WSMac` once, and continue with B2–B5. Task B6 checks `git ls-remote origin main` before opening the PR.

### Task B2: Baseline build and tests

**Files:**
- Create: `scripts/fetch-webview2.ps1`
- Test: existing CTest suite

**Interfaces:**
- Produces: `scripts/fetch-webview2.ps1 [-Destination third_party/webview2]`; exits non-zero on hash mismatch.

- [x] **Step 1: Write `scripts/fetch-webview2.ps1`.** Downloads `https://api.nuget.org/v3-flatcontainer/microsoft.web.webview2/1.0.4370.26/microsoft.web.webview2.1.0.4370.26.nupkg`, verifies SHA-256 against a constant `$ExpectedSha256`, extracts to the destination. First run: compute the hash, compare with the NuGet catalog's `packageHash` (SHA-512, base64) for that version, then pin the SHA-256 in the script.
- [x] **Step 2: Build unchanged WSM.** `pwsh scripts/fetch-webview2.ps1; cmake -S . -B build/dev -G "Visual Studio 17 2022" -A x64; cmake --build build/dev --config Release --parallel`. Expected: success, zero errors.
- [x] **Step 3: Test.** `ctest --test-dir build/dev -C Release --output-on-failure -R "^(wsm_app_sync_tests|wsm_child_process_tests|wsm_qmp_input_tests|wsm_qmp_inheritance_tests|wsm_runtime_storage_tests)$"`. Expected: 5/5 pass. Record build time and results in STATUS as the baseline.
- [x] **Step 4: Commit** `build: add pinned WebView2 SDK fetch script`.

### Task B3: Fork hygiene (spec M0.3)

**Files:**
- Create: `tests/fork_hygiene_check.ps1`, `src/wsm-core/include/wsm/product.hpp`, `src/wsm-runtime/include/wsm/version.hpp.in`
- Modify (locations from architecture doc section 10): `CMakeLists.txt`, `src/*/CMakeLists.txt`, `src/wsm-core/include/wsm/paths.hpp`, `src/wsm-runtime/src/wsmd.cpp`, `wsm_app_launcher.cpp`, `wsm_manager_launcher.cpp`, `wsm_cli.cpp`, `runtime_host.cpp`, `provisioner.cpp`, `updater.cpp`, `shell_integration.cpp`, `src/wsm-runtime/include/wsm/{ssh_port,ssh_private_key,tray_icon,webdav_server,window_streamer,updater,version}.hpp`, `src/wsm-compositor/src/compositor.cpp`, `src/wsm-manager/{app.js,setup.js,index.html}`, `packaging/{wsm-setup.iss,build-release.ps1,winget/make-manifests.ps1}`, tests that hard-code these values.
- Test: `tests/fork_hygiene_check.ps1`, new `tests/wsmac_product_tests.cpp`

**Interfaces:**
- Produces in `wsm/product.hpp` (namespace `wsm::product`), every rename reads from here:
  `kApiPort = 17521`, `kWebDavPort = 17522`, `kVncDisplay = 25`, `kSshDefaultPort = 2322`, `kSshRangeFirst = 53222`, `kSshRangeLast = 53321`, `kVmName = "wsmac-default"`, `kRootEnvVar = L"WSMAC_ROOT"`, `kDataDirName = L"WSMac"`, `kFallbackRoot = L"C:\\WSMac"`, `kRunValueName = L"WSMac"`, `kProgIdPrefix = L"WSMac."`, `kAumidPrefix = L"WSMac.App."`, `kStartMenuFolder = L"WSMac Apps"`, window-class constants as in Global Constraints, `kUpdateRepo = L"/repos/xzZero/WSMac/releases/latest"`, `kWingetId = "xzZero.WSMac"`, `kUpdaterEnabled = false`.
- Produces: `wsm::kWsmVersion` generated from `project(WSMac VERSION 0.1.0)` via `configure_file(version.hpp.in ...)`; `.iss` and `build-release.ps1` receive the version from CMake/`-Version` with default read from `CMakeLists.txt`.
- JS reads the port from the page origin (`location.port`) instead of a literal.

- [x] **Step 1: Write the failing hygiene check.** `tests/fork_hygiene_check.ps1` scans `src/`, `packaging/`, `scripts/`, `tests/` (excluding itself) in `*.cpp,*.hpp,*.inc,*.in,*.js,*.html,*.iss,*.ps1,*.sh,*.json,*.txt` for these forbidden patterns: `17421`, `17422`, `5915`, `vnc 127.0.0.1:15`, `wsm-default`, `WSM_ROOT`, `WsmNativeManagerWindow`, `WSM.Runtime.Tray`, `WsmSessionWatcher`, `WsmRootlessWindowClass`, `mxhm11cr`, `FC777B63`, `WSM.App.`, `WSM.Mac`, `WSM Apps`, `\\WSM\\` and `\WSM"` path literals, `wsmd.exe`, `WsmManager.exe`, `wsmlaunch.exe`. Exit 1 with file:line list on any hit. Register it in `tests/CMakeLists.txt` as CTest `fork_hygiene_check` (runs `powershell -NoProfile -File`).
- [x] **Step 2: Run it.** Expected: FAIL with many hits.
- [x] **Step 3: Write `tests/wsmac_product_tests.cpp`** (same CHECK-macro style as `wsm_core_tests.cpp`), CTest `wsmac_product_tests`: `CHECK(wsm::product::kApiPort == 17521)`; `CHECK(std::string(wsm::kWsmVersion) == "0.1.0")`; `CHECK(!wsm::product::kUpdaterEnabled)`; with `WSMAC_ROOT` unset and a temp `%LOCALAPPDATA%` containing `WSM\root.txt`, `wsm::core::resolve_wsm_root()` returns a path ending in `\WSMac` (not `\WSM`); the updater's check function returns the error text `"Updates are disabled in this build."` (the `kUpdaterEnabled` gate is its first statement, so no network call happens).
- [x] **Step 4: Run it.** Expected: compile FAIL (`product.hpp` missing).
- [x] **Step 5: Implement.** Add `product.hpp` and the generated version header; replace every literal from Global Constraints with the constants; rename executable output names via `set_target_properties(... OUTPUT_NAME ...)`; sibling-exe lookups, process-identity checks, `TerminateProcess` image matching, Inno `[Run]`, tray Quit use the new names; file associations gated on `runtime\config\file-associations`; updater returns the disabled error before any network call when `kUpdaterEnabled` is false; UI strings that show "WSM" to the user become "WSMac" (window titles, tray tooltip, wizard and library text). Do not touch guest-side names.
- [x] **Step 6: Run** build + `ctest -R "^(fork_hygiene_check|wsmac_product_tests|wsm_app_sync_tests|wsm_child_process_tests|wsm_qmp_input_tests|wsm_qmp_inheritance_tests|wsm_runtime_storage_tests)$"`. Expected: all pass.
- [x] **Step 7: Commit** in two commits: `refactor: centralise product identifiers` (product.hpp, version) and `feat!: rename externally visible identifiers for WSMac` (the renames).

### Task B4: Dead code removal (TD-03, TD-41, TD-50)

**Files:**
- Delete: `src/wsm-guest-agent/`, `src/wsm-arm64/`, `scripts/provision-guest.ps1`, `src/wsm-runtime/src/guest_bridge.cpp`, `src/wsm-runtime/include/wsm/guest_bridge.hpp`
- Modify: `src/wsm-runtime/src/wsmd.cpp` (routes `/api/provision/*`, `/api/template/save`, `/api/vm/log`, `/api/compositor/test-window`; `legacy_state`, `qemu_log_tail`), `src/wsm-core/src/vm_manager.cpp` + header (start/stop/snapshot/TCP QMP; keep `build_qemu_command` only if `/api/vm/cmdline` or `wsmacdbg vm-cmd` still use it — otherwise delete both), `src/wsm-services/**` (`SharedFolderManager` unused, `WasapiAudioBridge` unfed), CMake lists, `tests/wsm_core_tests.cpp` parts that test deleted code.
- Keep: `src/wsm-proto/include/wsm/protocol.hpp` structs still used by the compositor (verify with grep; delete only unused message types such as `InputText` 0x0124).

- [x] **Step 1: Inventory.** For each item, grep its symbol across `src/`, `tests/`, `src/wsm-manager/*.js|html`. Record "unreferenced" or "referenced by X" in the commit message body. Delete only unreferenced items or those referenced solely by other deleted items.
- [x] **Step 2: Add to `tests/fork_hygiene_check.ps1`** forbidden patterns `/api/provision/`, `/api/template/save`, `GuestBridge`, `provision-guest.ps1`. Run: expected FAIL.
- [x] **Step 3: Delete** the inventory items.
- [x] **Step 4: Run** build + the Task B3 test set. Expected: all pass; hygiene check passes.
- [x] **Step 5: Commit** `chore: remove dead legacy agent, provisioning routes and unused services`.

### Task B5: CI (spec M0.5, TD-49)

**Files:**
- Modify: `.github/workflows/ci.yml`, `tests/CMakeLists.txt:31-43`, `tests/wsm_core_tests.cpp:72-73,179`

- [x] **Step 1:** CI name `WSMac CI`; concurrency group `wsmac-ci-...`; branches `[main, 'phase/**']` for push; WebView2 step calls `scripts/fetch-webview2.ps1`; ctest regex adds `fork_hygiene_check|wsmac_product_tests|wsm_recovery_script_tests`; add a step running `tests/wsm-stage-installer-tests.sh` with Git Bash (`C:\Program Files\Git\bin\bash.exe`, present on `windows-2022`).
- [x] **Step 2:** `tests/CMakeLists.txt`: find bash as `toolchains/msys64/usr/bin/bash.exe` or else `C:/Program Files/Git/bin/bash.exe`; register the bash-based tests when either exists.
- [x] **Step 3:** `wsm_core_tests.cpp`: replace `F:\WSM\cache\tmp\...` with `std::filesystem::temp_directory_path()`. It stays out of CI (needs WHPX and Vulkan); run it locally once and record the result.
- [x] **Step 4: Run locally** the full CI regex and the bash test. Expected: pass.
- [x] **Step 5: Commit** `ci: run hygiene, product and bash tests; pin WebView2 fetch`; push `phase/P0-bootstrap`; watch the run with `gh run watch`. Expected: green. On red: fix (counts as a fix round).

### Task B6: Side-by-side verification (T2) and PR

**Files:** `docs/roadmap/reports/P0.md`, `docs/roadmap/STATUS.md`, `CHANGELOG.md`

- [ ] **Step 1: Package** with the existing script: `pwsh packaging/build-release.ps1 -Version 0.1.0` producing `dist/WSMac-0.1.0-win64` (Inno Setup not installed yet: run the loose build from `dist`, not an installer; installer test moves to P8). If the script needs the reims/QEMU runtime binaries, copy them from the WSM 0.2.6 install created in Task A3 (`%LOCALAPPDATA%\Programs\WSM`) into the package layout the script expects; record the source path and file hashes in the report.
- [ ] **Step 2: Isolation checks, WSM stopped (quit from tray), WSMac started:** `wsmacd.exe` listens on 17521, not 17421 (`netstat -ano`); data root is `%LOCALAPPDATA%\WSMac`; no new values under `HKCU\Software\Classes\.dmg` unless `file-associations` exists; `HKCU\...\Run\WSM` unchanged.
- [ ] **Step 3: WSMac setup** with runtime storage `H:\WSMac-runtime`; owner accepts licences when HUMAN-QUEUE asks (agents never accept licences). Launch Terminal and Calculator; type in Terminal.
- [ ] **Step 4: Coexistence:** quit WSMac; start WSM; WSM launches its app as before (its VM, its port 17421, its data root untouched: compare a file listing hash of `%LOCALAPPDATA%\WSM` and `H:\WSM-gate` before and after). Quit WSM.
- [ ] **Step 5: Report** `docs/roadmap/reports/P0.md`: changes, tests by tier (T0/T1 commands and results, T2 checklist with pass/fail), review findings and outcomes, risks, anything unverified. Update STATUS (P0 done pending merge), CHANGELOG.
- [ ] **Step 6: Commit and PR** `docs: P0 report`; push; `gh pr create --base main --head phase/P0-bootstrap --title "P0: bootstrap the WSMac fork" --body-file docs/roadmap/reports/P0.md` (body ends with the attribution line from the session). Do not merge.
