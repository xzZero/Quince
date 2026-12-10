# P0 Bootstrap Quince: Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Turn `~/Working_2/Quince` (a full-history clone of WSMac) into a public Linux project: it builds with GCC and CMake, runs its portable tests on free GitHub CI, carries WSMac's working method, and has a written go/no-go answer on whether macOS Tahoe boots with reims GPU acceleration on this machine with kernel 7.0.

**Architecture:** Part A is interactive and runs in the owner's session (installs, GitHub, the feasibility gate on real hardware). Part B is agent work on branch `phase/P0-bootstrap`. P0 does not port Windows code. It builds only the files that already compile on Linux, deletes files with no Linux future, and writes a porting map that assigns every other file to P1, P2 or P3. Windows-coupled files that will be ported stay in the tree, unbuilt, until their phase.

**Tech Stack:** C++20, GCC 13.3, CMake 3.28 (Ubuntu 24.04), bash, GitHub Actions `ubuntu-24.04`, `gh`.

**Spec:** [docs/superpowers/specs/2026-12-10-quince-design.md](../specs/2026-12-10-quince-design.md), sections 5, 6, 7 (P0) and 8. Method reference: WSMac's own [P0 plan](2026-12-06-P0-bootstrap.md) and [docs/roadmap/RESTART.md](../../roadmap/RESTART.md).

## Global Constraints

- **Everything stays in `~/Working_2`** (owner, 2026-12-10). Downloads, build trees, test temp files, toolchains, VM disks and the macOS installer all live under `/home/sonny/Working_2`. Dev root: `~/Working_2/.quince-dev` with `tmp/`, `data/`, `config/`, `cache/`, `toolchains/`, `vms/`. Never `/tmp`, never `~/.local`, `~/.config` or `~/.cache` for project files. System packages (`apt`) are the only exception, and only after the owner approves the list in Task A1.
- Tests must not write outside the build tree or `~/Working_2/.quince-dev/tmp`: CTest sets `TMPDIR`, `XDG_DATA_HOME`, `XDG_CONFIG_HOME`, `XDG_CACHE_HOME` and `XDG_RUNTIME_DIR` for every test (Task B4).
- Repo: `github.com/xzZero/Quince`, **public** (owner, 2026-12-10). Remote `origin` = Quince, remote `upstream` = `https://github.com/xzZero/WSMac.git`.
- **No WSMac history and no keys in the public repo** (owner, 2026-12-10). Quince's `main` is an orphan branch whose first commit is WSMac's tree at `c24d37e` with no parents. Upstream fixes come over with `git cherry-pick`, which works across unrelated histories. Never push a branch that contains WSMac commits; `git merge-base origin/main upstream/main` must fail. No private keys, tokens, `.pem`, `id_*` or diagnostics files in any commit.
- **Install ledger** (owner, 2026-12-10): every install, download, build output and VM made for Quince is logged as one line in `~/Working_2/.quince-dev/LEDGER.tsv` (gitignored, never public: it holds local paths), with columns `date\tkind\twhat\twhere\tsize\tremove`. `kind` is one of `apt`, `download`, `toolchain`, `build`, `vm`, `clone`. `remove` is the exact command that undoes it. Log the line in the same step that makes the change. Agents push only `phase/*` and `feature/*` branches and open PRs. Never push `main`, tags or releases. Never merge PRs. Never force-push.
- No Apple credentials and no Apple licence clicks by agents. macOS is downloaded from Apple by `reims-ctl`, never committed.
- Keep `LICENSE`, `NOTICE`, `THIRD_PARTY_NOTICES.md` and `LICENSES/` (Apache-2.0 with WSM and WSMac credit). P0 adds one NOTICE line for Quince and changes nothing else in them.
- Kernel stays at 7.0. No kernel upgrade (owner, 2026-12-10).
- Internal identifiers stay: `src/wsm-*` directory names, the `wsm::` namespace, guest script names. Only externally visible names change (Task B3).
- Externally visible identifiers (exact values, `src/wsm-core/include/wsm/product.hpp`):

