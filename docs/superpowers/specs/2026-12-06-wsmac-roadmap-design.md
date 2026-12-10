# WSMac roadmap and agent workflow: design

Date: 2026-12-06. Status: approved by owner 2026-12-06.
Inputs: [WSM architecture analysis](../../wsm-analysis/WSM-architecture.md) (technical debt IDs `TD-xx` refer to its section 9), [subsystem notes](../../wsm-analysis/notes/).

## 1. Intent

WSMac is a public fork of WSM (github.com/mxhm11cr/WSM, Apache-2.0), the "Windows Subsystem for macOS" that runs macOS Tahoe in QEMU with the Windows Hypervisor Platform (WHPX) and streams Mac app windows onto the Windows desktop.

WSMac keeps WSM's design and code, then makes it better in four areas:

1. **Bug fixes**, security first: WSM's local API is open to any web page (TD-01).
2. **Performance**: frame path, blocking service, idle CPU.
3. **UI**: manager app, input fidelity, window behaviour.
4. **Features WSM lacks**: a WSL-style command line (stage 1), then iOS development from Windows (stage 2).

Why: the owner wants a Windows PC to be a usable macOS development machine, first for command-line work (Xcode builds, scripts, dev servers), then for building iOS apps.

The owner wants development to run with little supervision: agents plan, build, test and review each phase; the owner starts each phase and approves its result.

## 2. Goals, non-goals, anti-goals

Goals:
- Every WSM feature keeps working in WSMac (regression baseline from WSM 0.2.5).
- WSMac installs and runs side by side with WSM without either breaking the other.
- A WSL-style `wsmac.exe` CLI (section 5, phase P2).
- Public releases with a correct license bundle, signed installer, own update feed.
- iOS development path (phase P7), within what the hardware allows.

Non-goals:
- Shipping a macOS image. macOS is always downloaded from Apple at setup, as WSM does.
- macOS versions newer than Tahoe (26 is believed to be the last Intel release).
- GPU compute, mirrored networking, `--mount` of raw disks (WSL features with no sensible Mac mapping).
- A remote real-Mac backend (owner chose local VM only, like WSM).
- Rewriting WSM in another language. All new code is C++20, matching the codebase.

Anti-goals (failure even if it "works"):
- Any new host-to-guest or guest-to-host channel that is unauthenticated or reachable from a web page.
- Breaking an existing WSM installation on the same PC (shared ports, registry keys, file associations, AppId).
- Claiming a feature works when only CI ran: anything that touches the VM is verified on a real VM or reported as unverified.
- Drifting so far from upstream that WSM security and compatibility fixes can no longer be merged.

## 3. Constraints

- **Legal.** Apple's license allows macOS only on Apple hardware. The owner accepts this risk for a public release. Releases state it plainly and never bundle macOS.
- **Licenses.** WSM is Apache-2.0: keep `LICENSE`, `NOTICE`, mark modified files. QEMU (GPL-2.0) and reims-vgpu/metal2vulkan (GPL-2.0+ or LGPL-3.0+) ship as binaries, so each release must ship or link the exact corresponding source and patches.
- **Upstream dependency.** QEMU launch, macOS download and OpenCore live in the prebuilt `reims-ctl` (steelbrain/reims-vgpu, Rust), not in WSM (TD-07). Its internals are unanalyzed.
- **Host for development and VM tests:** Intel i5-8400 (6 cores), 16 GB RAM, Intel UHD 630 + GTX 1050 Ti (Vulkan), Windows 10 Home 22H2, WSL2/Docker hypervisor active. VM disks go on `H:`.
- **Toolchain** not yet installed (needs owner approval once): Visual Studio 2022 Build Tools (C++ workload, Windows SDK), CMake, WebView2 SDK, GitHub CLI, Inno Setup (release only), Rust (only if reims-vgpu is forked).
- **CI cannot boot macOS.** GitHub-hosted Windows runners build and run headless tests only. Real-VM tests run on the owner's PC.
- **Agent workflow size.** The default workflow guideline is under 10 agents. Phase workflows need more (section 7.4); the owner raises the limit ("Dynamic workflow size" in `/config`) or phases run milestone by milestone.

## 4. Decisions and approaches

### 4.1 Base: fork vs rewrite (owner decided: fork)

