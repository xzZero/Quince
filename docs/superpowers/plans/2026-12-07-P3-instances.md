# P3 Instances and macOS versions: Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** WSMac runs more than one macOS instance (one at a time), installs macOS headlessly with `wsmac --install`, builds `reims-ctl`, `reims-util` and QEMU from pinned source, survives the setup failures seen in P0 (dropped Recovery keystrokes, a refused GPU), and ships the NVIDIA Pascal fix so the GTX 1050 Ti works without `--gpu 2`.

**Architecture:** A `VmPaths` value type replaces every hard-coded `wsmac-default` path. `wsmacd` keeps one `RuntimeHost` and one `Provisioner`; both switch instance only while no VM runs. Instances are the VMs in WSMac's own reims-ctl registry; the default instance is named in one file. All reims-ctl command lines come from one argv builder that also merges `--extra-args`. Setup delivers the installer-staging script on the existing virtual FAT stick instead of typing it, confirms each typed command was parsed, and fails on a stalled copy instead of waiting 2 h. A per-version profile table holds what differs between Sonoma, Sequoia and Tahoe. The CLI verbs (`--install`, `-l -v`, `--set-default`, `--unregister`, `--list --online`, `--export`, `--import`, `--import-in-place`) are HTTP clients of new wsmacd routes, run as P1 jobs.

**Tech Stack:** C++20, CMake ≥ 3.25, MSVC (VS 2022 Build Tools), nlohmann/json 3.12.0 (vendored by P1), Win32, PowerShell, Git Bash. Native builds: MSYS2 CLANG64 at `H:\Tools\msys64` and Rust stable 1.100.1 at `H:\Tools\Rust` (both owner-approved 2026-12-07), target `x86_64-pc-windows-gnullvm`. Guest: macOS Recovery `/bin/sh` and bash 3.2.

**Spec:** [docs/superpowers/specs/2026-12-06-wsmac-roadmap-design.md](../specs/2026-12-06-wsmac-roadmap-design.md): phase P3 (M3.1 to M3.6 and the AC), sections 3 (Toolchain), 4.6, 7, 9 and 10. TD details: [docs/wsm-analysis/WSM-architecture.md](../../wsm-analysis/WSM-architecture.md) sections 7, 9 and 11.3. Limits: [docs/roadmap/limitation.md](../../roadmap/limitation.md) L-01, L-03, L-14, L-18. M3.6 evidence: `docs/roadmap/reports/P3-nvidia-diagnosis.md`, `P3-nvidia-build.md`, `P3-nvidia-upstream.md` on branch `phase/P3-nvidia`.

**Baseline.** This plan assumes P0, P1 and P2 are merged into `main`, and builds on `phase/P3-nvidia` (merged in Task S0). Names used below were read on 2026-12-07 from `origin/phase/P1-security` `0b540c5` and `origin/phase/P2-cli`: `run_reims`/`reims_timeout` (`wsm/reims_runner.hpp`), `CancelToken`, `JobRunner::start(kind, work, serial)` (`wsm/job_runner.hpp`), `ApiRouter`/`Route` (`wsm/api_router.hpp`), `register_wsmd_routes`/`WsmdContext` (`wsm/wsmd_routes.hpp`), `load_shares`/`effective_shares`/`default_share_folder` (`wsm/share_policy.hpp`), `payload_extra_args` (`provisioner.cpp`), `recovery_script_transfer` (`wsm/recovery_script.hpp`), `wsmac::parse_args`/`Options`/`Verb` (`src/wsmac-cli/include/wsmac/cli.hpp`). If S0 finds a name changed, use the real one and note it in the report. Line numbers are not given; locate code by symbol.

**Task order.** S0, M3.6-F Steps 1-4 (Step 5 after R3), I1, I2, I3, B1, B2, R1, R2, R3, V1, H1, H2, L1, L2, then the T2 runs that need the CLI verbs (H2, V2, L2), then Z1. Tasks that touch the same file (`provisioner.cpp`, `wsmd_routes.cpp`, `cli_args.cpp`) run one after another, never in parallel worktrees.

## Global Constraints

- Branch `phase/P3-instances`, worktree `H:\Coding\WSMac-P3`. Agents push only `phase/*` and `feature/*` branches. Never push `main` or tags. Never force-push. The owner merges.
- Tools: CMake `H:/Tools/CMake/bin`, GitHub CLI `H:/Tools/GitHubCLI`, VS Build Tools `H:/Tools/VS2022BuildTools`, MSYS2 `H:/Tools/msys64`, Rust `H:/Tools/Rust` (`RUSTUP_HOME=H:\Tools\Rust\rustup`, `CARGO_HOME=H:\Tools\Rust\cargo`). No other toolchain without owner approval.
- Build and test (worktree root):
  - Configure: `H:/Tools/CMake/bin/cmake.exe -S . -B build/dev -G "Visual Studio 17 2022" -A x64`
  - Build: `H:/Tools/CMake/bin/cmake.exe --build build/dev --config Release --parallel 2`
  - Test: `H:/Tools/CMake/bin/ctest.exe --test-dir build/dev -C Release --output-on-failure`
  - Native (QEMU, reims-ctl, reims-util): `powershell -File scripts\build-qemu-reims.ps1` (Task B1 adds `-Parts`).