| Item | WSMac value | Quince value |
|---|---|---|
| HTTP API port | 17521 | 17621 |
| WebDAV port | 17522 | 17622 |
| SSH default / range | 2322 / 53222-53321 | 2422 / 54222-54321 |
| VM name | `wsmac-default` | `quince-default` |
| Root env var | `WSMAC_ROOT` | `QUINCE_ROOT` |
| Data dir name | `WSMac` | `quince` |
| Daemon / CLI / manager / launcher | `wsmacd.exe`, `wsmac.exe`, `WsmacManager.exe`, `wsmaclaunch.exe` | `quinced`, `quince`, `quince-manager`, `quince-launch` |
| Guest host-key alias | `wsmac-guest` | `quince-guest` |
| Update feed, winget id | `xzZero/WSMac`, `xzZero.WSMac` | removed (no updater) |

## Review Focus

1. **A test that writes to `/tmp` or `$HOME`.** WSMac tests call `std::filesystem::temp_directory_path()` in about 60 places. Expected: every file lands under `TMPDIR` set by CTest. Pinned by `quince_test_sandbox_check` in Task B4.
2. **Secrets or private data in WSMac's history once Quince is public.** Expected: the history scan in Task A2 finds none before the first public push.
3. **A file deleted in P0 that a later phase needs.** Expected: every deleted file is listed in the porting map with reason "no Linux future". Pinned by the map check in Task B2.
4. **CI green while it builds nothing.** Expected: CI fails if the portable test count drops below the P0 baseline. Pinned in Task B5.
5. **The gate counted as passed on a kernel newer than 7.0, or on the full desktop only.** Expected: `P0-feasibility.md` records `uname -r` for every check, and G3/G4 need Metal shown in System Information.

---

## Part A: interactive (owner present)

### Task A1: Toolchain under `~/Working_2`

Already present: GCC 13.3, CMake 3.28.3, git, `gh` (logged in as xzZero), Node 18, QEMU (Ubuntu build, no `reims-graphics-pci`).

- [ ] **Step 1:** Ask the owner to approve this `apt` list (system-wide, the one exception to the Working_2 rule): `ninja-build pkg-config vulkan-tools mesa-vulkan-drivers libglib2.0-dev libpixman-1-dev libslirp-dev libepoxy-dev libudev-dev meson python3-venv`. Record the answer in `docs/roadmap/HUMAN-QUEUE.md`.
- [ ] **Step 2:** Install Rust with `RUSTUP_HOME=~/Working_2/.quince-dev/toolchains/rustup` and `CARGO_HOME=~/Working_2/.quince-dev/toolchains/cargo`, installer run with `--no-modify-path`. Owner approves the download first. Rust is needed to build `reims-ctl`.
- [ ] **Step 3:** Log each package, the rustup download and both toolchain folders in `LEDGER.tsv` (`remove`: `sudo apt purge <pkg>` / `rm -rf <dir>`). Also back-log what this session already did: `gh` and `nodejs` (apt, by the owner), clones `~/Working_2/WSMac` and `~/Working_2/Quince`, and `~/Working_2/.quince-dev/gen`.
- [ ] **Step 4:** Verify: `vulkaninfo --summary` lists both GPUs. `~/Working_2/.quince-dev/toolchains/cargo/bin/cargo --version` prints a version. `ls ~/.cargo ~/.rustup` shows that neither exists.

### Task A2: Public GitHub repo with fresh history (owner approved public, 2026-12-10)