| Option | Trade-off |
|---|---|
| **Fork WSM, C++ (chosen)** | Setup automation, Metal GPU path, app windows and Xcode handling work from day one. Costs: inherit a young codebase with 50 known debt items; MSVC toolchain; GPL obligations for bundled binaries. |
| Clean rewrite (Go) on the same stack | Own, simpler code, but redoes months of unattended-install work and starts stage 2 from zero. |

### 4.2 Backend (owner decided: local VM only, as WSM)

A remote real-Mac backend was considered (working Simulator, no license issue) and rejected by the owner.

### 4.3 Release (owner decided: public)

Adds release engineering (phase P8) and moves fork-hygiene and updater retargeting into phase P0.

### 4.4 How development runs (owner decided: C, one workflow per phase)

| Option | Trade-off |
|---|---|
| A. One self-pacing `/loop` session runs milestones back to back | Least owner time; PC and session stay on; steady token spend. |
| B. Cloud scheduled agents | No PC needed, but cannot build with WHPX or boot macOS: most work untestable. Rejected. |
| **C. One workflow per phase, owner starts it (chosen)** | Owner reviews and merges each phase, then starts the next. Cheaper and more control; owner time is one trigger and one review per phase. |

### 4.5 Upstream tracking (my call)

Full-history clone of WSM (not shallow) with `upstream` remote. WSMac changes prefer new files and narrow edits to WSM files, so `git merge upstream/main` stays practical. Security fixes are offered upstream as PRs (owner decides when). Revisit if upstream stalls or diverges structurally.

### 4.6 reims-ctl (my call)

Phase P0 uses the reims binaries from the WSM 0.2.6 release for development (0.2.5's QEMU lacks the Windows 10 WHPX fixes and cannot start a VM on the owner's Windows 10 19045 host). Any QEMU WSMac ships must pass a Windows 10 WHPX start check. Phase P3 adds a pinned, reproducible build from source (needed for GPL source correspondence and for any multi-version or headless-install change). Fork steelbrain/reims-vgpu only when a needed change cannot be made through its CLI.

## 5. Feature map: WSL to WSMac (stage 1)

Proposed in brainstorming; the owner may correct it during review of this document.

| WSL feature | WSMac | Phase |
|---|---|---|
| `wsl --status`, `--shutdown`, `--terminate`, `--version` | same, via the wsmd API | P2 |
| `wsl <cmd>`, `-e`, `--cd`, `-u`, pipes, exit codes, Ctrl+C, PTY | `wsmac <cmd>` over SSH with ConPTY, current folder mapped | P2 |
| `/mnt/c` | `/Volumes/C` (existing WebDAV share, per-drive mount) | P2 |
| `wslpath` | `wsmacpath` | P2 |
| `WSLENV`, Windows PATH append | `WSMACENV`, PATH append | P2 |
| Interop: `code.exe .`, `explorer.exe .` from guest | token-authenticated guest-to-host exec, allowlist | P2 |
| localhost forwarding | guest reports listening ports, host forwards (`ssh -L` or QMP `hostfwd_add`) | P2 |
| `.wslconfig`, `/etc/wsl.conf` | `%USERPROFILE%\.wsmacconfig`, `/etc/wsmac.conf` (automount, interop, default user, boot command via launchd) | P2 |
| Windows Terminal profile, VS Code Remote | profile fragment; SSH config entry for Remote-SSH | P2 |
| `-l -v`, `--set-default`, `--unregister`, `--list --online` | multiple instances (`VmId`), versions | P3 |
| `--install --distribution` | `wsmac --install --version sonoma\|sequoia\|tahoe` headless | P3 |
| `--export`, `--import`, `--import-in-place` | disk image export/import (reuse compaction pipeline) | P3 |
| (none) | `--snapshot`, `--clone` | P4 |
| (none) | `wsmac xcode install <Xcode.xip>`, `wsmac keychain` (.p12, provisioning profiles, unlock for codesign), Homebrew at setup | P4 |
| `\\wsl$` | `\\wsmac$\<instance>` in Explorer | P4 |
| DNS/proxy inheritance, clock resync after sleep, Git credential sharing | same | P4 |
| `--update` | WSMac updater (own feed) | P8 |
| usbipd | QEMU USB passthrough of an iPhone | P7 |

## 6. Roadmap

Each phase has milestones (M), each with acceptance criteria (AC). A phase ends with a pull request to `main`, reviewed and merged by the owner. Test tiers are defined in 7.3.

### P0. Bootstrap the fork