- **CPU load and T2 do not mix (L-18).** Setup types keystrokes into the VM; host load drops them. Never run a build, `cargo`, `ninja` or a parallel test while a T2 step drives setup or Recovery. Builds use at most 2 jobs.
- **One VM at a time** (16 GB host, about 5 GB per VM, spec section 9). wsmacd refuses to start or set up an instance while another runs: 409 `{"ok":false,"error":"Stop <name> first: only one macOS runs at a time."}`.
- **Share policy (owner, 2026-12-07).** Every instance sees only `default_share_folder(root)` (`H:\WSMac-share` on this host) plus shares the user added. Never C: or any drive root unless the user opted in. The share list (`runtime\config\shares`) is global and applies to whichever instance runs. Import, export and new instances never add shares.
- Instance names: `^[a-z0-9][a-z0-9-]{0,31}$` (lower case, because Windows paths ignore case; 32 chars keeps P1's socket paths under the AF_UNIX limit). The default instance stays `wsm::product::kVmName` (`wsmac-default`).
- Default instance keeps its P0 file locations (`runtime\config\runtime-ready.json`, `runtime\config\guest\`). Other instances use `runtime\config\instances\<name>\`. No migration of existing files.
- macOS slugs as reims-util names them: `tahoe`, `sequoia`, `sonoma`. Anything else: exit 4 / 400 `Unknown or unsupported macOS version: <v>.`
- Pins (from `scripts/build-qemu-reims.sh` on `phase/P3-nvidia`): reims-vgpu `3731afd9b13416a24f74ec27a90b3913aef2dcc0`, qemu-reims-vgpu `4571bc5fecb039e8cfd6837e077810fbe074e11b`, metal2vulkan `0b0ac58eb0f69ed3b37007fbdf3b135a46f90699`, reims-util `7867384c0ab703b4c6aae36cbbb1a35fcffc8321` (reims-ctl's `reims_util::REV`).
- Identifiers come from `wsm/product.hpp`. `tests/fork_hygiene_check.ps1` gains one rule in Task I3: no `"wsmac-default"` literal and no `runtime-ready.json` literal outside `product.hpp` and `vm_paths.*`.
- New tests: one executable per task, `wsmac_<area>_tests`, P1's `CHECK` style, registered in `tests/CMakeLists.txt` (CI already runs `wsmac_.*`). Each task ends with the full ctest passing.
- Packaging files (`packaging/`, `THIRD_PARTY_NOTICES.md`, `LICENSES/`) are P8a's (spec section 9). P3 edits them only in Task M3.6-F, and only after P8a is merged into `main`.
- Test tiers (spec 7.3). **T2** steps need the real VM on the owner's PC, on `H:`, one VM at a time, and are marked **T2** below. A result that only reached T1 is reported as "not verified on a real VM".
- Upstream posts (the metal2vulkan issue draft) stay drafts until the owner asks.

## Review Focus

1. **`--version` means two things.** `wsmac --version` prints WSMac's version; `wsmac --install --version sonoma` names macOS. Pinned in Task H2 (`version_verb_vs_install_option`).
2. **Upgrading the P0/P1 test install.** It has `wsmac-default` with files in the legacy places and a VM pinned with `--gpu 2`. After P3 it must start unchanged, be listed as the default instance, and keep its GPU choice. Pinned in Task I1 (`default_instance_legacy_paths`), Task I3 T2 and Task M3.6-F.
3. **A second instance while the first runs.** Start, setup, import or unregister of instance B while A runs must answer 409 and touch nothing. Pinned in Task I3 (`second_instance_refused_while_running`) and Task L2.
4. **Unregister of the instance that is running, or the default one.** Running: 409, files kept. Default: allowed only when it is the last instance or after `--set-default` moved the default; otherwise 409 `Set another default first.` Pinned in Task L2.
5. **Recovery Terminal stuck at a `>` continuation prompt.** A typed command that lost a quote must be detected within 60 s, cleared with Ctrl+C and retyped once, never left for 2 h. Pinned in Task R1 (`ack_missing_means_retype`).

---

### Task S0: Phase start: merge P0, P1, P2 and `phase/P3-nvidia`

**Files:** `docs/roadmap/STATUS.md`

- [ ] **Step 1: Check merges.** `git fetch origin upstream`, then for each of `phase/P0-bootstrap phase/P1-security phase/P2-cli`: `git merge-base --is-ancestor origin/<b> origin/main && echo merged`. Any not merged: HUMAN-QUEUE entry "P3 waits for the <b> merge", stop.
- [ ] **Step 2: Merge** `git merge --no-ff origin/main`, `git merge --no-ff upstream/main` (spec section 9), then `git merge --no-ff origin/phase/P3-nvidia`. Resolve `docs/roadmap/STATUS.md` by keeping every row (the P3 rows from this branch, with M3.6-D and M3.6-F notes from `phase/P3-nvidia`).
- [ ] **Step 3: Find the P0 Cmd+R fix.** `git log origin/main --oneline -i --grep "cmd+r\|recovery boot"`. Record the commit in the R1 STATUS note. If none exists, R1 Step 1 adds the Cmd+R retry work to its own scope (see R1).
- [ ] **Step 4: Check names** listed under Baseline: `git grep -n "run_reims\|JobRunner::start\|payload_extra_args\|parse_args" -- src`. Note differences in the STATUS row.
- [ ] **Step 5: Build and test.** Configure, build, full ctest. Expected: all pass.
- [ ] **Step 6: Commit** `chore(P3): merge main, upstream and phase/P3-nvidia` and push.

---

## M3.6: NVIDIA Pascal support (required)

### Task M3.6-F: Finish the Pascal fix: guest test, ship, drop `--gpu 2` (TD-52, L-01)

M3.6-D (diagnosis, `28c64c2`) and the patch plus rebuild (`c2b8907`, `c76976b`) are done on `phase/P3-nvidia`. This task closes the rest.

**Files:**
- Modify (after P8a is merged): `packaging/build-release.ps1` (QEMU source folder defaults to `build\qemu-reims`; its existing `--strip-debug` step stays the strip), `packaging/patches/QEMU-SOURCES.txt` (add `metal2vulkan-pascal.patch` after `metal2vulkan-vk-incomplete.patch`), `THIRD_PARTY_NOTICES.md` (QEMU 11.1.90 with the exact three revisions and patch list), `packaging/make-source-bundle.ps1` (bundle includes `metal2vulkan-pascal.patch`)
- Modify: `docs/roadmap/limitation.md` (L-01 to Resolved), `docs/roadmap/HUMAN-QUEUE.md` (remove the `--gpu 2` instruction), `docs/roadmap/reports/P3-nvidia-build.md` (guest test result)
- Test: `packaging/tests/packaging-tests.ps1` (P8a's) gains one case

- [ ] **Step 1: Packaging test first.** Add a case to `packaging-tests.ps1`: `QEMU-SOURCES.txt` lists `metal2vulkan-pascal.patch`, and the patch file named there exists with the SHA-256 recorded in `QEMU-SOURCES.txt`. Run `powershell -File packaging\tests\packaging-tests.ps1`. Expected: FAIL on the missing entry.
- [ ] **Step 2: Update** `QEMU-SOURCES.txt`, `THIRD_PARTY_NOTICES.md`, `make-source-bundle.ps1`, `build-release.ps1` per Files. Rerun the packaging tests. Expected: PASS.
- [ ] **Step 3: Stage** `packaging\build-release.ps1` into a fresh stage folder (never one that ran setup, L-13). Check: staged `qemu-system-x86_64.exe` has no `.debug_*` section (`H:/Tools/msys64/clang64/bin/llvm-objdump -h`), and its SHA-256 differs from `build\qemu-reims\SHA256SUMS` only because of the strip. Record size (expect about 63 MB, as WSM 0.2.6).
- [ ] **Step 4: T2: guest test on the GTX 1050 Ti.** Fresh instance or the existing one with `reims-ctl set <vm> --gpu auto` (use the value `reims-ctl set --help` lists for "no pin"; record it). `wsmacd` stopped while changing it. Boot; Terminal, Calculator and Safari open and draw; `qemu.log` has no `rvg_graphics_device_create` and names `NVIDIA GeForce GTX 1050 Ti`; in the guest `system_profiler SPDisplaysDataType` shows Metal support. Also open one app that uses quad operations heavily if any refuse: record `SubgroupOperations` refusals from `qemu.log` as a known limit, not a failure.
- [ ] **Step 5: T2: full setup on NVIDIA** with no manual GPU step (run after Task R3 is in, so a refusal falls back instead of failing). Expected: setup completes.
- [ ] **Step 6: Docs.** Move L-01 to Resolved with the commit. Remove the `--gpu 2` text from HUMAN-QUEUE. If Step 4 fails, keep L-01 open with the exact failure and leave the R3 fallback as the shipped behaviour (spec: "unsupported, proven" path).
- [ ] **Step 7: Commit** `build(P3): ship QEMU with the Pascal fix; GTX 1050 Ti verified (TD-52, L-01)`.

**Ship gate (owner, 2026-12-08: "make sure it will be shipped in the binary at the end").** The Pascal fix must be in every shipped QEMU, enforced by a gate rather than a note. These steps belong to M3.6-F, run before Step 7, and block the P3 PR:

- [ ] **Step G1: Pin.** `packaging/qemu-manifest.json` records the approved patched build: source revisions reims-vgpu `3731afd9b13416a24f74ec27a90b3913aef2dcc0`, metal2vulkan `0b0ac58eb0f69ed3b37007fbdf3b135a46f90699` and qemu-reims-vgpu `4571bc5fecb039e8cfd6837e077810fbe074e11b`; the full ordered patch list, including `metal2vulkan-pascal.patch`; and the SHA-256 of the stripped `qemu-system-x86_64.exe` from Step 3.
- [ ] **Step G2: Package gate, test first.** Add a case to `packaging/tests/packaging-tests.ps1`: packaging WSM's unpatched QEMU (SHA-256 starting `ae59363d`) must fail, as must a `QEMU-SOURCES.txt` that does not list `metal2vulkan-pascal.patch` as applied. Run it and see it FAIL. Then make `packaging/build-release.ps1` refuse to package any `qemu-system-x86_64.exe` whose SHA-256 differs from the manifest, or any `QEMU-SOURCES.txt` without the Pascal patch. Expected: PASS.
- [ ] **Step G3: Release workflow.** `release.yml` (owned by P8a) builds QEMU with the manifest's patch set, or fetches the pinned artifact, then runs the same gate. P3 records this as the P8a STATUS row "release.yml runs the QEMU manifest gate"; P3 does not edit `release.yml`.
- [ ] **Step G4: Guest test per release.** The release checklist repeats Step 4 (T2, GTX 1050 Ti) for every release candidate.
- [ ] **Step G5: Notices.** `THIRD_PARTY_NOTICES.md` and the GPL source bundle (`make-source-bundle.ps1`) include `metal2vulkan-pascal.patch` (Steps 1-2 already require it; the G2 gate checks `QEMU-SOURCES.txt`).

Closes: L-01, TD-52 (with R3). The upstream post (`P3-nvidia-upstream.md`) stays a draft.

---

## M3.1: Instances

### Task I1: `VmPaths` value type (TD-16)

**Files:**
- Create: `src/wsm-runtime/include/wsm/vm_paths.hpp`, `src/wsm-runtime/src/vm_paths.cpp`
- Modify: `src/wsm-runtime/CMakeLists.txt`
- Test: `tests/wsmac_vm_paths_tests.cpp`

**Interfaces:**
- Produces (namespace `wsm::runtime`):
  - `bool valid_instance_name(std::string_view name);` per Global Constraints.
  - `struct VmPaths { std::filesystem::path root; std::string name; std::filesystem::path vm_dir() const; std::filesystem::path vm_toml() const; std::filesystem::path qmp_sock() const; std::filesystem::path config_dir() const; std::filesystem::path ready_marker() const; std::filesystem::path setup_running() const; std::filesystem::path guest_dir() const; bool is_default() const; };`
  - `std::optional<VmPaths> vm_paths(const std::filesystem::path& root, std::string_view name);` `nullopt` for an invalid name.
  - `vm_dir()` = `<root>\runtime\reims-ctl\vms\<name>`. For the default instance `config_dir()` = `<root>\runtime\config`; otherwise `<root>\runtime\config\instances\<name>`. `ready_marker()` = `config_dir()\runtime-ready.json`, `setup_running()` = `config_dir()\setup-running`, `guest_dir()` = `config_dir()\guest`.
  - `std::string default_instance(const std::filesystem::path& root);` reads `runtime\config\default-instance` (one line); missing, empty or invalid gives `kVmName`.
  - `bool set_default_instance(const std::filesystem::path& root, std::string_view name, std::string& err);` temp file plus `MoveFileExW(REPLACE_EXISTING|WRITE_THROUGH)`.

- [ ] **Step 1: Failing test** `wsmac_vm_paths_tests`:

```cpp
CHECK(valid_instance_name("wsmac-default") && valid_instance_name("sonoma-2"));
CHECK(!valid_instance_name("") && !valid_instance_name("Sonoma") && !valid_instance_name("-a") && !valid_instance_name("a/b")
      && !valid_instance_name("..") && !valid_instance_name(std::string(33, 'a')));
auto d = *vm_paths(root, "wsmac-default");                                     // default_instance_legacy_paths
CHECK(d.is_default() && d.ready_marker() == root / "runtime/config/runtime-ready.json" && d.guest_dir() == root / "runtime/config/guest");
auto s = *vm_paths(root, "sonoma");
CHECK(s.ready_marker() == root / "runtime/config/instances/sonoma/runtime-ready.json");
CHECK(s.vm_toml() == root / "runtime/reims-ctl/vms/sonoma/vm.toml");
CHECK(!vm_paths(root, "Bad"));
CHECK(default_instance(root) == "wsmac-default");
std::string err; CHECK(set_default_instance(root, "sonoma", err) && default_instance(root) == "sonoma");
CHECK(!set_default_instance(root, "Bad", err));
```

- [ ] **Step 2: Run** build. Expected: FAIL, `Cannot open include file: 'wsm/vm_paths.hpp'`.
- [ ] **Step 3: Implement** per Interfaces.
- [ ] **Step 4: Run** the test, then full ctest. Expected: PASS.
- [ ] **Step 5: Commit** `feat(instances): VmPaths value type (TD-16)`.

### Task I2: One `vm.toml` reader; installer chosen by name (TD-39)

**Files:**
- Create: `src/wsm-runtime/include/wsm/vm_toml.hpp`, `src/wsm-runtime/src/vm_toml.cpp`
- Modify: `src/wsm-runtime/src/runtime_host.cpp` (`resources`), `src/wsm-runtime/include/wsm/ssh_port.hpp` (`runtime_ssh_port` reads through `read_vm_toml`), `src/wsm-runtime/src/wsmd_routes.cpp` (the route that parsed `runtime_size`), `src/wsm-runtime/src/provisioner.cpp` (`plan()` installer loop)
- Test: `tests/wsmac_vm_toml_tests.cpp`, fixture `tests/fixtures/vm.toml` (copy of the owner's `runtime\reims-ctl\vms\wsmac-default\vm.toml` with paths replaced by `X:\\vm`)

**Interfaces:**
- Produces: `struct VmToml { int cpus = 4; uint64_t memory_mib = 5120; int ssh_port = 0; std::string gpu; std::string macos; };` and `std::optional<VmToml> read_vm_toml(const std::filesystem::path& file);` (`nullopt` if missing or unreadable). `memory` accepts reims-ctl's forms (`"8192M"`, `"8G"`, plain MiB integer). One set of defaults: 4 CPUs, 5120 MiB.
- Produces: `std::optional<std::filesystem::path> pick_installer(const std::vector<std::filesystem::path>& images, std::string_view macos_slug);` picks the image whose file name contains `-<slug>-` (case-insensitive; reims-util names them `macOS-<slug>-...-offline-installer.img`; check one real name first and adjust the pattern), newest by write time when several match; never "last entry wins".

- [ ] **Step 1: Failing test:** the fixture gives the owner's cpus, memory and ssh port; a file with `memory = "8G"` gives 8192; a missing file gives `nullopt`; two images `macOS-tahoe-…img`, `macOS-sonoma-…img` with slug `sonoma` pick the Sonoma one regardless of order; slug `sequoia` gives `nullopt`.
- [ ] **Step 2: Run.** Expected: build FAIL (missing header).
- [ ] **Step 3: Implement**, switch the three readers and `plan()`.
- [ ] **Step 4: Run** full ctest. Expected: all pass (including P1's routes tests for resources).
- [ ] **Step 5: Commit** `refactor(vm): one vm.toml reader, installer chosen by macOS name (TD-39)`.

### Task I3: Instances through Provisioner, RuntimeHost and wsmacd (TD-16)

**Files:**
- Modify: `src/wsm-runtime/include/wsm/provisioner.hpp`, `src/wsm-runtime/src/provisioner.cpp` (`vm_dir_` and every `"wsmac-default"` / `runtime-ready.json` literal, `step_finish` JSON, `reims("create wsmac-default"…)`, `reims("eject wsmac-default")`), `src/wsm-runtime/include/wsm/runtime_host.hpp`, `src/wsm-runtime/src/runtime_host.cpp`, `src/wsm-runtime/src/wsmd_routes.cpp`, `src/wsm-runtime/src/wsmd.cpp` (startup picks `default_instance(root)`), `src/wsm-runtime/src/window_streamer.cpp` (ready-marker checks), `src/wsm-runtime/include/wsm/ssh_private_key.hpp`, `src/wsm-runtime/src/runtime_password.cpp` (guest dir from `VmPaths::guest_dir()`), `src/wsm-runtime/include/wsm/reims_registry.hpp`, `tests/fork_hygiene_check.ps1`
- Test: extend `tests/wsmac_wsmd_routes_tests.cpp`

**Interfaces:**
- Consumes: `VmPaths`, `vm_paths`, `default_instance` (I1); `read_vm_toml` (I2).
- Produces:
  - `bool RuntimeHost::select(const VmPaths& vm, std::string& err);` and `bool Provisioner::select(const VmPaths& vm, std::string& err);` Both refuse (`err` = the one-VM 409 text) unless the current instance is Off or NotInstalled and setup is idle. `const VmPaths& current() const;`
  - `RuntimeHost::status()` reports the selected instance; a `qemu.pid` alive in any other instance's dir counts as "another VM runs" (`std::optional<std::string> running_instance(root)` free function in `vm_paths.hpp`, scanning `vms\*\qemu.pid`).
  - `WsmdContext` gains `std::string active_instance()`. Responses of `/api/vm/status` and `/api/setup/progress` gain `"instance":"<name>"`.
  - The existing `/api/setup/repair` `vm` field validates with `valid_instance_name`.

- [ ] **Step 1: Failing tests** (temp root, fake reims-ctl): create two fake vm dirs `wsmac-default` and `sonoma` with `vm.toml`; write a `qemu.pid` holding the test process's own pid into `wsmac-default`. `second_instance_refused_while_running`: `runtime.select(sonoma)` returns false with the one-VM text. Remove the pid file: `select` succeeds and `GET /api/vm/status` shows `"instance":"sonoma"`. Hygiene: `fork_hygiene_check.ps1` fails on a temp file under `src/` containing `"wsmac-default"` outside the allowed files.
- [ ] **Step 2: Run.** Expected: build FAIL (`select` undeclared).
- [ ] **Step 3: Implement.** Replace every literal; `git grep -n "wsmac-default\|runtime-ready.json" -- src` must list only `product.hpp` and `vm_paths.*`.
- [ ] **Step 4: Run** full ctest and `tests/fork_hygiene_check.ps1`. Expected: all pass.
- [ ] **Step 5: Commit** `feat(instances): runtime, setup and API follow the selected instance (TD-16)`.

**T2:** the owner's existing `wsmac-default` (from P0/P1) starts, an app launches, `~/Windows/WSMac-share` is there and no C: share appears. Nothing under `runtime\config` moved.

---

## M3.2: reims-ctl from pinned source

### Task B1: Build reims-ctl and reims-util from pinned source (TD-07, TD-08)

**Files:**
- Modify: `scripts/build-qemu-reims.sh` (new parts `ctl` and `util`), `scripts/build-qemu-reims.ps1` (`-Parts qemu,ctl,util`, default all), `.gitignore` if needed
- Delete: `scripts/build-reims-vgpu.ps1` (WSM's builder: unpinned checkout, rustup downloaded without a hash, TD-08)
- Create: `scripts/reims-pins.env` (`REIMS_REV=`, `QEMU_REV=`, `M2V_REV=`, `UTIL_REV=`, one per line; the script sources it instead of its own constants), `src/wsm-runtime/include/wsm/reims_contract.hpp` (`inline constexpr const char* kReimsRev = "<REIMS_REV>";`; B2 adds the version line)
- Test: `tests/reims_pins_check.ps1` (registered like `fork_hygiene_check`)

**Interfaces:**
- Produces: `build\qemu-reims\bin\reims-ctl.exe` and `reims-util.exe` beside QEMU, and all five in `build\qemu-reims\SHA256SUMS`.
  - `ctl`: `cargo install --locked --path crates/reims-ctl --root <OUT> --target x86_64-pc-windows-gnullvm` from the pinned, patched reims-vgpu checkout, with an empty `CARGO_TARGET_DIR` under `build/` (reims_util.rs notes cargo reuses stale binaries across commits).
  - `util`: `cargo install --locked --git https://github.com/steelbrain/reims-util --rev $UTIL_REV --root <OUT> …`. The script fails if `UTIL_REV` differs from `REV` in `crates/reims-ctl/src/reims_util.rs` of the checkout.
  - "Reproducible" here means: same pinned sources, same patches, recorded output hashes. A second build that gives different hashes is recorded in the report, not a failure (decision; bit-identical Rust and clang builds are not a P3 goal).
- `reims_pins_check.ps1` fails when `reims-pins.env` and `wsm/reims_contract.hpp` disagree on `REIMS_REV`, or when any revision is not 40 hex chars.

- [ ] **Step 1: Failing check:** write `reims_pins_check.ps1`; run it. Expected: FAIL, `reims-pins.env` missing.
- [ ] **Step 2: Implement** the pins file and the two parts.
- [ ] **Step 3: Build** `powershell -File scripts\build-qemu-reims.ps1 -Parts ctl,util` (not during T2). Expected: both exes present, `reims-ctl.exe --version` and `reims-util.exe --help` exit 0. Record both outputs and the hashes in `docs/roadmap/reports/P3.md`.
- [ ] **Step 4: Compare** with the WSM 0.2.6 binaries in use: `reims-ctl.exe --version` of both. Record differences.
- [ ] **Step 5: Run** `reims_pins_check.ps1` and full ctest. Expected: PASS.
- [ ] **Step 6: Commit** `build(P3): reims-ctl and reims-util from pinned source with hashes (TD-07, TD-08)`.

### Task B2: reims-ctl contract, one argv builder, version check (TD-07)

**Files:**
- Create: `docs/reims-ctl-contract.md`, `src/wsm-runtime/include/wsm/reims_args.hpp`, `src/wsm-runtime/src/reims_args.cpp`
- Modify: `tests/fake_reims_ctl.cpp` (`--version` prints a fixed line; `list --json` prints a fixture; `gpus` prints a fixture), `src/wsm-runtime/src/provisioner.cpp`, `src/wsm-runtime/src/runtime_host.cpp` (every hand-built reims-ctl argument string), `src/wsm-runtime/src/wsmd.cpp` (version check at startup), `src/wsm-runtime/src/wsmd_routes.cpp` (`/api/health` gains `reims_ctl`)
- Test: `tests/wsmac_reims_args_tests.cpp`

**Interfaces:**
- `reims_contract.hpp` (from B1) gains `inline constexpr const char* kReimsCtlVersion = "<exact --version line from B1 Step 3>";`
- `docs/reims-ctl-contract.md`: each verb WSMac calls (`create`, `start`, `stop`, `set`, `eject`, `delete`, `list --json`, `gpus`, `--version`) with the flags used, exit codes, output WSMac parses, `REIMS_CTL_CONFIG_DIR`/`XDG_*` use, and the registry file `vms.toml` (`[[vm]] name, dir`) that Task L2 writes. Cite `crates/reims-ctl/src/cli.rs` and `vm.rs` at `kReimsRev`.
- `reims_args.hpp` (namespace `wsm::runtime`):
  - `struct ExtraArgs { bool install_io = false; std::filesystem::path payload_dir; std::vector<std::string> sockets; };`
  - `std::string extra_args_value(const ExtraArgs& e);` joins the install IO options (today's `-set drive.disk.l2-cache-size=32M -set drive.disk.cache.no-flush=on`), `payload_extra_args(payload_dir)` and `wsmac_qemu_extra_args(sockets)` into one string. `--extra-args` replaces the whole string, so every caller goes through this.
  - `std::string create_args(const VmPaths&, std::string_view macos_slug, const std::optional<std::filesystem::path>& installer, uint64_t memory_mib, int cpus, int ssh_port);` (keeps `--offline --network false --audio false`).
  - `std::string set_extra_args(const VmPaths&, const ExtraArgs&); std::string set_gpu_args(const VmPaths&, std::string_view gpu); std::string delete_args(const VmPaths&, bool keep_files);`
  - Names are passed only after `valid_instance_name`; paths are quoted; a path containing `"` throws `std::invalid_argument`.
  - `enum class ReimsVersion { Match, Mismatch, Missing }; ReimsVersion check_reims_version(std::string_view version_output);`
- Startup: `Missing` (no exe or `--version` fails) makes `/api/setup/begin` answer 503 `WSMac's reims-ctl is missing or broken. Repair the WSMac installation.`; `Mismatch` logs a warning and `/api/health` shows `"reims_ctl":"mismatch"`; nothing is refused.

- [ ] **Step 1: Failing test:** `extra_args_value({true, "X:\\p", {"a.sock"}})` contains the IO options, the payload drive and the socket option once each; `ExtraArgs{}` gives `""`. `create_args(sonoma, "sonoma", nullopt, 5120, 4, 53222)` starts with `create sonoma --macos sonoma --offline` and contains `--memory 5120M --cpus 4 --ssh-port 53222`. A payload path with `"` throws. `check_reims_version(kReimsCtlVersion)` is `Match`; `"reims-ctl 0.0.1"` is `Mismatch`; `""` is `Missing`. Routes test: with the fake's `--version` mismatching, `/api/health` has `reims_ctl == "mismatch"`.
- [ ] **Step 2: Run.** Expected: build FAIL (missing header).
- [ ] **Step 3: Implement**, write the contract doc, and switch every caller. `git grep -n "reims(\"" -- src/wsm-runtime/src` shows only calls whose argument comes from `reims_args.hpp`.
- [ ] **Step 4: Run** full ctest and `reims_pins_check.ps1`. Expected: all pass.
- [ ] **Step 5: Commit** `feat(reims): documented reims-ctl contract, one argv builder, version check (TD-07)`.

**T2:** a cold start and app launch with the B1-built `reims-ctl.exe` and `reims-util.exe` copied into the test install's `cache\cargo\bin` (back up the originals first). `logs\runtime.log` shows no version warning.

---

## M3.4: Setup robustness

### Task R1: Recovery commands that cannot hang (L-18, TD-09, TD-15)

P0's Cmd+R fix: commit recorded in S0 Step 3. This task does not redo it. If S0 found no P0 fix, add here: `boot_into_recovery` taps Cmd+R per the P0 B6 design and counts misses in `provision.log`; otherwise skip that.

**Files:**
- Create: `src/wsm-runtime/include/wsm/progress_watch.hpp`
- Modify: `src/wsm-runtime/src/provisioner.cpp` (`guest_shell`, `wait_verdict`, `step_install` copy step), `src/wsm-runtime/include/wsm/recovery_script.hpp`, `src/wsm-runtime/src/setup_payload.cpp` or wherever `make_payload` builds the payload folder
- Test: `tests/wsmac_recovery_robust_tests.cpp`, extend `tests/wsm_recovery_script_tests` (Git Bash)

**Interfaces:**
- **Staging script by stick, not by keys.** Before the Recovery boot of `step_install`, the payload folder gets `wsm-stage-installer.sh` and the VM gets `set_extra_args(vm, {install_io=true, payload_dir})` (B2). The typed command becomes one short line: `sh "$(dirname "$(ls /Volumes/*/wsm-stage-installer.sh | head -1)")/wsm-stage-installer.sh" "$V"`. `recovery_script_transfer` stays as the fallback when the stick is absent.
- **Parse acknowledgement.** `guest_shell` puts `A;` (paint the screen blue, a new `Verdict::Ack`) as the first statement inside the outer `( ... )`. Bash runs nothing until the whole command is parsed, so blue within 60 s proves no line was lost. `std::string ack_wrapped(std::string_view cmd);` builds the line. No blue within 60 s: send `ctrl-c`, clear, retype once; second miss: `fail("The macOS Recovery terminal didn't accept setup's commands. Close other heavy programs and press Try again.")` with a screendump saved to `logs\last-recovery-screen.ppm`.
- **Stall watchdog.** `class ProgressWatch { public: explicit ProgressWatch(std::chrono::seconds stall_after); void update(uint64_t value, std::chrono::steady_clock::time_point now); bool stalled(std::chrono::steady_clock::time_point now) const; };` stalled = `value` has not grown for `stall_after`. The copy step feeds it `disk_bytes()`; stall after `scaled_timeout(600s, plan().drive_kind, slow_)` ends the wait with the failure text above and the screendump. The 7200 s cap stays as an outer bound.
- `std::chrono::seconds scaled_timeout(std::chrono::seconds base, std::string_view drive_kind, int slow);` in `progress_watch.hpp`. Factors: `nvme`/`ssd`/`""` 1, `hdd` 2, `usb` 3, times `slow`.

- [ ] **Step 1: Failing tests.** `ProgressWatch w(600s)`: update(10, t0); not stalled at t0+599s; stalled at t0+601s; update(11, t0+601s) clears it; update(11, …) with no growth does not reset the clock. `scaled_timeout(600s, "hdd", 1) == 1200s`, `("usb", 4) == 7200s`, `("", 1) == 600s`. `ack_wrapped("echo x")` starts with `( A;` after the colour-function prelude and ends with `) && G || R`. `ack_missing_means_retype`: a fake screen source that never shows blue makes `guest_shell` (through a seam `std::function<Verdict()>` for the screen, added for the test) send `ctrl-c` once and retype once, then report failure. Bash test: the stick command line, run against a temp dir standing in for `/Volumes/X`, runs the stage script with `$V`.
- [ ] **Step 2: Run.** Expected: build FAIL (missing `progress_watch.hpp`).
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run** full ctest. Expected: all pass.
- [ ] **Step 5: Commit** `fix(setup): Recovery script by payload stick, parse ack, stall watchdog (L-18, TD-09, TD-15)`.

**T2:** (a) normal setup through "Copying the installer" with `provision.log` showing the stick path used and an `ack` per command. (b) Load test: during the copy step, run a CPU-heavy command on the host (`powershell -c "1..6 | % { Start-Job { while(1){} } }"`, stopped afterwards). Expected: either success, or a retype logged and success, or the Recovery failure text within 3 min; never a silent wait. Then L-18 moves to Resolved.

### Task R2: Erase by explicit disk; timeouts scale with the drive (TD-18, TD-15)

**Files:**
- Create: `src/wsm-guest/provision/wsm-pick-disk.sh`
- Modify: `src/wsm-runtime/src/provisioner.cpp` (the `eraseDisk` command and `pick_target`; every fixed wait over 60 s goes through `scaled_timeout`), payload folder contents
- Test: `tests/wsmac-pick-disk-tests.sh` (Git Bash, fake `diskutil` function), extend `tests/wsmac_recovery_robust_tests.cpp`

**Interfaces:**
- `wsm-pick-disk.sh <expected_bytes>` prints the one `diskN` whose whole-disk size equals `expected_bytes`, is internal and holds no `OPENCORE`, `Installer` or `WSMPAYLOAD` volume. Zero or more than one match: prints nothing, exits 1. It logs the chosen disk and its `diskutil list` line to `/tmp/wsm-disk.log` before anything erases it. The erase runs only on its output.
- `expected_bytes` comes from `qemu-img info --output=json disk.qcow2` `virtual-size` on the host.
- Consumes: `scaled_timeout` (R1). Every fixed wait over 60 s in `provisioner.cpp` (boot 600 s, sign-in 20 min, offline script 300 s, install 4 h) goes through it.

- [ ] **Step 1: Failing tests.** Bash: fake `diskutil` output with disk0 (OPENCORE, 1 GB), disk1 (Installer, 16 GB), disk2 (137438953472 bytes, empty), disk3 (WSMPAYLOAD) gives `disk2`; two 128 GiB disks give exit 1 and no output; no match gives exit 1. C++: the converted Recovery boot wait, exposed as `int recovery_boot_wait_s(std::string_view drive_kind, int slow);`, gives 600 for `("ssd", 1)` and 1200 for `("hdd", 1)`.
- [ ] **Step 2: Run.** Expected: FAIL.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run** full ctest. Expected: all pass.
- [ ] **Step 5: Commit** `fix(setup): erase only the disk of the VM's exact size; waits scale with drive kind (TD-18, TD-15)`.

**T2:** covered by the R1 T2 run (log shows the picked disk and size).

### Task R3: GPU fallback and GPU choice (TD-52)

**Files:**
- Create: `src/wsm-runtime/include/wsm/gpu_choice.hpp`, `src/wsm-runtime/src/gpu_choice.cpp`, fixture `tests/fixtures/reims-gpus.txt` (real `reims-ctl gpus` output from this PC, captured once)
- Modify: `src/wsm-runtime/src/runtime_host.cpp` (`ensure_running` start path), `src/wsm-runtime/src/provisioner.cpp` (first start in setup), `src/wsm-runtime/src/wsmd_routes.cpp`, `src/wsm-manager/app.js` and `index.html` (Settings: GPU drop-down), `src/wsm-manager/setup.js` (error text)
- Test: `tests/wsmac_gpu_choice_tests.cpp`

**Interfaces:**
- `struct GpuInfo { int index; std::string name; bool discrete; };`
- `std::vector<GpuInfo> parse_reims_gpus(std::string_view out);` from the fixture's format.
- `bool gpu_refused(std::string_view qemu_log);` true when the log has `rvg_graphics_device_create`.
- `std::optional<int> next_gpu(const std::vector<GpuInfo>& gpus, std::optional<int> failed);` the next index after `failed` in reims-ctl's order; `nullopt` when none left.
- Start path: QEMU exits within the start timeout and `gpu_refused(qemu.log)`: run `set_gpu_args(vm, std::to_string(next))`, log `GPU <name> refused; using <name>`, start again. At most one retry per GPU. All refused: error `No GPU on this PC worked for macOS graphics: <names>. Save a diagnostic report.`
- Routes: `GET /api/settings/gpu` gives `{"gpus":[{index,name}],"selected":"auto"|<n>}`; `POST /api/settings/gpu` `{"gpu":"auto"|int}`; 409 while the VM runs (applies at next start, like resources).

- [ ] **Step 1: Capture the fixture:** `reims-ctl gpus` with WSMac's `REIMS_CTL_CONFIG_DIR` (a read-only listing, no VM needed).
- [ ] **Step 2: Failing test:** the fixture parses to 2 GPUs, NVIDIA first; `next_gpu(list, 0) == 1`, `next_gpu(list, 1)` is `nullopt`, `next_gpu(list, nullopt) == 0`; `gpu_refused` true on a log line copied from L-01, false on the P3-nvidia build test log. Routes: `POST /api/settings/gpu {"gpu":"x"}` gives 400; with the fake runtime running, 409. Fake reims-ctl run: `start` exits with the refusal on GPU 0 and succeeds on GPU 1; `ensure_running` succeeds and the fake recorded `set <vm> --gpu 1`.
- [ ] **Step 3: Run.** Expected: build FAIL.
- [ ] **Step 4: Implement.**
- [ ] **Step 5: Run** full ctest. Expected: all pass.
- [ ] **Step 6: Commit** `feat(gpu): fall back to the next GPU on a refusal; GPU choice in Settings (TD-52)`.

**T2:** with the WSM 0.2.6 QEMU (no Pascal fix) on a test copy, start with GPU auto: log shows the NVIDIA refusal, then the UHD 630 start, and the app opens. Settings shows the GPU list.

---

## M3.4: Versions

### Task V1: Per-version profile table (TD-29, TD-23)

**Files:**
- Create: `src/wsm-runtime/include/wsm/macos_profile.hpp`, `src/wsm-runtime/src/macos_profile.cpp`
- Modify: `src/wsm-runtime/src/provisioner.cpp` (`--macos tahoe`, the 19.7/40 GB size constants, `plan().macos_name`), `src/wsm-runtime/src/window_streamer.cpp` (the geometry constants TD-23 names: close region 90x44, button centres (49,26)/(72,26), corner radius 24, shadow margins 28/44), `src/wsm-guest/provision/wsm-offline-setup.sh` (reads `WSM_MACOS_MAJOR` from the payload; Tahoe-only steps run only for 26), `src/wsm-runtime/src/setup_assistant.cpp` (`samples[]` used only when the profile says so)
- Test: `tests/wsmac_macos_profile_tests.cpp`, extend the offline-setup bash test

**Interfaces:**
- `struct WindowGeometry { int close_w = 90, close_h = 44; int btn1_x = 49, btn2_x = 72, btn_y = 26; int corner_radius = 24; int shadow_side = 28, shadow_bottom = 44; };`
- `struct MacosProfile { std::string slug, name; int major; bool supported; uint64_t download_bytes, disk_needed_bytes; bool setup_assistant_templates; WindowGeometry geometry; bool geometry_verified; };`
- `const MacosProfile* macos_profile(std::string_view slug);` `const std::vector<MacosProfile>& macos_profiles();`
- Table at plan time: `tahoe` (26, supported, 19.7 GB / 40 GB, templates true, verified true); `sequoia` (15) and `sonoma` (14): `supported = false` until Task V2 sets it from evidence; Tahoe geometry, `geometry_verified = false`.
- `VmPaths` instance's macOS is the `macos` key from `read_vm_toml`; the streamer gets the profile of the running instance. Dark mode and accent colours stay with P6 M6.3 (TD-23 rest).

- [ ] **Step 1: Failing test:** `macos_profile("tahoe")->major == 26 && supported`; `macos_profile("sonoma")->major == 14`; `macos_profile("ventura") == nullptr`; Tahoe geometry equals today's constants (the values above). Bash: offline-setup run with `WSM_MACOS_MAJOR=15` against the existing fake-root harness skips the Tahoe-only `UserAccountUpdater` block and still writes the user and `kcpassword` steps.
- [ ] **Step 2: Run.** Expected: build FAIL.
- [ ] **Step 3: Implement**, replacing the constants with profile reads. Behaviour for Tahoe unchanged.
- [ ] **Step 4: Run** full ctest, including `wsm_app_sync_tests` Setup-Assistant fixtures. Expected: all pass.
- [ ] **Step 5: Commit** `feat(versions): per-macOS-version profile table (TD-29, TD-23)`.

---

## M3.3: Headless install

### Task H1: Setup API takes instance, version and who accepted the licence

**Files:**
- Modify: `src/wsm-runtime/include/wsm/provisioner.hpp`, `src/wsm-runtime/src/provisioner.cpp` (`begin`, `license-acceptance.json` writer), `src/wsm-runtime/src/wsmd_routes.cpp` (`/api/setup/begin`)
- Test: extend `tests/wsmac_wsmd_routes_tests.cpp`

**Interfaces:**
- `struct SetupRequest { std::string instance; std::string macos = "tahoe"; bool license_accepted = false; std::string accepted_via; };`
- `bool Provisioner::begin(const SetupRequest& r, std::string& err);` The old `begin(bool, err)` stays as a wrapper (`{default_instance, "tahoe", accepted, "setup wizard"}`) so the UI is untouched.
- `/api/setup/begin` body adds optional `"instance"` (valid name, default `default_instance(root)`), `"macos"` (slug with `supported == true`, else 400 with the Global Constraints text), `"via"`: `"setup wizard"` or `"wsmac --install --accept-license"` (else 400). Another VM running or setup busy: 409. `license-acceptance.json` records `accepted_via` from the request (TD in architecture 11.3, `provisioner.cpp` hard-coded text).
- A new instance gets its own SSH port from `pick_free_ssh_port` and its own `guest_dir()`; the default share policy applies unchanged.

- [ ] **Step 1: Failing tests:** `{"license_accepted":true,"macos":"ventura"}` gives 400 `Unknown or unsupported macOS version: ventura.`; `{"license_accepted":true,"instance":"Bad"}` gives 400; `{"license_accepted":true,"via":"x"}` gives 400; with a fake running instance, `{"license_accepted":true,"instance":"other"}` gives 409. A begin with `via` `"wsmac --install --accept-license"` on the temp root writes that text into `license-acceptance.json` (fake reims-ctl fails `create` right after, which is fine).
- [ ] **Step 2: Run.** Expected: FAIL (400 checks pass through today).
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run** full ctest. Expected: all pass.
- [ ] **Step 5: Commit** `feat(setup): setup API takes instance, macOS version and licence source`.

### Task H2: `wsmac --install --version <name> --accept-license`

**Files:**
- Modify: `src/wsmac-cli/include/wsmac/cli.hpp` (`Verb::Install`; `Options` gains `std::string macos`, `std::optional<std::string> instance`, `bool accept_license`), `src/wsmac-cli/src/cli_args.cpp`, `src/wsmac-cli/src/cli_control.cpp`, `src/wsmac-cli/src/main.cpp` (Ctrl+C handler for Install)
- Test: extend `tests/wsmac_cli_args_tests.cpp`, `tests/wsmac_cli_control_tests.cpp` (its fake API server)

**Interfaces:**
- Syntax: `wsmac --install [--version <slug>] [--name <instance>] --accept-license`. `--version` after `--install` is the option; alone it stays the `Version` verb. Default slug `tahoe`, default instance `default_instance(root)` when no instance is installed yet, else `--name` is required (usage error otherwise).
- `int run_install(const Options&, const std::string& token, uint16_t port, std::ostream& out, std::ostream& err);` POSTs `/api/setup/begin` with `via` `"wsmac --install --accept-license"`, then polls `/api/setup/progress` every 2 s and prints one line per change: `[ 42%] Copying the installer: <detail>`.
- Exit codes: 0 ready; 1 setup failed (prints the error); 2 usage; 3 `--accept-license` missing (prints where Apple's licence is and that the flag accepts it); 4 unknown or unsupported version; 5 busy (409); 255 wsmacd unreachable (as P2). Ctrl+C: POST `/api/setup/cancel`, print `Setup cancelled; your download is kept.`, exit 130.

- [ ] **Step 1: Failing tests.** `version_verb_vs_install_option`: `parse_args({"--version"})` gives `Verb::Version`; `parse_args({"--install","--version","sonoma","--accept-license"})` gives `Verb::Install`, `macos == "sonoma"`; `{"--install","--version"}` gives a usage error; `{"--install"}` parses with `accept_license == false`. Control with the fake server: no `--accept-license` returns 3 and sends no request; a fake that answers 400 for `ventura` returns 4; 409 returns 5; a fake whose status goes `Downloading 10` then `Ready` prints two lines and returns 0; `Failed` returns 1.
- [ ] **Step 2: Run.** Expected: FAIL.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run** full ctest. Expected: all pass.
- [ ] **Step 5: Commit** `feat(cli): wsmac --install --version <name> --accept-license`.

**T2 (spec AC):** WSMac Manager closed, then `wsmac --install --version tahoe --name tahoe-2 --accept-license` from a console, no other input, the default instance stopped. Expected: exit 0 after 40 to 90 min; `wsmac -l -v` (after L1) lists `tahoe-2`. Run nothing heavy on the host meanwhile. Delete `tahoe-2` afterwards with `wsmac --unregister tahoe-2` (L2) to free about 40 GB on `H:`.

### Task V2: Sonoma and Sequoia: install or prove unsupported (T2 investigation, L-03)

**Files:** `src/wsm-runtime/src/macos_profile.cpp` (`supported`, sizes, geometry), `docs/roadmap/limitation.md` (L-03), `docs/roadmap/reports/P3.md`

- [x] **Step 1: Offline facts** (2026-12-08, B1's `build\qemu-reims\bin\reims-util.exe`, catalog read only). `offline-installer list`: Sequoia 15.8.3 (24H241) 14.6 GiB, newest of five 15.x; Sonoma only 14.8.9 (23J631) 12.7 GiB; Tahoe 26.7.3 17.1 GiB. `online-installer list` names `tahoe`, `sequoia`, `sonoma` (and older). Feasibility evidence and the Tahoe-only parts of WSMac: L-310 to L-313.
- [x] **Step 1b: Host side (T1).** Profiles `sequoia` (17.0 GB download, 40 GB disk) and `sonoma` (15.0 GB, 40 GB), `supported = false`, no Setup Assistant templates (WSMac never clicks a Setup Assistant screen on them). An instance's macOS is the slug setup recorded (`recorded_macos`), also after a restart. `wsmac --install ... --allow-unsupported` (body `"allow_unsupported": true`) installs a listed version that is not supported yet, so the T2 run uses a normal build; an unknown version stays exit 4 / 400. Decision: this flag replaces "a local, uncommitted build". When `terminal_visible()` refuses a screen, it is kept as `logs\terminal-not-seen.ppm`. No `WSM_MACOS_MAJOR` branch in `wsm-offline-setup.sh`: nothing in it is Tahoe-only (L-310).
- [x] **Step 2: T2, one version at a time, Sequoia first**, by the run book below. Record: download size, where setup stopped if it did (`provision.log`, screens), time. If it reaches the desktop: launch Terminal and Calculator as apps on Windows; check window close and the traffic-light buttons (TD-23 geometry); note any offset.
- [x] **Step 3: T2, Sonoma** the same way.
- **T2 result (2026-12-09):** both supported. Sequoia: 4 failed or stuck runs fixed in turn (stick not mounted in Recovery, 2799b21; first boot not seen: grey card and growing idle disk, 6b19979; first-boot Terminal rejected on a 0 signature, 657f01d; CLI used the default instance's port, c6d4c91), then exit 0. Sonoma: exit 0 first time (4 WHPX VP exit 4 restarts, L-224). Values in `macos_profile.cpp`, STATUS V2 and L-311 to L-313.

**T2 run book (Steps 2 and 3).** Run on the owner's PC with a WSMac build of `phase/P3-instances` at the V2 commit or later, installed as usual. Only one macOS runs at a time: nothing else may use the VM (no guest tests by another agent), and the default instance must be stopped. `<root>` is the WSMac root folder (the runtime storage path Settings shows). Commands in PowerShell, one version per run; `<v>` is `sequoia` or `sonoma`, `<n>` is `sequoia-t` or `sonoma-t`.

1. **Space.** Each run needs the download (Sequoia 17.0 GB, Sonoma 15.0 GB) plus up to 40 GB for the disk, so about 57 GB free on `H:` for Sequoia and 55 GB for Sonoma: `"{0:N1} GB free" -f ((Get-PSDrive H).Free / 1e9)`. Below that: stop, do not start. Setup refuses itself too (`plan()`), but only after the checks.
2. **Before.** `wsmac --shutdown` (the default instance stops); `wsmac -l -v` shows every instance `Stopped`. Close WSMac Manager. Note the time.
3. **Install.** `wsmac --install --version <v> --name <n> --allow-unsupported --accept-license`. Expected: one progress line per change, exit 0 after 40 to 90 min; `echo $LASTEXITCODE`. Exit 4 means the build lacks the flag; exit 5, another macOS runs. Leave the PC idle meanwhile.
4. **Checks**, only after exit 0:
   - `wsmac -l -v` lists `<n>` with macOS `<v>`.
   - `wsmac sw_vers` prints ProductVersion 15.x (Sequoia) or 14.x (Sonoma). If it reaches the default instance instead (Tahoe), run `wsmac --shutdown`, `wsmac --set-default <n>`, and repeat.
   - ssh: `ssh -o BatchMode=yes wsmac true; echo $LASTEXITCODE` (needs `wsmac --integrate` once) gives 0.
   - App launch: `wsmac open -a Calculator`, then `wsmac open -a Terminal`. Each opens as a window on Windows; it draws, takes input, and the close and traffic-light buttons work. Note any offset of the close region or buttons (TD-23 geometry).
   - NVIDIA: `<root>\runtime\reims-ctl\vms\<n>\qemu.log` names `NVIDIA GeForce GTX 1050 Ti` and has no `rvg_graphics_device_create` failure; `wsmac system_profiler SPDisplaysDataType` lists Metal support. No `--gpu 2` or GPU pin may be set.
5. **On failure, capture before anything else** (a retry overwrites them): the exit code and the last 30 lines of the console; `<root>\logs\provision.log` (and `provision.log.1`); every `<root>\logs\*.ppm` (`terminal-not-seen.ppm`, `last-recovery-screen.ppm`, `last-installer-screen.ppm`, `installer-error-screen.ppm`, the sign-in screen) and `<root>\cache\tmp\prov_screen.ppm`; `<root>\runtime\reims-ctl\vms\<n>\qemu.log`; `wsmac -l -v`. Name the step from the last `provision.log` lines. "WSMac couldn't take control of the macOS installer." with `terminal-not-seen.ppm`: read the Terminal window's background colour from that file and record it (L-311). Do not delete the downloaded installer: a retry reuses it (`<root>\runtime\reims-ctl\installers`).
6. **Clean up** after the evidence is saved: `wsmac --set-default wsmac-default` if it was changed (no macOS running), then `wsmac --unregister <n>`; `wsmac -l -v` no longer lists it. The installer image stays in `<root>\runtime\reims-ctl\installers` (15 to 17 GB); delete it by hand when the space is needed.
- [x] **Step 4: Decide per version.** Works end to end: `supported = true`, measured sizes, and geometry values (keep `geometry_verified = false` for any value not checked). Fails: keep `supported = false` and write the exact reason (step, log line, screen) in L-03 and the report. One failure needing reims-ctl or OpenCore changes goes to HUMAN-QUEUE, not into this phase.
- [ ] **Step 5: Unregister** both test instances (`wsmac --unregister`, L2) after the evidence is saved. Not done (2026-12-09): kept as `sequoia-t` and `sonoma-t`; 195.6 GB free on H:.
- [x] **Step 6: Commit** `feat(versions): Sequoia and Sonoma support from T2 evidence (TD-29, L-03)`.

---

## M3.5: Instance management

### Task L1: `-l -v`, `--set-default`, `--list --online`

**Files:**
- Modify: `src/wsm-runtime/src/wsmd_routes.cpp`, `src/wsmac-cli/include/wsmac/cli.hpp` (`Verb::List`, `Verb::SetDefault`; `Options` gains `bool verbose, online`), `src/wsmac-cli/src/cli_args.cpp`, `src/wsmac-cli/src/cli_control.cpp`
- Test: extend `tests/wsmac_wsmd_routes_tests.cpp`, `tests/wsmac_cli_args_tests.cpp`, `tests/wsmac_cli_control_tests.cpp`

**Interfaces:**
- `GET /api/instances` (`exclusive = false`): `{"default":"<name>","instances":[{"name","state":"running"|"stopped"|"broken","macos":"<slug>","ready":bool}]}` from `reims-ctl list --json` (B2 contract) plus each `VmPaths::ready_marker()`.
- `POST /api/instances/default` `{"name":"<valid>"}`: 404 unknown, 409 while any VM runs (the active instance changes), else `set_default_instance` and `select`.
- `GET /api/versions`: `macos_profiles()` merged with `reims-util online-installer list`: `[{"slug","name","supported":bool,"reason"?}]`. Cached for the process; a reims-util failure gives the profile list alone with `"online":false`.
- CLI: `-l`/`--list` (`-v`/`--verbose` adds state and macOS columns; `*` marks the default), `--set-default <name>`, `--list --online` (`-o`). Output in WSL's layout: `  NAME            STATE      MACOS`.

- [ ] **Step 1: Failing tests:** fake `list --json` with two VMs gives both in `/api/instances` with the default marked; `POST /api/instances/default {"name":"nope"}` gives 404; with a running fake, 409. CLI: `{"-l","-v"}` parses to List with verbose; `{"--list","--online"}` to List with online; `{"--set-default"}` is a usage error. The fake server's instances JSON prints `* wsmac-default   Running    tahoe`.
- [ ] **Step 2: Run.** Expected: FAIL.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run** full ctest. Expected: all pass.
- [ ] **Step 5: Commit** `feat(cli): list instances and versions, set the default instance`.

### Task L2: `--unregister`, `--export`, `--import`, `--import-in-place`

**Files:**
- Create: `src/wsm-runtime/include/wsm/instance_archive.hpp`, `src/wsm-runtime/src/instance_archive.cpp`
- Modify: `src/wsm-runtime/src/wsmd_routes.cpp`, `src/wsmac-cli/…` (verbs `Unregister`, `Export`, `Import`, `ImportInPlace`)
- Test: `tests/wsmac_instance_archive_tests.cpp`, extend routes and CLI tests

**Interfaces:**
- **Unregister:** `POST /api/instances/unregister {"name"}` as a serial job (kind `instance`): 409 if it runs; 409 `Set another default first.` if it is the default and others exist; else `reims-ctl delete <name> --yes` (B2 `delete_args(vm, false)`; deletes the VM dir through reims-ctl, never our own recursive delete), then removes `config_dir()` for non-default instances. Last instance: also removes the default-instance file and `runtime-ready.json`, so the UI goes back to setup.
- **Export** `POST /api/instances/export {"name","file"}` (serial job; stopped instance only): a tar written with Windows' `C:\Windows\System32\tar.exe` holding `disk.qcow2` (compacted copy via `qemu-img convert -c`, as `RuntimeHost::compact` does, written to a temp file next to the target), `opencore.qcow2`, `OVMF_VARS.fd`, `vm.toml`, and `wsmac-instance.json` `{"format":1,"macos":"<slug>","exported_from":"<name>"}`. Not exported: guest key, password, shares, host key. `file` must end in `.tar`, its folder must exist, it must not exist yet (409 `The file already exists.`).
- **Import** `POST /api/instances/import {"name","file","dir"?}` (serial job): `name` must be new; extracts into `vm_paths(root, name)->vm_dir()` (or `dir`), checks `wsmac-instance.json` `format == 1`, rewrites `name` in `vm.toml`, then registers it. **Import in place** `{"name","dir"}`: `dir` already holds `vm.toml` and disks; only registers.
- **Registering:** reims-ctl has no import verb (contract, B2). `bool register_vm(const std::filesystem::path& registry_file, std::string_view name, const std::filesystem::path& dir, std::string& err);` appends one `[[vm]]` table (`name`, `dir`) to WSMac's own `runtime\config\reims-ctl\vms.toml`, after checking the name is not there. This relies on the pinned reims-ctl (B1); the contract doc records it. After registering: `reims-ctl list --json` must show it, else undo the append and fail.
- The guest key and password of an imported instance are unknown to WSMac: after import, `ready` is false and the UI/CLI say `Run "wsmac --repair <name>"` → mapped to the existing `/api/setup/repair` (first-boot setup from Recovery creates the user and key). Decision: no secrets travel in an export.
- CLI: `--repair <name>` (POSTs the existing `/api/setup/repair` `{"vm":name}` and polls `/api/setup/progress`), `--unregister <name>`, `--export <name> <file.tar>`, `--import <name> <file.tar> [<dir>]`, `--import-in-place <name> <dir>`, all polling the job and exiting 0/1.

- [ ] **Step 1: Failing tests.** `register_vm` on a fixture `vms.toml` with one VM appends a second `[[vm]]` and keeps the first byte-identical; a duplicate name fails and leaves the file unchanged; a `dir` with `"` fails. Archive: export of a temp instance with small fake files gives a tar whose listing (`tar -tf`) is exactly the 5 names; import of it as `copy-1` gives `vm.toml` with `name = "copy-1"`; a tar with `format: 2` fails with `This export needs a newer WSMac.`; a tar member named `../evil` is refused before extraction. Routes: unregister of the running fake gives 409; of the default with two instances gives 409 `Set another default first.`; export to an existing file gives 409.
- [ ] **Step 2: Run.** Expected: build FAIL.
- [ ] **Step 3: Implement.** Check member names with `tar -tf` before `tar -xf`; refuse absolute paths, `..`, and names outside the 5 expected.
- [ ] **Step 4: Run** full ctest. Expected: all pass.
- [ ] **Step 5: Commit** `feat(instances): unregister, export and import instances`.

**T2:** export `wsmac-default` (stopped) to `H:\WSMac-export\default.tar`; import it as `copy-1`; `wsmac --set-default copy-1`; repair; an app launches in `copy-1`; `--set-default wsmac-default`; `--unregister copy-1`. The two instances never ran together (spec AC "two instances run in turn"). Record tar size and times.

---

### Task Z1: Phase verification (T2), report, PR

**Files:** `docs/roadmap/reports/P3.md`, `docs/roadmap/STATUS.md`, `docs/roadmap/limitation.md`, `CHANGELOG.md`, `docs/roadmap/HUMAN-QUEUE.md`

- [ ] **Step 1: Clean build and full T1.** Remove `build/dev`, configure, build, full ctest, `fork_hygiene_check.ps1`, `reims_pins_check.ps1`, `packaging-tests.ps1`. Record counts.
- [ ] **Step 2: T2 AC** (spec P3): two instances run in turn (L2 T2); headless Tahoe install unattended (H2 T2); each extra version installs or is documented unsupported (V2); setup and Terminal/Calculator on the GTX 1050 Ti without `--gpu 2` (M3.6-F); the P1 baseline behaviours list (P1 V1 Step 2) still passes on the default instance.
- [ ] **Step 3: Report** `docs/roadmap/reports/P3.md`: changes per milestone, tests by tier with commands, review findings and outcomes, decisions (legacy paths for the default instance, global share list, exports without secrets, registry append, "reproducible" meaning, no `-d` per-command instance flag, TD-23 dark mode left to P6). Update limitation (L-01, L-03, L-18 resolved or not, with evidence), STATUS, `CHANGELOG.md` Unreleased.
- [ ] **Step 4: Commit and PR** `docs: P3 report`. Push, then `gh pr create --base main --head phase/P3-instances --title "P3: instances and macOS versions" --body-file docs/roadmap/reports/P3.md`. The body ends with the session's attribution line. Do not merge.

## TD and L items by task

| Task | Closes |
|---|---|
| M3.6-F | L-01, TD-52 (with R3) |
| I1, I3 | TD-16 |
| I2 | TD-39 |
| B1 | TD-08 (reims, QEMU and build-tool pins; Apple's installer and OpenCore downloads stay reims-util's, recorded by its pinned revision), TD-07 (build part) |
| B2 | TD-07 (contract, argv, version check) |
| R1 | L-18, TD-09 (copy step and typed-command path; pixel templates remain for the Setup-Assistant path), TD-15 (partial) |
| R2 | TD-18, TD-15 |
| R3 | TD-52 (fallback and choice) |
| V1 | TD-29, TD-23 (per-version geometry; dark mode in P6) |
| V2 | L-03 |
| H1, H2 | spec M3.3 (architecture 11.3) |
| L1, L2 | spec M3.5 |