- [ ] **Step 1: Orphan `main`.** `git checkout --orphan main c24d37e && git commit -m "Quince: initial import of WSMac tree at c24d37e (Apache-2.0, history not included)"`. Then rebase the phase branch onto it: `git rebase --onto main c24d37e phase/P0-bootstrap`.
- [ ] **Step 2: Key and secret scan of everything that will be public** (both branches): `git log -p main phase/P0-bootstrap | grep -n -E -i '(BEGIN [A-Z ]*PRIVATE KEY|gh[pousr]_[A-Za-z0-9]{30,}|AKIA[0-9A-Z]{16}|xox[bp]-|password\s*[:=]\s*\S)'` and `git ls-tree -r --name-only phase/P0-bootstrap | grep -i -E '(^|/)(id_[a-z0-9]+|.*\.pem|.*\.key|\.env|.*diagnostics.*)$'`. Expected: no hits, or only test fixtures the owner checks one by one. Any real hit stops this task.
- [ ] **Step 3: No WSMac history.** `git rev-list main phase/P0-bootstrap | grep -c c24d37e` prints `0`, and `git merge-base main upstream/main` fails.
- [ ] **Step 4:** `gh repo create xzZero/Quince --public --source ~/Working_2/Quince --remote origin`, then `git push -u origin main phase/P0-bootstrap` (the one-time `main` push, owner approved).
- [ ] **Step 5:** Verify: `gh repo view xzZero/Quince --json visibility` prints `PUBLIC`, and `gh api repos/xzZero/Quince/commits?sha=main --jq length` prints `1`.

### Task A3: Feasibility gate (spec section 6)

All paths under `~/Working_2/.quince-dev`. Every result goes in `docs/roadmap/reports/P0-feasibility.md` with `uname -r`, the command and its output. Every clone, build output, macOS installer and VM disk gets a `LEDGER.tsv` line.

- [ ] **Step 1 (G1):** Build `reims-ctl` and `reims-util` from `steelbrain/reims-vgpu` at WSMac's pinned rev `3731afd9b13416a24f74ec27a90b3913aef2dcc0` (`reims_contract.hpp`). Clone into `.quince-dev/src/reims-vgpu`, with the target dir under `.quince-dev/cache`. Build a reims-enabled QEMU: try `qemus/qemu-macos`'s recipe first, then WSMac's `scripts/build-qemu-reims.sh` with Linux flags. Pass: `reims-ctl --version` prints `reims-ctl 0.1.0`, and `qemu-system-x86_64 -device help | grep reims-graphics-pci` prints a line.
- [ ] **Step 2 (G2):** `reims-ctl gpus` with `REIMS_CTL_CONFIG_DIR=.quince-dev/config/reims-ctl` and `REIMS_CTL_DATA_DIR=.quince-dev/data/reims-ctl`. Pass: both the HD 630 and the M2200 are listed.
- [ ] **Step 3 (G3):** `reims-ctl create quince-gate --macos tahoe --memory 8192M --cpus 4 --ssh-port 2422`, then `set quince-gate --gpu <HD 630 index>`, then `start`. The owner clicks through Setup Assistant. Pass: System Information shows Metal support on the reims GPU.
- [ ] **Step 4 (G4):** `set quince-gate --gpu <M2200 index>`, restart. Pass as G3. On a failure, record reims' error text, as WSMac M3.6-D did for Pascal.
- [ ] **Step 5 (G5):** Confirm `uname -r` starts with `7.0` for G3 and G4. Record whether `/dev/udmabuf` was used (QEMU log). A pass needing a newer kernel does not count.
- [ ] **Step 6 (G6):** The owner installs Xcode in the guest by hand (HUMAN-QUEUE item). Then `ssh -p 2422 <user>@127.0.0.1 xcodebuild -version`. Pass: it prints a version.
- [ ] **Step 7 (G7):** `xcrun simctl boot "iPhone 17"` (or the first available device), then `open -a Simulator`. Pass: it boots and draws. Record CPU use from `top -l 1`. A fail moves the Simulator to P7 and does not stop P0.
- [ ] **Step 8:** Write the decision line at the top of the report: `GO` (G3 or G4 passed), or `CLI-ONLY` / `STOP` for the owner to pick if both failed.

## Part B: agent work (branch `phase/P0-bootstrap`)

### Task B1: Roadmap files and working method