- M0.1 Repository: full clone of WSM into `H:\Coding\WSMac` with history, `upstream` remote, `origin` = github.com/xzZero/WSMac; existing `AGENTS.md`, `CLAUDE.md`, `docs/` added on top; `docs/roadmap/STATUS.md` and `docs/roadmap/HUMAN-QUEUE.md` created.
- M0.2 Toolchain and baseline: owner-approved install; WSM builds unchanged; the 5 CI tests pass locally; baseline recorded in STATUS (build time, test list, WSM 0.2.5 behaviour checklist).
- M0.3 Fork hygiene (architecture doc section 10): rename executables, ports, window classes, registry keys, AppIds, AUMIDs, paths, env vars, VM name, new Inno Setup AppId; `.dmg/.pkg/.app` association opt-in; updater disabled until P8 (TD-05); single version source (TD-36).
- M0.4 Dead code removal (TD-41, TD-03, TD-50): delete legacy agent, `GuestBridge`, `/api/provision/*`, `/api/template/save`, `provision-guest.ps1`, unused services.
- M0.5 CI: WSMac CI green on GitHub; the 3 tests not in CI made runnable where possible (TD-49: Git Bash for bash tests, remove `F:\` paths).

AC: WSMac and WSM install side by side on the owner's PC without conflict (T2); WSMac completes setup and launches a built-in app (T2); CI green.

### P1. Security and robustness (bug fixes)

- M1.1 API auth (TD-01, TD-34, TD-47): per-install bearer token shared with WsmManager, wsmlaunch and the CLI; Host header check; no `ACAO: *`; JSON-only POST.
- M1.2 Request handling (TD-02, TD-19, TD-40): validated decoding, per-request exception boundary, one JSON library (nlohmann/json, header-only; justification: replaces 5 hand-rolled parsers), route table.
- M1.3 Concurrency (TD-04, TD-11, TD-14, TD-17, TD-45): worker pool with per-route timeouts, long operations as async jobs, timeout and kill for `reims()`, single-instance mutex, cooperative shutdown, cancellable setup.
- M1.4 Exposure (TD-06, TD-10, TD-12, TD-13, TD-22, TD-33, TD-35): drive allowlist (read-only default, `C:\` opt-in), DPAPI-protected password, pinned guest host key, VNC on a socket or with password, WebDAV PUT temp+rename, fixed tool search paths, clipboard privacy formats.
- M1.5 Remaining correctness (TD-20, TD-21, TD-25, TD-28, TD-38, TD-42, TD-44): socket path length, update tag validation, graceful app quit, wide-char APIs, log rotation, leaks.

AC: HTTP-layer tests cover auth, malformed input, timeouts (T1); a page on another origin cannot call the API (T1); all WSM baseline behaviours still pass (T2).

### P2. WSL-style CLI (stage 1 core)

- M2.1 `wsmac.exe` skeleton: argument parser, `--help`, `--status`, `--shutdown`, `--terminate`, `--version`; shared HTTP client header (hoisted from `wsm_app_launcher.cpp`).
- M2.2 Command execution: `wsmac <cmd>`, `-e`, `--cd`, `-u`; SSH with ConPTY when stdin is a console, pipes otherwise; exact exit codes; Ctrl+C forwarding; CLI session keeps the VM from idling.
- M2.3 Files and paths: `/Volumes/<letter>` mounts, `wsmacpath`, current Windows folder mapped automatically.
- M2.4 Interop: guest shim for Windows executables (token-authenticated, allowlist), `WSMACENV`, Windows PATH append.
- M2.5 Networking: guest listening-port reports and automatic localhost forwarding, persisted across VM restarts.
- M2.6 Config and integration: `.wsmacconfig` and `/etc/wsmac.conf`, Windows Terminal profile fragment, SSH config entry for VS Code Remote-SSH.
- S2.7 Spike (time-boxed, throwaway): install Xcode in the VM and test whether the iOS Simulator boots with reims Metal on the GTX 1050 Ti. Result decides the shape of P7.

AC: scripted CLI conformance suite (T1 with fake SSH where possible; T2 for real guest): `wsmac uname -a`, exit codes 0/1/127, `echo x | wsmac cat`, Ctrl+C stops `sleep 100`, `npm run dev` reachable at `localhost:3000`, `code.exe .` opens VS Code. First public **alpha release** after P2 needs P8.1 to P8.3 done (can run in parallel with P2).

### P3. Instances and macOS versions

- M3.1 `VmId`/`VmPaths` value type replacing hard-coded single instance (TD-16, TD-39).
- M3.2 Reproducible reims-ctl build from pinned source with hashes (TD-07, TD-08); document its CLI contract and `--version` check.
- M3.3 Headless `wsmac --install --version <name> --accept-license` driving `Provisioner` (no GUI); progress on stdout, exit codes.
- M3.4 Per-version profiles (TD-29, TD-23): Sonoma and Sequoia investigated, supported if reims-ctl allows; setup robustness (TD-09, TD-15, TD-18), GPU fallback and GPU choice when reims-vgpu refuses a GPU (TD-52).
- M3.6 NVIDIA Pascal GPU support (TD-52, L-01). This is required. The owner asked on 2026-12-07: "Add the fix into the plan, make sure it will be performed".
  - Diagnose (no new toolchain): compare the `vulkaninfo` output for the GTX 1050 Ti (driver 560.94) and the UHD 630 against the checks in metal2vulkan `DeviceDescription`. Record the missing feature, extension or limit in `limitation.md` L-01.
  - Fix (needs the owner to approve Rust; see Toolchain): patch metal2vulkan to accept the device, or to emulate or degrade the missing feature. Rebuild reims-vgpu and QEMU from pinned source (builds on M3.2), and offer the patch upstream (steelbrain/reims-vgpu).
  - If the hardware cannot support Metal translation, document the exact missing capability, keep the M3.4 fallback, and close L-01 as "unsupported, proven".
  - AC (T2): setup and Terminal or Calculator run on the GTX 1050 Ti without `--gpu 2`, or a written proof of impossibility exists.
- M3.5 `-l -v`, `--set-default`, `--unregister`, `--list --online`, `--export`, `--import`, `--import-in-place`.

AC: two instances run in turn; headless install of Tahoe succeeds unattended (T2); each additional version either installs or is documented as unsupported with the reason.

### P4. Mac developer tooling

- M4.1 Post-sign-in provisioning hook: Homebrew (non-interactive).
- M4.2 `wsmac xcode install <Xcode.xip>` (reuse `wsm-install.sh`), `wsmac keychain` (import .p12 and profiles, unlock for codesign).
- M4.3 `--snapshot`, `--clone`.
- M4.4 `\\wsmac$\<instance>`, DNS/proxy inheritance, clock resync after host sleep, Git Credential Manager sharing, `pbcopy`/`pbpaste` from Windows side.

AC: `xcodebuild` builds a sample iOS app from `wsmac` on a fresh instance, for the Simulator and for device with signing disabled; `wsmac keychain` imports and uses a self-signed test certificate (T2). See section 10.

### P5. Performance

Measure first: add a latency and throughput harness (key-to-pixel, frames/s, idle CPU, API latency) and record a baseline before any change.

- M5.1 Frame path (TD-27 short term): fewer copies per frame, GPU swizzle, no PPM disk round trip.
- M5.2 Idle cost (TD-30): drop the 400 ms poll thread; measure idle CPU.
- M5.3 Setup time: event-driven waits replace fixed sleeps where measured slow.

AC: each change shows a measured gain against baseline on the owner's PC; no regression in T2.

### P6. UI and input

- M6.1 Manager app: instance list and status, settings for `.wsmacconfig`, clear setup errors with diagnostics export, visual refresh. Fix TD-51 (Install does nothing after choosing a new storage folder until restart).
- M6.2 Input (TD-26): Unicode/IME text input, non-US layouts, horizontal and smooth scroll.
- M6.3 Window management via accessibility APIs instead of synthetic drags (TD-24); dark mode and scaling robustness (TD-23).

AC: setup wizard regression (T2): choose a newly created storage folder, press Install, setup starts without restarting the app; owner's visual review (T3); input test matrix (US, one European layout with AltGr, one IME) passes (T2/T3).

### P7. iOS development (stage 2)

Shape depends on spike S2.7:
- If the Simulator works: Simulator window integration, performance tuning.
- Otherwise: iPhone deployment via QEMU USB passthrough (WinUSB/libusb), then Xcode wireless debugging after one USB pairing.

AC: a sample app runs on a Simulator or a real iPhone from Xcode inside WSMac (T2/T3).

### P8. Public release engineering (P8.1 to P8.3 before the first alpha)

- P8.1 Branding, README, legal notice (macOS licence, not affiliated with Apple or WSM), Apache NOTICE, third-party notices with exact revisions.
- P8.2 GPL source bundle per release (QEMU sources and patches, reims-vgpu revision), packaging fails if the bundle is missing.
- P8.3 Release workflow in GitHub Actions: build, package, checksums, draft release (publishing stays manual).
- P8.4 Code signing (needs an owner-purchased certificate or a signing service), update feed (TD-05 fixes: required digest or signature, private download dir), winget manifest (TD-46).

## 7. Agent workflow (option C)

### 7.1 Owner's loop

1. Owner runs the phase (for example "run phase P1"). I launch one workflow for that phase.
2. The workflow runs all milestones of the phase (7.2), updating `STATUS.md` as it goes.
3. It ends with a PR from `phase/Pn-<slug>` to `main`, a phase report in `docs/roadmap/reports/Pn.md`, and any open items in `HUMAN-QUEUE.md`.
4. Owner reviews the PR and the queue, merges, then starts the next phase.

### 7.2 Per milestone: plan, develop, test, review, re-plan

| Step | Agent (model) | Does | Output |
|---|---|---|---|
| Plan | planner (Opus) | Reads this roadmap, the architecture doc, STATUS, previous reports; writes a task plan following the writing-plans skill: small tasks, exact files, test first, explicit file ownership per task. | `docs/superpowers/plans/<date>-Pn-Mx.md` |
| Plan check | reviewer (Sonnet) | Checks the plan against the milestone ACs and the anti-goals; one revision round. | approved plan |
| Develop | implementers (Sonnet), parallel only for tasks with disjoint files | Test-driven: failing test, code, passing test; one commit per task on the phase branch (worktree per parallel task). | commits |
| Test | tester (Sonnet) | Clean build, full T0/T1 suite, the milestone's new tests; T2 only when the milestone requires it and the VM is available. | test log with exact commands and results |
| Review | reviewer (Opus), fresh context | Reviews the milestone diff for correctness, security, concurrency, regressions, and simplicity (ponytail-review). Findings ranked by severity. | review report |
| Fix | implementer (Sonnet) | Fixes high and medium findings; tester re-runs. At most 2 fix rounds. | commits |
| Close | orchestrator | Updates STATUS, appends findings and lessons that change later milestones; the next milestone's plan step reads them (the "re-plan"). | STATUS, report |

### 7.3 Test tiers

| Tier | What | Where | Who runs |
|---|---|---|---|
| T0 | Unit and headless tests (existing CHECK-macro style) | CI and local | tester, CI |
| T1 | Windows integration with fakes: HTTP API, fake `reims-ctl`, fake SSH/QMP servers | CI and local | tester, CI |
| T2 | Real VM on the owner's PC: setup, CLI conformance, app launch, side-by-side with WSM | local only, long (setup 40 to 60 min) | tester, whenever the milestone needs it (standing permission, section 10) |
| T3 | Human judgement: visual UI, iPhone, legal text | owner | owner, via HUMAN-QUEUE |

Results that only reached T0/T1 are reported as "not verified on a real VM".

### 7.4 Stop conditions and escalation

- A step fails after 2 fix rounds, an AC needs a decision, or a task needs anything in 7.5: write a `HUMAN-QUEUE.md` entry (what, why, options, recommendation), mark the milestone blocked, continue with milestones that do not depend on it.
- Planner finds the roadmap wrong for this milestone: write the proposed change to the report and the queue; do not silently change scope.
- Workflow size: one phase is about 5 to 8 agents per milestone. Phases with more than one milestone exceed the default 10-agent guideline; either the owner raises the limit or I launch one workflow per milestone within the phase.

### 7.5 Always human

- Installing toolchains or global packages, changing system settings (except the P0 toolchain approved in section 10).
- Merging to `main`, publishing releases, pushing tags, upstream PRs, anything posted publicly.
- Buying certificates or services; legal text sign-off.
- Deleting VM disks or user data outside the test instance.
- Pushing phase branches and opening PRs to xzZero/WSMac: allowed only if the owner grants it when approving this document (see section 10).

### 7.6 Files the loop maintains

- `docs/roadmap/STATUS.md`: phase, milestone, state (planned, in progress, blocked, done), last test results, links to plans and reports.
- `docs/roadmap/HUMAN-QUEUE.md`: open owner decisions, newest first.
- `docs/roadmap/reports/Pn.md`: per-phase report (what changed, tests by tier, review findings and their outcome, risks).
- `CHANGELOG.md`: user-facing changes.

## 8. Left to the builder

- Exact task breakdown, file layout of new code, test names, within the conventions above.
- Choice of SSH-forward vs QMP `hostfwd_add` for port forwarding (verify the reims-ctl netdev id first).
- Exact guest port-detection source and polling rate.
- Workflow script code for 7.2.

## 9. Calls made after the builder check (my calls; owner may override)

- **Feasibility gate.** WSM has never run on the owner's PC. M0.2 becomes a gate: install WSM 0.2.6 as published (0.2.5 failed: upstream regression #138), complete setup on `H:`, launch one app, with WSL2/Docker active. If it fails, the workflow stops and P0 to P8 are re-planned (RAM budget, Hyper-V coexistence, reduced-GPU path) before anything else runs.
- **Upstream mergeability is a soft goal.** Refactors in P0, P1 and P3 go ahead. Each phase starts by merging `upstream/main` into the phase branch; conflicts are resolved there, and if one costs more than a milestone it goes to HUMAN-QUEUE with a "cherry-pick only from now on" option.
- **Side by side means installed side by side, one VM running at a time.** 16 GB RAM does not allow two macOS VMs. T2 checks: both installed, each starts and stops cleanly, neither changes the other's files, ports, registry or associations.
- **P8.1 to P8.3 run as their own workflow on branch `phase/P8a-release-basics`,** started by the owner alongside P2. Ownership: P8a owns `packaging/`, `README.md`, `NOTICE`, `THIRD_PARTY_NOTICES.md`, `LICENSES/`, `.github/workflows/release.yml`; P2 must not edit those. The alpha is gated on owner sign-off of the legal notice (T3).
- **Guest-to-host channel is a spike at the start of P2** (before M2.4 and M2.5): test whether the guest reaches a host port through `10.0.2.2`; fall back to an SSH reverse forward (`ssh -R`) on the existing session. Either way the guest gets its own token, separate from the M1.1 token, delivered over SSH into a file readable only by the guest user.
- **M0.1 in place:** `git init` in `H:\Coding\WSMac`, fetch WSM's full history from `upstream`, check out its `main`, and commit the existing `AGENTS.md`, `CLAUDE.md`, `docs/` on top. Nothing in the folder is overwritten (no path overlap; verify first).

## 10. Owner decisions (2026-12-06)

- **Push and PRs: granted.** Agents push only to feature branches (`phase/*` or `feature/*`, created as needed) on github.com/xzZero/WSMac and open PRs. Agents never push `main`; a finished feature branch is merged to `main` through its PR by the owner. Tags and releases stay with the owner. The repo is private and was empty on 2026-12-06, so the owner seeds `main` once (P0 Task B1).
- **Tool locations.** Toolchain goes to `H:\Tools` where installers allow it (CMake, GitHub CLI, VS 2022 Build Tools); the Windows SDK and VS shared components still go to `C:`.
- **Toolchain: approved.** P0 installs with winget and verifies each tool: VS 2022 Build Tools (C++ workload, Windows SDK), CMake, GitHub CLI, WebView2 SDK; Inno Setup when P8 needs it. Rust: approved by the owner on 2026-12-07 ("you can go with rust if needed") for the M3.6 NVIDIA fix and M3.2. Install it to `H:\Tools\Rust`, with `RUSTUP_HOME` and `CARGO_HOME` pointing there; use the official rustup installer only, and verify its checksum. Any other new toolchain needs its own approval, for example MSYS2 for QEMU builds.
- **Real-VM tests (T2): standing permission.** Agents run T2 whenever a milestone needs it, on `H:`, one VM at a time.
- **Apple inputs: only Xcode download.** The owner downloads `Xcode.xip` to `H:` when the human queue asks; agents never handle Apple credentials. No Apple ID in the test VM, no iPhone, no paid developer account. Consequences:
  - P4 AC becomes: `xcodebuild` builds a sample iOS app for the Simulator and for device with signing disabled (`CODE_SIGNING_ALLOWED=NO`); `wsmac keychain` is tested with a self-signed test certificate.
  - P7 depends on spike S2.7. If the Simulator does not work, the iPhone path (USB passthrough, wireless debugging) is built but marked unverified until the owner has an iPhone and an Apple ID for the VM.