**Files:**
- Modify: `docs/roadmap/STATUS.md` (replace WSMac rows with a Quince table, same columns: `| Phase | Task | Title | State | Commit | Updated |`, one row per task in this plan)
- Modify: `docs/roadmap/HUMAN-QUEUE.md`, `docs/roadmap/limitation.md` (keep the format, empty the entries, keep a pointer: "WSMac history: see upstream")
- Modify: `docs/roadmap/RESTART.md` (Quince paths; loop script name)
- Create: `docs/roadmap/quince-roadmap-loop.workflow.js` (copy of `wsmac-roadmap-loop.workflow.js`; rewrite `CONTEXT` for this host per spec section 8; `PHASES = ['P0','P1','P2','P3','P4','P7','P8']`)
- Delete: `docs/roadmap/wsmac-roadmap-loop.workflow.js`, `docs/roadmap/reports/*` (WSMac's reports stay in upstream history)
- Modify: `CLAUDE.md` and `AGENTS.md` section 13 only (build: `cmake -S . -B build -G Ninja && cmake --build build && ctest --test-dir build --output-on-failure`; dev root `~/Working_2/.quince-dev`; the Working_2 rule; the ledger rule; the no-history, no-keys rule)
- Modify: `.gitignore` (add `build/`, `.quince-dev/`, `graphify-out/`, `*.pem`, `*.key`, `id_*`, `!*.pub` stays ignored too, `.env`)
- Create: `scripts/quince-cleanup.sh` (reads `~/Working_2/.quince-dev/LEDGER.tsv`, prints each `remove` command newest first; runs them only with `--run` and a typed `yes`; never touches anything outside the ledger)

- [ ] **Step 1:** Make the edits.
- [ ] **Step 2:** Verify `scripts/quince-cleanup.sh` on a fixture ledger under `.quince-dev/tmp`: without `--run` it prints commands in reverse order and changes nothing; with `--run` and `yes` it removes only the fixture paths. Then: `diff <(sed '/^## 13/,$d' CLAUDE.md) <(git show upstream/main:CLAUDE.md | sed '/^## 13/,$d')` prints nothing, and `cmp CLAUDE.md AGENTS.md` succeeds. `node --check docs/roadmap/quince-roadmap-loop.workflow.js` succeeds.
- [ ] **Step 3:** Commit `docs(roadmap): Quince roadmap files and working method`.

### Task B2: Porting map

**Files:**
- Create: `docs/quince-analysis/porting-map.md`
- Create: `scripts/porting-map-check.sh`

The map is a table `| Path | Verdict | Phase | Notes |`, with Verdict in `{builds, port, replace, delete}`. One row per file under `src/`, `tests/`, `scripts/`, `packaging/`, `.github/workflows/`. Starting facts (g++ 13 `-fsyntax-only` probe, 2026-12-10):
- `builds` sources: `gpu_choice.cpp`, `http_message.cpp`, `job_runner.cpp`, `macos_profile.cpp`, `resource_change.cpp`, `setup_assistant.cpp`, `vm_toml.cpp` (in `src/wsm-runtime/src/`).
- `builds` tests: `fake_qemu_img.cpp`, `wsmac_app_quit_tests.cpp`, `wsmac_host_proxy_tests.cpp`, `wsmac_http_message_tests.cpp`, `wsmac_macos_profile_tests.cpp`, `wsmac_port_forward_tests.cpp`, `wsmac_share_mount_tests.cpp`.
- Every other source in `src/wsm-core`, `src/wsm-runtime`, `src/wsmac-cli` fails on `<windows.h>` or `<winsock2.h>`: verdict `port` (P1 for core, control plane and setup; P2 for the CLI; P3 for `window_streamer`, `shell_integration`, `wsm_app_launcher`) or `replace` per spec section 5.2.
- `delete` (no Linux future): `src/wsm-compositor/*`, `src/wsm-services/*`, `src/wsm-runtime/src/updater.cpp` and `include/wsm/updater.hpp`, `include/wsm/tray_icon.hpp`, `src/wsm-runtime/src/wsm_manager_launcher.cpp`, `src/wsm-runtime/wsm.rc`, `src/wsm-runtime/wsmac.manifest`, `packaging/*.ps1`, `packaging/wsm-setup.iss`, `packaging/winget/`, `packaging/patches/qemu-whpx-*.patch`, `packaging/patches/reims-ctl-windows-arm64-tcg.patch`, `packaging/qemu/whpx-wsm.patch`, `scripts/*.ps1`, `scripts/install-msys2-pinned.sh`, `scripts/msys2-clang64.lock`, `tests/t2/*.ps1`, `tests/*.ps1`, `packaging/tests/*`, `.github/workflows/qemu-build.yml`, `.github/workflows/release.yml`, `.github/actions/build-qemu-reims/`, `tests/wsm_fullscreen_tests.cpp`, `tests/wsmac_updater_tests.cpp`.

- [ ] **Step 1:** Write `scripts/porting-map-check.sh <map>`: exit 1 and name each file that exists under the listed trees but has no row, or that has a row with verdict `delete` but still exists after Task B3.
- [ ] **Step 2:** Run it against an empty map. Expected: exit 1, every file listed.
- [ ] **Step 3:** Write the map.
- [ ] **Step 4:** Run the check. Expected: exit 0, except for `delete` rows (checked again after B3).
- [ ] **Step 5:** Add one line to spec section 3: "Only 7 of 44 host sources compile on Linux unchanged (porting map); P1-P3 port the rest." Commit `docs: Quince porting map`.

### Task B3: Remove Windows-only files and rename products

**Files:**
- Delete: every `delete` row of the porting map.
- Modify: `src/wsm-core/include/wsm/product.hpp` (Quince values from Global Constraints; drop `kRunValueName`, `kProgIdPrefix`, `kAumidPrefix*`, `kStartMenuFolder`, window classes, mutex names, `kUpdateRepo`, `kWingetId`, `kUpdaterEnabled`, `kReleaseDownloadPrefix`, `kUpdatePublisher`; keep the rest as `const char*`)
- Modify: `NOTICE` (append: "Quince is a fork of WSMac (github.com/xzZero/WSMac), itself a fork of WSM.")
- Modify: `README.md` (Quince name, Linux host, status pre-alpha, credit lines kept, legal paragraph pointing to `docs/LEGAL.md`)
- Modify: `docs/LEGAL.md` (Linux and Quince per spec section 3; status back to "draft, pending owner review")

- [ ] **Step 1:** Delete the files and make the edits.
- [ ] **Step 2:** Verify: `scripts/porting-map-check.sh docs/quince-analysis/porting-map.md` exits 0. `grep -rn 'xzZero/WSMac\|wsmac-default\|17521' src/wsm-core/include/wsm/product.hpp` prints nothing.
- [ ] **Step 3:** Commit `chore: remove Windows-only code, Quince product identifiers`.

### Task B4: Linux CMake build of the portable core

**Files:**
- Modify: `CMakeLists.txt` (`project(Quince VERSION 0.1.0 LANGUAGES C CXX)`; drop the MSVC block; GCC/Clang `-Wall -Wextra -Werror=return-type`; keep the `json.hpp` SHA-256 pin; `add_subdirectory` only `src/wsm-proto` and `src/wsm-runtime`, then `tests`)
- Modify: `src/wsm-runtime/CMakeLists.txt` (one target: `add_library(quince-core STATIC ...)` with the 7 `builds` sources, include dirs `src/wsm-core/include`, `src/wsm-runtime/include`, the generated `version.hpp`; no executables yet)
- Modify: `tests/CMakeLists.txt` (only the `builds` tests, each linked to `quince-core`; bash tests stay if their scripts have no Windows logic, see the map)
- Create: `tests/quince_test_sandbox_check.cpp`

**Interfaces:**
- Produces: CMake target `quince-core` (static library) that P1 adds ported sources to. Test env vars below.

- [ ] **Step 1: Write the failing test.** `quince_test_sandbox_check.cpp`: `main` asserts `std::filesystem::temp_directory_path()` starts with the value of the `QUINCE_DEV_ROOT` compile definition, and that `getenv("XDG_DATA_HOME")`, `XDG_CONFIG_HOME`, `XDG_CACHE_HOME` and `XDG_RUNTIME_DIR` all start with it. Returns 1 with the offending value printed otherwise.
- [ ] **Step 2:** Configure and run with no env setup: `cmake -S . -B build -G Ninja && cmake --build build && ctest --test-dir build -R sandbox --output-on-failure`. Expected: FAIL, printing `/tmp`.
- [ ] **Step 3:** In `tests/CMakeLists.txt`: `set(QUINCE_DEV_ROOT "$ENV{HOME}/Working_2/.quince-dev" CACHE PATH "...")` (CI overrides it with `-DQUINCE_DEV_ROOT=${{ github.workspace }}/.quince-dev`). Create its `tmp`, `data`, `config`, `cache`, `run` subdirs at configure time (`file(MAKE_DIRECTORY ...)`, `run` with mode 0700). Apply `ENVIRONMENT "TMPDIR=...;XDG_DATA_HOME=...;XDG_CONFIG_HOME=...;XDG_CACHE_HOME=...;XDG_RUNTIME_DIR=..."` to **every** test with one `set_tests_properties` call over the `TESTS` directory property.
- [ ] **Step 4:** Run all tests: `ctest --test-dir build --output-on-failure`. Expected: all pass. Fix compile errors in `builds` files with the smallest change. A file that needs more than a few lines moves to `port` in the map instead.
- [ ] **Step 5:** Verify nothing escaped: `find /tmp ~/.local ~/.config ~/.cache -newer build/CMakeCache.txt -user $USER 2>/dev/null | grep -v -E 'Claude|claude'` prints nothing that came from a test.
- [ ] **Step 6:** Record the passing test count N in `docs/roadmap/STATUS.md` (B4 row) and commit `build: Linux CMake build of quince-core and portable tests`.

### Task B5: CI on GitHub Actions

**Files:**
- Modify: `.github/workflows/ci.yml` (one job on `ubuntu-24.04`: checkout, `apt-get install ninja-build`, configure with `-DQUINCE_DEV_ROOT=${{ github.workspace }}/.quince-dev`, build, `ctest --output-on-failure`; then fail if `ctest -N | grep -c 'Test #'` is below N from Task B4)
- Modify: `.github/dependabot.yml` (actions only), `.github/CODEOWNERS` (owner unchanged)

- [ ] **Step 1:** Write the workflow.
- [ ] **Step 2:** Push the branch, then `gh run watch` on the run. Expected: success, with the test count line printed.
- [ ] **Step 3:** Commit `ci: Linux build and tests on ubuntu-24.04`.

### Task B6: Graphify, phase review and PR

- [ ] **Step 1:** If the Graphify server is signed in (`/mcp`), build the repo graph into `graphify-out/` (gitignored). Otherwise add a HUMAN-QUEUE item, "sign in to graphify", and skip.
- [ ] **Step 2:** One review of the whole branch (`superpowers:requesting-code-review`), with these focus points: Review Focus 1-5, the porting map against `git ls-files`, and no file written outside `~/Working_2`.
- [ ] **Step 3:** Fix the findings, one commit each.
- [ ] **Step 4:** Write `docs/roadmap/reports/P0.md` (what passed, the test count, the gate decision from A3, open limitations as `L-0nn` rows in `limitation.md`).
- [ ] **Step 5:** `gh pr create --base main --head phase/P0-bootstrap`, with a body ending in `🤖 Generated with [Claude Code](https://claude.com/claude-code)`. Set every P0 row in `STATUS.md` to `done` with its commit hash.
