# WSMac post-alpha: release train and roadmap plan

> **For agentic workers:** this is a multi-release roadmap, not a code plan. Each task below is
> started as its own branch and, when it is larger than S, gets its own task plan (superpowers
> writing-plans) before code. Use superpowers:subagent-driven-development or
> superpowers:executing-plans for that plan. Track state in `docs/roadmap/STATUS.md`.

**Goal:** after 0.1.0-alpha.1, the coordinator ships the next releases without more planning:
0.1.0-alpha.2, alpha.N drops as phases land, 0.1.0-beta.1 (P4, P5, P6 complete), 0.1.0 (P8 rest, unsigned), then 0.2.0
(iOS, USB/serial, Bluetooth). Every one of them is built and tested locally and published from the
local build.

**Owner request (2026-12-10):** "plan accordingly, so when the alpha is ready, you can start
shipping".

**How a release flows (owner policy 2026-12-10, "local builds through 0.2.0"):** feature branches
(`phase/*`, `feature/*`, `fix/*`) are verified locally (T1, plus T2 where the change touches the
guest), opened as draft PRs, and marked ready once (one CI run). The owner merges to `main`. For
each release the coordinator builds and packages it **locally** on a `release/<version>` branch
with the local release script (A2-13), which mirrors `release.yml`; runs all gates on the local
assets; creates the draft; and the owner publishes it. No release is rebuilt on the runner.
`release.yml` stays in the repository unchanged and is first used after 0.2.0.

**Owner policy (2026-12-10), verbatim:** "go with 1. but build and test offline, and use the
local build for release first. Then rebuild and test with github runner when actions available
again", then, the same day: "probably up to 0.2.0 we still have to build offline, as I want to
ship early". Option 1 = keep GitHub-hosted runners, spend few minutes. No self-hosted runner: the
PC is Windows 10 Home (no Windows containers).

**Inputs:** [roadmap design](../specs/2026-12-06-wsmac-roadmap-design.md) (P4 to P8),
[P5 plan](2026-12-08-P5-performance.md), [P6 plan](2026-12-08-P6-ui-input.md),
[UI settings plan](2026-12-08-UI-settings.md), P4 plan on `origin/phase/P4-devtools`
(`docs/superpowers/plans/2026-12-08-P4-devtools.md`, not on `main` yet),
[limitation.md](../../roadmap/limitation.md), [STATUS.md](../../roadmap/STATUS.md),
[HUMAN-QUEUE.md](../../roadmap/HUMAN-QUEUE.md), [alpha-checklist.md](../../release/alpha-checklist.md),
[alpha-notes.md](../../release/alpha-notes.md), issues #10 (Bluetooth) and #11 (USB, serial,
hardware protocols), PR #9 (WHPX), `.github/workflows/*.yml`.

## State on 2026-12-10 (verified)

- `main` = `c24d37e` (PR #15 Orchard style merged). Default branch `main`. Repository private
  (owner's decision).
- **v0.1.0-alpha.1** is published as a prerelease. It was built locally (L-811): the Actions quota
  was used up. `release.yml` is unchanged and has never run end to end (L-807). The release run on
  the `v0.1.0-alpha.1` tag push failed at once (quota).
- **In flight:**
  - `fix/l802-full-sources` (worktree `H:\Coding\WSMac-l802`): L-802 complete GPL sources, QEMU
    `roms/*` submodules and MSYS2 source packages (owner chose this option).
  - `feature/whpx-reset-state`, PR #9 (draft): L-224. On Windows 10, guest reboots end in
    `WHPX: Unexpected VP exit code 4` (baseline `45e34d4a`: 10 of 10 reboots). The first patch
    (`f5aee614`, two bit-identical runner builds) failed T2: 5 of 5 and 2 of 2 reboots still
    fault, in OVMF SEC. An offline investigation with local QEMU builds runs in
    `H:\Coding\WSMac-whpx` and `H:\Coding\whpx-src`.
  - `feature/reims-ctl-from-source` (L-810): reims-ctl and reims-util from the pinned runner
    build (run 48396306427, `reims_bin` pinned). It needs a second runner build to prove
    reproducibility, then a draft PR. Still open in it: the version check compares only
    `reims-ctl 0.1.0`.
- **Phases:** P0, P1, P2, P3 (except P3 Z1 close-out), P8a merged. P4 has a plan only
  (`phase/P4-devtools`, 4 doc commits, owner answers Q-P4-1 to Q-P4-3 recorded). P5 is all todo.
  P6 is partly done (U1, U3, U5 T1; UI plan option A and UI-B Orchard; owner T3 approved both).
- **Actions usage, 2026-12-06 to 2026-12-09** (`gh run list`, wall-clock minutes): CI 160 runs,
  814 min (push 129 runs / 587 min, pull_request 19 / 115, workflow_dispatch 12 / 111); QEMU
  build 16 runs, 341 min. Windows runners count double on private repositories, so this is about
  2,300 billed minutes in 4 days.

## Global Constraints

These apply to every task in this plan and to every agent the coordinator starts.

- **Git.** Agents push only `phase/*`, `feature/*`, `fix/*`, `docs/*`, `test/*` branches. Never
  push `main`, never push tags, never force-push. The owner merges PRs, pushes tags, publishes
  releases, and posts anything public (upstream PRs, issues on other repositories).
- **Build and release policy (owner, 2026-12-10): every release through 0.2.0 is local.** That is
  alpha.2, any alpha.N, beta.1, 0.1.0 and the 0.2.0 prereleases. For each:
  1. Build and test **locally**: full Release build and `ctest` 100 %, the packaging tests
     (`packaging/tests/*.ps1`), `tests/fork_hygiene_check.ps1`, the local release script
     (mirrors `release.yml`), `verify-release.ps1` on the local assets and on the downloaded
     draft, the GTX 1050 Ti guest test, T2 on Tahoe, Sequoia and Sonoma, and the installer test.
  2. **Publish the local build** (owner). No runner rebuild of any of these releases.
  3. Record each local release in L-811 (inputs copied, QEMU artifact run used).
  `release.yml` stays unchanged for after 0.2.0. **Drift risk:** the local script and
  `release.yml` can diverge; task A2-14 checks them against each other at every release and
  monthly.
- **Actions quota rule (option 1: hosted runners, few minutes).** Actions minutes are used **only**
  for: (a) QEMU re-pins, two `qemu-build.yml` runs whenever QEMU or its patches or lock change
  (for example the WHPX fix); (b) the second reims-ctl/reims-util runner build (L-810); (c) CI on
  PRs to `main`. Nothing else: no `release.yml` run, no CI dispatch, no CI on drafts or on pushes
  to `phase/**` or `main` after Q-CI, no runner job "to see". Verify locally first. While the quota
  is used up, no runner work at all. No self-hosted runner (Windows 10 Home, no Windows
  containers). Minutes per run: section 3, R-4.
- **Pin policy (owner 2026-12-08, confirmed 2026-12-10): QEMU and the reims binaries are
  runner-only pinned.** No temporary local pin. A shipped binary built from source (QEMU,
  reims-ctl, reims-util, their patches, `scripts/msys2-clang64.lock`, `scripts/reims-pins.env`)
  changes only this way:
  1. Development and first tests may use local builds (as the WHPX work does), but a local build is
     never pinned or shipped.
  2. Two `qemu-build.yml` runs on the same commit give bit-identical artifacts.
  3. T2 on that exact artifact: the Windows 10 WHPX start check, macOS boots on the GTX 1050 Ti
     with Metal 3, an app draws and takes input, plus the change's own test.
  4. Then `packaging/qemu-manifest.json` (`stripped_sha256`, `files`, `reims_bin`,
     `source_runs`) is updated in a PR that the owner merges.
  5. Local release builds take QEMU (and, after L-810, reims-ctl and reims-util) from the pinned
     runner artifact; `qemu-gate.ps1` fails closed on anything else. **Artifact backup:** Actions
     artifacts expire after 90 days, and every local release depends on them. Keep each pinned
     artifact (zip plus its `SHA256SUMS`) in `H:\WSMac-artifacts\<run id>\`, downloaded right after
     the run and checked against the manifest. Today: run 48134125829 (QEMU `45e34d4a`) and run
     48396306427 (reims-ctl `reims_bin`).
  So a QEMU change (the WHPX fix) ships in the **first local release after its two runner builds
  and re-pin**, never from a local QEMU build. WSMac's own binaries, the installer and the GPL
  bundle are built locally.
- **Share policy.** Only `H:\WSMac-share` is shared with macOS by default. Never share `C:` or
  put VM disks, test data roots or evidence on `C:` unless a task cannot work otherwise and the
  owner agrees.
- **No TCC writes.** Never write `TCC.db`, never script or click macOS privacy consent controls
  (Full Disk Access, Accessibility, Input Monitoring, Screen Recording). The owner clicks them.
  A design that needs a grant offers the owner a manual step or does without it.
- **Apple (owner, 2026-12-10: the owner has an Apple ID).** The owner downloads `Xcode.xip` to
  `H:` and signs in to Apple's site himself. If Xcode or the Simulator needs Apple services in a
  VM, the owner signs in there himself. Agents never type, store, log or see Apple credentials:
  they stop and ask, wait until the owner says the sign-in is done, and never screenshot or
  stream-capture a sign-in screen. No iPhone: device paths are not planned. Owner decisions on record: Q-P4-1 Command Line Tools and
  Homebrew are allowed in test VMs; Q-P4-2 keep WSM's silent Xcode licence acceptance in the
  Manager's drop-in install; Q-P4-3 one live Git credential test with the owner's Windows Git
  login, then the feature goes back off.
- **Scope decisions on record.** S2.7 iOS Simulator spike is deferred to P7; P7 is the
  Simulator path only. The WHPX fix is wanted but blocks nothing: it rides on the first local release
  after the quota returns only if its runner re-pin is done by then. CUDA / GPU compute (#12) is parked and out of this plan.
- **Agents and the VMs (owner, 2026-12-10: two VM lanes).** At most 5 agents in parallel, at most
  one agent per VM lane.
  - **Lane 1:** product tests through WSMac (wsmacd, Manager, `wsmac`, setups), 5 GB guest RAM,
    any GPU.
  - **Lane 2:** light tests only (CLI over ssh, serial, ESP32, the Raspberry Pi, BLE), 3 to 4 GB,
    started directly with `reims-ctl` outside WSMac (WSMac runs one macOS at a time, L-05, L-301),
    on the other GPU than lane 1 (`reims-ctl set <vm> --gpu <n>`). It uses its own instance
    (`sequoia-t` or `sonoma-t`, never the one lane 1 runs), its own QMP socket for USB
    `device_add usb-host`, and ssh with that instance's key and `known_hosts`. Lane 2 cannot use
    wsmacd routes, so WSMac product behaviour (Settings card, `/api/usb/*`, wizard) stays in lane 1.
  - **Memory check before each lane-2 start:** about 8.5 GB or more free physical memory gives
    4 GB; otherwise 3 GB if it still leaves the host about 1.5 GB after the guest; otherwise lane 2
    stays off (the owner may close Edge to free memory). Record the free memory in the evidence.
  - **Lane 2 runs only when no build runs** on the host (lane-2 agents and host agents coordinate
    through the coordinator). macOS setups stay exclusive: no lane 2, no builds, no other VM
    during a setup (L-18). P5 benchmarks stay exclusive-host.
- **Off limits unless the task says so:** the owner's WSM install (`H:\software\WSM`), the
  owner's `dist` folder, `H:\Coding\WSMac-whpx`, `H:\Coding\whpx-src`, `H:\Coding\WSMac-l802`
  (owned by their in-flight agents).
- **Tools:** CMake `H:/Tools/CMake/bin`, GitHub CLI `H:/Tools/GitHubCLI/gh.exe -R xzZero/WSMac`,
  VS Build Tools `H:/Tools/VS2022BuildTools`, MSYS2 `H:\Tools\msys64`, Rust `H:\Tools\Rust`. Any
  new toolchain, driver or global package needs the owner's yes.
- **Test tiers (spec 7.3):** T1 host (unit and integration with fakes, also UI JS tests); T2 real
  guest on the owner's PC; T3 owner review. A result that reached only T1 is reported as "not
  verified on a real VM".
- **Every new or changed limit** goes into `limitation.md` under its phase heading; every fixed
  one moves to "Resolved" with its commit.

## Task format

Each task gives: **Scope**, **Depends**, **Test** (T1/T2/T3), **Owner** (decisions or steps),
**Size**, **Accept**. Sizes are agent time including T2: **S** up to half a day, **M** 1 to 2
days, **L** 3 to 5 days, **XL** split before starting. A full macOS setup is 40 to 60 min of VM
time and blocks the whole host (both VM lanes).

---

## 1. Release train

| Release | Theme | Entry | Content (task IDs) | Owner |
|---|---|---|---|---|
| **0.1.0-alpha.2** | alpha.1 follow-ups, built locally (QEMU unchanged, pin `45e34d4a`) | L-802 merged (no quota needed) | A2-1, A2-4 to A2-13 | Merge, publish the local build, L-802 sign-off, installer test method |
| **Runner-only items** (no own release) | WHPX re-pin (if a fix exists), reims-ctl and reims-util from source (L-810) | Actions quota back (assumed early January 2027; the owner may switch accounts); Q-3/Q-4 merged | A2-2, A2-3, Q-1 to Q-5 | Re-pin merge; they ride on the first local release after the quota returns (0.1.0 if it is not cut yet) |
| **0.1.0-alpha.N** (optional) | One drop per merged phase (P4, then P5/P6) | That phase's Z1 done | the phase | Decide per drop whether to ship (one VM day, no Actions minutes) |
| **0.1.0-beta.1** | Feature-complete stage 1 | P3-Z, P4, P5, P6 merged | P3-Z, P4-*, P5-*, P6-*, B-1 to B-4 | Windows 11 coverage choice |
| **0.1.0** | First non-prerelease | beta.1 gates passed and its testing found no open blocker (no fixed wait) | P8-4 to P8-7, R-5 | RTX 3080 test; repository visibility; legal re-sign |
| **0.2.0-alpha.1** | iOS Simulator (P7) and USB/serial (#11) | 0.1.0 out; P7, H11 spikes done (they start during beta.1 testing) | P7-*, H11-* | Xcode sign-ins; devices connected |
| **0.2.0-alpha.2** | Bluetooth (#10) | H11-1, H11-2 merged; H10 spike done | H10-* | Bluetooth adapter (connected) |

### Standard release gates (every release)

A release ships only when all of these pass. Record the evidence in a per-release checklist copied
from [alpha-checklist.md](../../release/alpha-checklist.md) (`docs/release/<version>-checklist.md`).
All gates run on the **local** build (owner policy, through 0.2.0).

1. **Build and tests.** Full Release build outside the worktree, `ctest` 100 %, packaging tests,
   hygiene check, on the release commit. CI was green on each merged PR (no extra run).
2. **Assets.** The local release script (A2-13; QEMU and reims binaries from the pinned runner
   artifacts in `H:\WSMac-artifacts`, QEMU gate, Inno Setup 6.7.1 pinned,
   `make-source-bundle.ps1`, `build-release.ps1`, `SHA256SUMS`), after the drift check (A2-14)
   passed; draft created with `gh release create --draft`. Four assets (`WSMac-<v>-win64.zip`,
   `WSMac-Setup-<v>.exe`, `WSMac-<v>-gpl-sources.zip`, `SHA256SUMS-<v>.txt`).
3. **`verify-release.ps1`** on the downloaded draft: every check PASS (installer SKIP allowed:
   innoextract cannot read Inno 6.7 setups).
4. **GTX 1050 Ti guest test** on the shipped QEMU from the package: Metal 3 on "GeForce GTX 1050
   Ti", an app draws and takes input, no manual `--gpu 2`.
5. **T2 per supported macOS.** Tahoe 26: fresh install from the release build when setup,
   provisioning, QEMU or reims-ctl changed; otherwise a smoke run. Sequoia 15 and Sonoma 14:
   smoke run on the kept instances (`sequoia-t`, `sonoma-t`): start, `wsmac sw_vers`, one app,
   Metal 3, stop. A full reinstall of a version only when its setup path changed.
6. **Installer install, update and uninstall test** (task R-1) on the release installer.
7. **Security review** of every change since the previous release's review, with each finding
   fixed or recorded as an accepted limit.
8. **Release notes** (`docs/release/<version>-notes.md`) match the release and its known issues.
9. **Owner steps:** merge, tag or dispatch, approve notes, publish; re-sign `docs/LEGAL.md` only if
   it changed; confirm notices if a pin changed (`THIRD_PARTY_NOTICES.md`, `QEMU-SOURCES.txt`).

Release-specific gates are listed per release below.

### 0.1.0-alpha.2

- **Entry:** L-802 (A2-1) merged. The Actions quota is **not** an entry criterion (local-first
  policy).
- **Contents:** L-802 full sources; the fix batch A2-4; window buttons per macOS version (A2-5);
  Orchard leftovers (A2-6); CI minute savings (Q-CI); doc housekeeping (A2-10). QEMU stays the
  pinned runner build `45e34d4a` (no QEMU change in a local-build release). reims-ctl and
  reims-util stay the WSM 0.2.6 copies approved for local builds (L-811); the pinned-source build
  (A2-3, L-810) needs its second runner build and rides on the first local release after the quota returns.
- **Extra gates:** the Tahoe fresh install covers the open P3 checks (A2-8); the installer test
  (R-1) and the storage-folder regression (L-04) run on the local installer; L-811 gets an entry
  for alpha.2. L-224 stays a known issue in the notes ("the fix ships once its QEMU build is pinned
  from the release runner").
- **Owner:** approve the L-802 bundle; publish the local
  build.

### Runner-only items (ride on the first local release after the quota returns)

The quota returns next month (assumed early January 2027; the owner may switch accounts). There is
no dedicated release for these items and nothing waits for them.

- **Items:** the WHPX fix (L-224) only if a fix with a root cause passed T2 on local builds; reims-ctl
  and reims-util from the pinned runner build (L-810; closes L-803, L-804 and the WSM 0.2.6 copy in
  L-811).
- **Entry:** Q-3 or Q-4 merged (two identical runner builds, T2 on the runner artifact, re-pin,
  artifacts backed up on `H:`).
- **Release:** whichever local release is cut next (likely 0.1.0 or 0.2.0-alpha.1). That release
  adds the full T2 on Tahoe, Sequoia and Sonoma (QEMU and reims-ctl changed) and, with WHPX, the
  reboot test (10 guest reboots, no exit 4) on the shipped package.

### 0.1.0-alpha.N (optional drops)

- **Entry:** a phase (P4, then P5 and P6 together or apart) is merged with its Z1 report.
- **Gates:** the standard gates. A drop with no pin change and no setup change needs only the smoke
  runs in gate 5.
- **Owner:** decide per drop; each drop costs about 120 billed Actions minutes and one VM day.

### 0.1.0-beta.1

- **Entry:** P3-Z, P4, P5 and P6 merged. L-224 does not block
  beta.1 (shipped, or still a known issue with the automatic restart).
- **In parallel with beta.1 testing (owner, 2026-12-10):** the 0.2.0 host work starts: P7-S1 prep
  (`wsmac` Simulator helpers, streamer design notes), H11-1 and H10-1 spike prep (scripts, device
  lists, the adapter's chipset ID read on Windows). Their T2 parts queue in the VM lane behind the
  beta.1 gates.
- **Contents:** everything in P4, P5, P6; the multi-instance fixes B-1 (L-302, L-317, L-319); the
  fix-later limits marked "beta.1" in section 6; Windows 11 T1 coverage (B-3).
- **Extra gates:** the P6 input matrix (N4) and the owner's T3 visual review of the Manager; the
  P4 acceptance run (P4-A1); P5's before/after numbers in `reports/P5.md`.
- **Owner:** Windows 11 option (R-3); T3 reviews; Xcode download for P4.

### 0.1.0

- **Entry:** as soon as its gates pass after beta.1 (owner, 2026-12-10: no fixed wait), with no
  open blocker issue from beta.1 testing.
- **Contents:** P8 rest without signing (owner, 2026-12-10: "skip this"): notices for maclator
  and rebar (L-805), the long-paths decision (L-113), upstream offers; the winget manifest only if
  the repository is public by then. Unsigned, updater off (L-115 accepted through 0.2.0).
- **Extra gates:** the release notes document the SmartScreen warning ("Windows protected your
  PC": More info > Run anyway) and the checksum check; **the owner's RTX 3080 installer test
  (R-5)** on the 0.1.0 release candidate, with its evidence
  reviewed. 0.1.0 is the first release after the post-alpha phases (P3-Z, P4, P5, P6, P8 rest),
  so R-5 runs here (owner, 2026-12-10: "later after post alpha").
- **Owner:** R-5; repository visibility (winget needs anonymous downloads); legal re-sign.

### 0.2.0-alpha.1 and 0.2.0-alpha.2

- **0.2.0-alpha.1:** P7 iOS Simulator path, plus #11 USB passthrough hardening, serial console and
  ESP32 flashing and USB-JTAG (H11-1 to H11-4). Gate: the H11 T2 per device (section 5) and the
  P7 acceptance on the Simulator.
- **0.2.0-alpha.2:** #10 Bluetooth with the connected adapter: BLE scan, connect and pairing with
  the ESP32 boards (H10). Can merge into 0.2.0-alpha.1 if both are ready together.

### Timeline (dated, reworked 2026-12-10)

Weeks start Thursday 2026-12-10. Assumptions: two VM lanes; local builds for every release; no
wait between beta.1 and 0.1.0; the Actions quota returns in early January 2027. Items marked
**[owner]** depend on an owner step and can slip their date. **Dec 24 to Jan 1: holidays may
reduce the owner's availability** (merges, T3 reviews, clicks, purchases).

| Week | Dates | Release (target) | Main work |
|---|---|---|---|
| 1 | Thu Dec 10 to Wed Dec 16 | **alpha.2 ~Dec 15 to 17** | A2-* fix batch, L-802, R-1, R-2 (lane 2), local release script, A2-8 Tahoe install; WHPX investigation (lane 1, background) |
| 2 | Thu Dec 17 to Wed Dec 23 | | P3-Z; P4 start: D1/D2, X1 **[owner: Xcode download]**; P5 Q1/H1/H2 baseline; P6 U2/U4/N1/N3 host work; B-1 code |
| 3 | Thu Dec 24 to Wed Dec 30 (holidays) | | P4 K1/V1/V2/E*; P5 F1-F3, D1/D2 (exclusive-host benchmark windows); P6 X0, N2, G1 |
| 4 | Thu Dec 31 to Wed Jan 6 | **beta.1 ~Jan 4 to 7** | P4-A1, P5 W1-W4 setup run, P6 N4/G2/Z1 **[owner: T3 reviews]**; 0.2.0 host prep (P7, H11, H10 chipset ID) during beta testing |
| 5 | Thu Jan 7 to Wed Jan 13 | **0.1.0 ~Jan 8 to 11**; runner-only items if the quota is back | Q-3/Q-4 re-pins (early January); P8-5/6/7 (host work done during beta); R-5 **[owner: RTX 3080 test]**; H11-1/H11-2 |
| 6 | Thu Jan 14 to Wed Jan 20 | **0.2.0-alpha.1 ~Jan 18 to 21** | P7-S1, P7-A (lane 1); H11-3 Pi serial, H11-4 ESP32 (lane 2) |
| 7 | Thu Jan 21 to Wed Jan 27 | **0.2.0-alpha.2 ~Jan 25 to 28** | H10-1 **[owner: Bluetooth adapter chipset; a kext needs a yes]**, H10-2, H10-3 BLE with the ESP32 boards (lane 2) |

**Where this differs from the owner's targets, and why:**

- **beta.1 Jan 4 to 7, not Dec 31.** P4, P5 and P6 rest need about 12 to 15 days of lane-1 T2
  (P4's eight T2 tasks and acceptance run, P5's benchmark windows on an exclusive host, P6's input
  and scaling runs), and lane 1 is free for them only after alpha.2 (Dec 17). With the holidays
  that ends in the first week of January. Dec 31 is reachable only if P4-W0 and P6-W1 are cut.
- **0.1.0 Jan 8 to 11, earlier than Jan 7 to 14's end:** with signing skipped (no purchase, no
  P8-2, no updater test), 0.1.0 needs only P8-5/6/7 (small host tasks done during beta) and R-5,
  so it can follow beta.1 within days. R-5 is the one owner step that can slip it.
- **0.2.0-alpha.1 Jan 18 to 21** and **0.2.0-alpha.2 Jan 25 to 28** keep the owner's windows,
  shifted by the beta.1 change; lane 2 carries the device tests, so they do not wait for lane 1.
- **Runner-only items** have no slot: they ride on 0.1.0 if the quota is back by about Jan 6 (two
  runner builds plus a T2 day), else on 0.2.0-alpha.1.

**Risk:** P4, P5, P6 and P7 all need lane 1, and setups and benchmarks need the whole host. If
lane 1 slips, cut scope (P6-W1, the IME part of P6-N2, P5-F3, H11-4 beyond the ESP32 boards)
before moving dates; the owner decides.

---

## 2. When the Actions quota resets

Releases do not wait for this. The runner is needed only for runner-only pins (QEMU re-pins and
the L-810 second build) and for PR CI. No release is rebuilt on the runner; `release.yml` is not
run before 0.2.0 is out.

**Before the reset (local, free):**

- [ ] **Q-1 Reset date.** Owner reads the reset date and plan (Free 2,000 or Pro 3,000 included
  minutes; Windows counts double on private repos) in GitHub Settings > Billing and tells the
  coordinator. Size: owner, 5 min.
- [ ] **Q-2 Lock liveness.** Check every URL in `scripts/msys2-clang64.lock` and the pinned
  GitHub archives with a HEAD request from this PC (read-only). A missing package means the runner
  build would fail: refresh the lock and plan a re-pin before spending runner minutes (L-808).
  Test: T1. Size: S. Accept: a list of 101 package URLs and the archives, each 200, or the
  missing ones named.
- [ ] **Q-CI CI minute savings** (section 3, R-4) merged to `main` before the reset, so the new
  budget is not spent on duplicate runs.
- [ ] **Artifact backup.** Runs 48134125829 and 48396306427 are in `H:\WSMac-artifacts\` with
  hashes checked against `qemu-manifest.json` (they expire 90 days after their runs).
- [ ] **Branches ready:** A2-3 (L-810) rebased on `main`, verified locally, draft PR. A2-2: the
  WHPX patch passed its T2 plan on a local QEMU build (else the re-pin carries only L-810).

**After the reset (runner):**

- [ ] **Q-3 reims-ctl second build.** One `qemu-build.yml` dispatch on `feature/reims-ctl-from-source`.
  Accept: artifact bit-identical to run 48396306427 (all files and `SHA256SUMS`), so `reims_bin`
  stays as pinned. If WHPX is ready (A2-2 passed), do Q-4 instead and skip this step (Q-4 builds
  both). About 35 min wall, 70 billed.
- [ ] **Q-4 Runner pin for the WHPX fix (if A2-2 passed on local builds).** On one branch with
  the final WHPX patch and the L-810 change: two `qemu-build.yml` dispatches, bit-identical; back
  up the artifact to `H:\WSMac-artifacts\`; T2 per pin policy on the artifact (Windows 10 reboot
  test from the WHPX report: 10 guest reboots with no exit 4, cold starts, GTX 1050 Ti Metal 3);
  update `qemu-manifest.json`; PR; owner merges. About 140 billed min.
- [ ] **Q-5 PR CI.** The PRs of A2-3 and Q-4 run CI once each when marked ready; nobody
  dispatches CI. Accept: green before the owner merges.

The next local release (A2-13 script) then takes the new pins.

**Budget for the catch-up:** two QEMU builds (about 140 billed min) plus about 2 PR CI runs
(about 36). About 180 billed min. Without WHPX: one build (70) plus one PR CI (18).

---

## 3. Release follow-ups

### R-1 Installer install, update and uninstall test (L-06, L-809)

Owner decision (2026-12-10): run it on **this PC**, installed on `H:`.

- **Scope:** a script `tests/t2/installer-t2.ps1` and a run per release:
  1. **Stop** the dev `dist` WSMac (Manager, `wsmacd`) and its VMs, by their own quit path (P5-Q1
     route when it exists, else the tray Quit). They share API port 17521 and the single-instance
     lock with the installed build. Never delete or change anything in `dist`.
  2. **Snapshot before install** (to `H:\WSMac-installer-t2\<version>\before\`): HKCU
     `Software\Microsoft\Windows\CurrentVersion\Uninstall` (all entries), the user PATH,
     HKCU `...\Run` and `...\RunOnce`, the Start menu folders (per-user and all-users listing),
     file associations (`HKCU\Software\Classes` for `.dmg`, `.pkg`, `.app` and WSMac's ProgIDs,
     plus `UserChoice`), and WSM's uninstall entry and install folder timestamps.
  3. **Install** `WSMac-Setup-<v>.exe` silently with a log into an `H:` folder
     (`/DIR=H:\WSMac-installed`), so the data root (the install folder, L-11) is on `H:` too; the
     storage folder for any VM goes to `H:\WSMac-installed-store`.
  4. **First run:** start the Manager from the Start menu entry; Settings open; `wsmac --version`
     and `wsmac --status` in a new console; the storage-folder regression (L-04): choose a new
     storage folder, press Install, setup starts, cancel during Downloading (L-106). A full macOS
     install is not part of R-1 (A2-8 covers it).
  5. **Update install** of the same installer over a running `wsmac` session: the session is
     closed (L-809).
  6. **Uninstall** with a log, then **snapshot after** and **diff**: every change from step 2 is
     reverted except the documented user data (the data root's macOS data as the uninstall log and
     release notes say); WSM's entries unchanged.
  7. Restart the dev `dist` WSMac afterwards only if it was running before.
- **Depends:** a compiled installer; **both VM lanes free** (the dev VMs and any lane-2 VM are stopped), so it runs
  after the WHPX work (A2-2) releases the VM. First run on alpha.1's local installer
  (`H:\WSMac-release\0.1.0-alpha.1\`), then on each release draft.
- **Test:** T2 (Windows; no macOS install). **Owner:** look at the installer screens (T3).
- **Size:** M (script and first run), S per release. **Accept:** script output PASS for every
  check, the before/after diff saved, only documented user data left, WSM unchanged.

### R-2 File-access probe on Sequoia and Tahoe (L-314)

- **Scope:** owner turns on Full Disk Access for `/usr/libexec/sshd-keygen-wrapper` (or "Allow
  full disk access for remote users" where shown) in `sequoia-t` and `wsmac-default`; the agent
  checks before and after: `wsmac --enable-file-access` opens Privacy & Security > Full Disk
  Access (`Privacy_AllFiles` URL) on 15 and 26, the probe says `off` then `on`, a new ssh session
  sees the change without a reboot, and `wsmac cat` works in `H:\WSMac-share`. The wizard step
  after a fresh install and its skip on repair are covered by the Tahoe fresh install (A2-8).
- **Depends:** VM lane 2 (memory check first). **Test:** T2. **Owner:** the switch (no automated clicks). **Size:** S.
- **Accept:** L-314 "Not verified" items 1 to 3 checked on 15 and 26; the entry updated.

### R-3 Windows 11 coverage (no Windows 11 host)

- **Options (owner decides):**
  - (a) **T1 on a Windows Server 2025 runner** (`windows-2025`, Windows 11 24H2 code base): a
    second CI job, run by hand before a release. Covers build and headless tests, not WHPX or a
    guest. About 20 billed min per run. Outside the owner's minutes rule, so only with the owner's
    yes.
  - (b) **Testers with Windows 11** run the release on their PC and report with the diagnostics
    export (P6 U4). Needs testers with repository access while the repo is private.
  - (c) **Dual boot Windows 11 on a spare drive of this PC** (the i5-8400 is on Microsoft's
    Windows 11 CPU list; TPM state not checked). Full T2 on Windows 11, but owner time, a licence
    and a disk.
  - (d) Accept: state "tested on Windows 10 22H2 only" in the notes.
  - (e) If the owner's RTX 3080 PC turns out to run Windows 11, R-5 step 11 gives Windows 11 WHPX
    data for 0.1.0 (its Windows version is unknown).
- **Recommendation:** (d) through beta.1; (e) if it applies, else (b) or (c), before 0.1.0; (a)
  only if the owner allows the extra minutes. Size: S for (a).

### R-4 Actions minutes budget (task Q-CI)

- **Minutes per run** (measured 2026-12-06 to 2026-12-09 with `gh run list`, wall clock; billed =
  2 x wall for Windows runners on a private repository):

  | Run | Wall min | Billed min | When it runs after Q-CI |
  |---|---|---|---|
  | `ci.yml` (build and headless tests) | 6 to 12, typical 9 | about 18 | PR to `main` marked ready, each later push to it |
  | `qemu-build.yml` (QEMU only) | 22 to 37, typical 30 | about 60 | twice per QEMU change, by hand |
  | `qemu-build.yml` with reims-ctl and reims-util (L-810) | 35 | about 70 | same; once more for L-810 |
  | `release.yml` (estimate, never completed) | 50 to 70 | 100 to 140 | not run before 0.2.0 is out |

- **Pattern seen:** push runs on `phase/**` were 72 % of CI minutes (129 runs, 587 min); 12
  dispatch runs (111 min) repeated PR runs on the same commits; QEMU builds ran on every push that
  touched a build file (9 push runs, 212 min).
- **Changes (one PR, `.github/workflows/` only):**
  1. `ci.yml`: drop `push` on `phase/**` and on `main`; keep `pull_request` to `main` (owner
     policy: CI on PRs only). A merge commit then has no own run; the release gate 1 builds it
     locally.
  2. `ci.yml`: `pull_request` types `opened, synchronize, reopened, ready_for_review`, and the job
     skips draft PRs (`if: github.event.pull_request.draft == false`).
  3. `ci.yml`: `paths-ignore: ['docs/**', '**/*.md']` for `push` and `pull_request`. If branch
     protection ever requires the CI check, use a path check inside the job instead, so docs PRs
     are not blocked.
  4. `ci.yml` concurrency group `wsmac-ci-${{ github.head_ref || github.ref }}` with cancel in
     progress.
  5. `qemu-build.yml`: drop the `push` trigger; `workflow_dispatch` only (two runs per pin change).
  6. `dependabot.yml`: `interval: monthly`, one grouped PR.
  7. Coordinator rule (no file): no CI dispatch; PRs stay draft until ready; no `release.yml`
     run before 0.2.0.
- **Expected effect:** on last week's pattern, from about 2,300 to about 400 billed min per 4 days
  of heavy work. **Budget per month** after Q-CI: about 2 `qemu-build` runs per QEMU change (120
  to 140 billed) plus PR CI (about 18 per ready PR and per later push to it). Example: 10 PRs with
  one fix push each and one QEMU change: 20 x 18 + 140 = about 500 billed min. A month with no
  QEMU change: about 360.
- **Accept:** a docs-only PR starts no CI run; a draft PR starts none; marking it ready starts one.

### R-5 Owner-run installer T2 on the RTX 3080 PC

Owner (2026-12-10): "I have 3080, at some point I want to test the installer with it".

- **Why:** a fresh install from `WSMac-Setup-<v>.exe` on a PC without the dev setup. It covers the
  installer install and uninstall test that alpha.1 skipped (L-06, L-809), checks that the Pascal
  patch path (`metal2vulkan-pascal.patch`, quad control only with maximal reconvergence) does not
  regress newer NVIDIA GPUs (Ampere), and, only if that PC turns out to run Windows 11 (its
  version is unknown), gives the only Windows 11 WHPX data (L-224, R-3).
- **Gate:** 0.1.0, the first release after the post-alpha phases (owner 2026-12-10: "later after
  post alpha"). Not a gate for alpha.2 or beta.1. **Test:** T2, run by the owner.
  **Agent part:** write `docs/release/rtx3080-test.md` (the steps below, adapted to the release)
  and a helper `tests/t2/collect-evidence.ps1` that zips the evidence into one file; review the
  evidence and record the result in the release checklist and `limitation.md`. **Size:** S agent,
  about 2 to 3 h owner (mostly the macOS download and install).
- **Before:** the PC needs virtualization on in the firmware, "Windows Hypervisor Platform" turned
  on in Windows Features (administrator; WSMac's requirements in the release notes), at least 16 GB
  RAM and about 100 GB free on a non-system drive if possible. Nothing from the dev PC is copied.

**Steps for the owner** (on the RTX 3080 PC):

1. Write down Windows version (`winver`) and the NVIDIA driver version (NVIDIA app or Device
   Manager). Screenshot both.
2. Download the release's `WSMac-Setup-<v>.exe` and `SHA256SUMS-<v>.txt`. In PowerShell:
   `Get-FileHash .\WSMac-Setup-<v>.exe` and compare with the file. Screenshot.
3. Run the installer with default choices. Screenshot each page. Then open a **new** PowerShell
   and run `wsmac --version`. Screenshot.
4. Open WSMac. Choose a storage folder on the large drive. Leave the GPU on automatic. Install
   Tahoe 26 (about 20 GB download, 40 to 90 min). Screenshot the end screen ("macOS is ready").
5. In Settings > Resources, screenshot the Graphics row (which GPU was chosen automatically).
6. Open Terminal and Calculator from WSMac; type in both. Screenshot.
7. In PowerShell: `wsmac uname -a`, `wsmac sw_vers`, and
   `wsmac system_profiler SPDisplaysDataType > $HOME\Desktop\displays.txt`. The file must show
   "Metal Support: Metal 3" on the RTX 3080.
8. File access: follow the setup step or Settings > Storage to turn on Full Disk Access for
   `/usr/libexec/sshd-keygen-wrapper` (you click it yourself). Put a file `hello.txt` in the
   shared folder (`WSMac-share` on the data drive), then in PowerShell from that folder:
   `wsmac cat hello.txt`. Screenshot.
9. Settings: change one Network setting and one Resources setting, restart macOS when asked,
   check it applied. Screenshot.
10. Optional: install Sequoia 15 or Sonoma 14 as a second instance:
    `wsmac --install --version sequoia --name sequoia-t --accept-license`, then repeat step 7 with
    `sequoia-t` set as default first (`wsmac --set-default sequoia-t`, macOS stopped), then set
    the default back.
11. **Only if this PC runs Windows 11 (L-224):** restart macOS 10 times from the Apple menu
    (Restart), waiting for the desktop each time. Note how many restarts showed WSMac restarting
    the runtime by itself or a stop. The logs (step 13) hold `qemu.log` with any
    `WHPX: Unexpected VP exit code 4`.
12. Uninstall WSMac from Windows Settings > Apps. Then check: the WSMac folder in
    `%LOCALAPPDATA%\Programs` is gone or holds only what the release notes say is kept (the macOS
    data); `wsmac` is no longer found in a new PowerShell; no WSMac entry in Apps. Screenshot.
    Delete the macOS data folder yourself afterwards if you do not want to keep it.
13. **Before step 12**, run the helper or copy by hand: the WSMac `logs` folder from the data
    root (and each instance's `logs` folder under the storage folder) into one zip.

**Evidence to send back:** the screenshots; `wsmac --version` output; `displays.txt`
(`system_profiler SPDisplaysDataType`); the logs zip; Windows and NVIDIA driver versions; the
step 11 count if run. Do not send `api-token`, `guest\password` or `id_ed25519` files (the
helper leaves them out).

- **Accept:** install, setup, Metal 3 on the RTX 3080, GPU automatic picked it, CLI, settings and
  file access work, uninstall leaves only the documented user data; on Windows 11, the L-224 count
  is recorded (any exit 4 becomes a Windows 11 entry in L-224). Any failure becomes a limitation
  entry and blocks the gate until fixed or accepted by the owner.

---

## 4. Phases

### 4.0 alpha.2 work (A2-*)

- **A2-1 L-802 full GPL sources** (in flight, `fix/l802-full-sources`). Scope: `roms/seabios`,
  `roms/edk2`, `roms/ipxe` archives pinned by SHA-256, MSYS2 CLANG64 source packages for the
  shipped DLLs from `msys2-clang64.lock`, `verify-release.ps1` and `make-source-bundle.ps1`
  updated. Test: T1 (packaging tests, a local bundle build). Owner: approve the bundle content
  and size. Size: M. Accept: `verify-release.ps1` GPL check covers the new parts; L-802 moves to
  Resolved; checklist item ticked.
- **A2-2 WHPX exit 4 on Windows 10 reboots** (in flight, PR #9, L-224). Scope: finish the offline
  investigation with local QEMU builds; a new patch must pass the report's T2 plan on a local
  build first (guest reboots of `wsmac-default` and `sonoma-t`: 0 exit 4 in 10 reboots; cold
  starts clean; Metal 3 on both GPUs). Local QEMU builds only for development; the fix ships only
  through Q-4 (two runner builds, re-pin) and then in the first local release after the quota returns, never from
  a local QEMU build. Depends: VM lane 1. Test:
  T2. Owner: re-pin merge. Size: L (open-ended). **Time box (owner, 2026-12-10): it blocks nothing;
  without a root cause by the quota's return it skips that release** and continues as
  background VM-lane work for a later drop. Accept: L-224 fixed and re-pinned, or a written "not
  fixed yet" with the restart mitigation, and the WX row updated.
- **A2-3 L-810 reims-ctl from source** (in flight, `feature/reims-ctl-from-source`). Scope: Q-3
  second build; the version check also compares the commit or full version (`reims_contract.hpp`);
  draft PR. Test: T1, plus a T2 smoke (start, stop, `gpus`, `list --json` on `sonoma-t`) with the
  pinned binaries in a test copy. Size: S after Q-3. Accept: L-803, L-804, L-810 Resolved.
- **A2-4 Fix batch (host-only).** One branch `fix/alpha2-batch`, one commit per item, each with a
  failing test first:
  - L-211: refuse `code` when its folder is on a drive the guest can write.
  - L-214: the port forwarder also probes `[::1]:p`.
  - L-227: `wsmac` clears an inherited "ignore Ctrl+C" at start (`SetConsoleCtrlHandler(nullptr, FALSE)`).
  - L-318: `/api/setup/key` and `/api/setup/frame` use the selected instance's QMP socket.
  - L-118: free space from the nearest existing parent; socket tests remove their folders.
  - L-201: CMake finds bash on PATH and fails configure when shell tests cannot run.
  - L-17: remove WSM's Discord link from the issue template (owner decision 2026-12-10: remove).
  Test: T1 each; T2 recheck of L-211, L-227 and L-318 rides on A2-8. Size: M. Accept: each limit
  Resolved with its commit.
- **A2-5 Window buttons per macOS version** (L-313, L-119; pulled forward from P6 C1 and P3 V1).
  Scope: `MacosProfile` gets window geometry (V2 T2 measured values: Sequoia Calculator 18.5,18.5;
  Sonoma and Terminal 13.5,13.5; buttons 20 apart); `window_streamer.cpp` reads the instance's
  profile instead of Tahoe constants; Alt+F4 and taskbar close click the close button. Test: T1
  (profile and hit tests), T2 on all three versions: close, minimise, zoom from Windows, Alt+F4,
  taskbar close. Depends: VM lane 1. Size: M. Accept: L-313 and L-119 Resolved; P6 C1 done.
- **A2-6 Orchard leftovers.** Scope: number steppers, sub-page chevrons, library three-dot menu in
  the Orchard style; keyboard-only and Narrator pass over the Manager (both styles). Test: T1 JS
  tests, T2 on the Manager (no VM needed), T3 owner screenshots. Size: S. Accept: owner T3 OK;
  findings fixed or logged.
- **A2-7 Security review since the last review.** Scope: the settings work (`.wsmacconfig`
  writes, proxy, file access), dynamic resources (storage move, disk grow), the guest fixes
  (L-320, L-323, L-324), Orchard, L-802 scripts, L-810 gate, A2-4, A2-5, Q-CI workflow changes.
  The P3-P8a review is done (`reports/security-review-P3-P8a.md`). Test: review report with a
  Fixed-in line per finding. Size: M. Accept: report in `docs/roadmap/reports/`, high and medium
  fixed.
- **A2-8 Tahoe fresh install and P3 checks on the alpha.2 build.** Scope: from the release build
  (installed by R-1, or the zip): headless `wsmac --install --version tahoe --name tahoe-2
  --accept-license` with the Manager closed (L-308), Ctrl+C during Download then rerun (L-308,
  L-106), `provision.log` shows the setup stick, acks, `wsm-pick-disk: chose diskN` (L-304, L-306
  a), no `timed out` (L-105), the file-access wizard step (L-314 item 4), an app launch,
  `wsmac uname -a`, the I3 checks on `wsmac-default` (L-303), then `--unregister tahoe-2`. Needs
  about 60 GB free on `H:`. Depends: VM lane 1, exclusive host. Test: T2. Size: M. Accept: the checklist
  Tahoe item ticked; listed limits updated.
- **A2-9 GTX 1050 Ti test on the shipped QEMU** (L-01, L-309, M3.6-F Step 4, M3.6-G G4). Scope:
  gate 4 on the alpha.2 package; remove the manual `--gpu 2` step from docs. Size: S.
  Accept: L-01 and L-309 Resolved.
- **A2-10 Doc housekeeping.** Scope: move resolved entries to "Resolved" (section 6 lists them);
  close stale HUMAN-QUEUE items (C0, LEGAL sign-off, P0 B6 setup, S2.7 now P7); STATUS rows for
  this plan's tasks; `docs/release/0.1.0-alpha.2-notes.md` and `-checklist.md`. Test: none
  (docs). Size: S.
- **A2-11 R-1 installer test** and **A2-12 R-2 file-access probe** (section 3).
- **A2-13 Local release script and the alpha.2 build.** Scope: turn the step-by-step alpha.1
  procedure (alpha-checklist "Local build of 0.1.0-alpha.1") into one script,
  `packaging/release-local.ps1`, that mirrors `release.yml` step for step: version check against
  `CMakeLists.txt`, Release build outside the worktree, ctest, QEMU and reims binaries from the
  pinned artifacts in `H:\WSMac-artifacts\` (hash-checked), `qemu-gate.ps1`, Inno Setup 6.7.1
  (pinned SHA-256), `make-source-bundle.ps1`, `build-release.ps1 -Iscc`, `SHA256SUMS`,
  `verify-release.ps1`. Until L-810 ships, reims-ctl, reims-util and `prebuilt` come from the
  approved read-only copy (L-811), never from a silent WSM install. Then build alpha.2 with it on
  `release/0.1.0-alpha.2` and create the draft with `gh release create --draft` (owner allowed
  this for alpha.1; confirm for alpha.2). Depends: A2-1, A2-4 to A2-7, A2-10 merged. Test: T1
  (a dry run that stops before the draft), then the gates. Owner: merge, publish. Size: M.
  Accept: the script produces assets that pass `verify-release.ps1`; the alpha.2 checklist is
  complete; the script is the release path through 0.2.0.
- **A2-14 Drift check: local script vs `release.yml`.** Scope: a test
  `packaging/tests/release-drift-tests.ps1` that reads `release.yml` and `release-local.ps1` and
  fails when they differ in a pinned input (Inno Setup URL and SHA-256, QEMU artifact run and
  manifest fields, script names and their arguments, the asset list, the version rule). Run it at
  every release (gate 2) and monthly (the coordinator, or the first release of the month);
  `release.yml` itself is not changed. A change to either file updates the other in the same PR.
  Test: T1 (the test fails on a planted difference). Size: S. Accept: the test is in the
  packaging tests and passes on `main`.

### 4.1 P3 close-out (P3-Z, beta.1)

- **Scope:** `docs/roadmap/reports/P3.md` (never written; STATUS P3 Z1 todo) from STATUS rows and
  the V2 and alpha T2 evidence; the remaining T2 items not covered by A2-8: L-306 (b) busy-host
  Recovery run (six busy-loop jobs during the copy); L-307 a real GPU refusal and fallback (WSM
  0.2.6 QEMU in a test copy of the runtime, never in `dist`); M3.6-F Steps 5 to 7 (the upstream
  metal2vulkan patch text ready; the owner posts it upstream). Depends: A2-8. Test: T2. Owner:
  upstream post. Size: M. Accept: P3 Z1 done; L-18, L-306, L-307 Resolved or accepted.

### 4.2 P4 Mac developer tooling (beta.1)

Plan: `origin/phase/P4-devtools` `docs/superpowers/plans/2026-12-08-P4-devtools.md` (merge it to
`main` with S0). Owner answers Q-P4-1 to Q-P4-3 are on record. The plan was written against
`phase/P3-instances`; S0 re-reads the names on today's `main`.

| Task | Scope | State | Test | Owner | Size |
|---|---|---|---|---|---|
| P4-S0 | Merge `main` into `phase/P4-devtools`; re-baseline names; STATUS rows | todo | T1 | - | S |
| P4-D1 | Guest script `wsmac-devtools.sh` (CLT, pinned signed Homebrew `.pkg`, analytics off) | todo | T1 | - | M |
| P4-D2 | `POST /api/devtools/install`, `wsmac --devtools --accept-license`; Homebrew team ID pin | todo | T2 | Q-P4-1 on record | M |
| P4-X1 | `wsmac --xcode-install <Xcode.xip> --accept-license`; Manager drop-in keeps the silent licence (Q-P4-2) | todo | T2 | **Download `Xcode.xip` to `H:\Downloads\xcode\`** | M |
| P4-K1 | `wsmac --keychain-import`, `--keychain-unlock` (self-signed test cert) | todo | T2 | - | M |
| P4-V1 | `--snapshot`, `--restore`, `--snapshot-delete` (qemu-img, stopped instance) | todo | T2 | - | M |
| P4-V2 | `wsmac --clone <src> <new>` (new MAC, port, key; reuses L-320 import fixes) | todo | T2 | - | M |
| P4-E1 | Clock resync after idle pause and host sleep | todo | T2 | - | S |
| P4-E2 | Proxy inheritance | **done T1 via ST3** (L-315); DNS check left | T2 | Real proxy test needs a host proxy (owner) | S |
| P4-E3 | Git credential sharing, opt-in (`[interop] gitCredentials`) | todo | T2 | Q-P4-3: one live test with the owner's login | M |
| P4-E4 | `pbcopy`/`pbpaste` from Windows (probe first) | todo | T2 | - | S |
| P4-W0 | `\\wsmac$\<instance>` spike, time box 4 h | todo | T2 | Q-P4-4 after the spike | S |
| P4-A1 | Acceptance: fresh `p4-fresh` instance, `xcodebuild` sample iOS app for Simulator and for device with `CODE_SIGNING_ALLOWED=NO`, from `wsmac` | todo | T2 | about 100 GB free on `H:` | M |
| P4-Z1 | Report, limits, PR | todo | - | merge | S |

Order: S0, D1, D2, X1, K1, then V1, V2, E1, E3, E4, W0 in any order (host-only parts in
parallel, T2 parts in the VM lane), A1, Z1. **Accept (phase):** spec P4 AC with the owner's
Apple constraints (section 10 of the spec).

### 4.3 P5 Performance (beta.1)

Plan: [2026-12-08-P5-performance.md](2026-12-08-P5-performance.md). All tasks todo. Changes for
today: the branch starts from `main` (not `phase/P5-P6-plans`); H2's baseline is taken on the
alpha.2 build; benchmark runs need the whole host quiet (no other agent builds), so they are
scheduled as "exclusive host" windows in section 7.

| Task | Scope | Test | Size | Note |
|---|---|---|---|---|
| P5-S0 | Phase start from `main` | T1 | S | |
| P5-Q1 | Authenticated quit route and `wsmac --quit` (L-12, L-107) | T1, T2 | S | may ship in alpha.N early; agents need it for headless tests |
| P5-H1 | `wsmac-bench.exe` and stream diagnostics | T1, T2 smoke | M | |
| P5-H2 | Baseline (idle, frames, keys, launch, API, setup phases) | T2 exclusive | M | |
| P5-H3 | GPU placement UHD 630 vs GTX 1050 Ti | T2 exclusive | S | |
| P5-F1, F2, F3 | Frame path: one copy, dirty windows only, PPM/swizzle decision (TD-27) | T1, T2 before/after | M each | F1 and F2 in sequence (same function) |
| P5-D1, D2 | Drop the 400 ms poll; quieter guest watcher (TD-30) | T1, T2 | S each | |
| P5-W1 to W4 | Sleep ledger, event waits, quiet guest after setup, re-launch windowless app (L-20, L-229) | T1, one T2 setup run | M | shared "after" setup run |
| P5-Z1 | Report with numbers, PR | T2 | S | |

**Accept:** spec P5 AC: each change shows a gain beyond the noise band, no T2 regression; L-12,
L-20, L-114 (input coalescing), L-229 resolved or measured and accepted.

### 4.4 P6 UI and input, rest (beta.1)

Plan: [2026-12-08-P6-ui-input.md](2026-12-08-P6-ui-input.md) and
[2026-12-08-UI-settings.md](2026-12-08-UI-settings.md).

| Task | State | Remaining scope | Test | Size |
|---|---|---|---|---|
| P6-U1 install after new storage folder (L-04) | done T1 | T2 in R-1 | T2 | - |
| P6-U2 instances in the Manager | todo | list, status, default, per-instance macOS name | T1, T2 | M |
| P6-U3 `.wsmacconfig` settings | done T1, T2 in alpha T2 (L-316) | live apply only if users ask | - | - |
| P6-U4 setup errors with diagnostics export | todo | failed state, export button | T1, T2 | S |
| P6-U5 force quit (L-117) | done T1 | T2 recheck with an app that does not confirm | T2 | S |
| P6-U6 visual refresh, dark theme | superseded by the UI plan (option A and Orchard, owner T3 approved) | close the row | - | - |
| UI plan UI-8, UI-11 | check | option extras; `docs/settings.md` close | T1 | S |
| P6-X0 guest channel spike (text, accessibility) | todo | **No-TCC rule removes option (a)** (setup grants Accessibility in Recovery); options left: owner clicks "Allow" once, or pasteboard plus Cmd+V | T2 | S |
| P6-N1 horizontal and smooth scroll | todo | | T1, T2 | S |
| P6-N2 text input: layouts, AltGr, dead keys, IME | todo | after X0 | T1, T2 | L |
| P6-N3 missing keys F13-F24, media, lock | todo | | T1 | S |
| P6-N4 input matrix US, German, Japanese IME | todo | owner may need to add layouts on Windows | T2, T3 | S |
| P6-C1 close clicks the close button (L-119) | pulled into A2-5 | - | - | - |
| P6-G1 title-bar heuristics light and dark | todo | fixtures per version | T1, T2 | M |
| P6-G2 scaling 100/125/150 % | todo | real Windows scaling, not emulation (L-322) | T2 | S |
| P6-W1 move, raise, resize through accessibility | todo | only if X0 allows without a TCC write | T2 | M |
| P6-Z1 report, PR | todo | | T2, T3 | S |

**Owner:** X0 decision if a grant is needed; N4 and Z1 T3. **Accept:** spec P6 AC.

### 4.5 Beta-only tasks (B-*)

- **B-1 Multi-instance fixes** (L-302, L-317, L-319). Scope: the CLI and Manager read the instance
  from `/api/vm/status`; `--integrate` writes one `wsmac-<name>` host alias per instance plus
  `wsmac` for the default (agent's call; owner may override); per-instance `apps.json` with a
  migration of the global file to the default instance. Test: T1, T2 with two instances in turn.
  Size: M.
- **B-2 Fix-later limits for beta.1** (section 6): one branch per area, T1 first, T2 rechecks
  batched in the VM lane. Size: M in total.
- **B-3 Windows 11 T1 job** (R-3 option a, only if the owner allows the extra minutes). Size: S.
- **B-4 Beta notes and checklist.** Size: S.

### 4.6 P7 iOS development: Simulator path only (0.2.0-alpha.1)

Owner (2026-12-10): the owner has an Apple ID, no iPhone. P7 is the Simulator path.

- **P7-S1 Simulator spike** (S2.7, P2 G1/G2). Scope: with Xcode installed in the test VM by P4-X1,
  install the iOS Simulator runtime (if the download asks for an Apple ID, the owner signs in
  himself) and check whether a Simulator boots and renders with reims Metal on the GTX 1050 Ti and
  the UHD 630; record frame rate, input and memory (the VM has 5 GB by default; the spike records
  whether more is needed). Output `docs/roadmap/reports/P7-spike.md`. Depends: P4-X1. Host prep
  starts during beta.1 testing. Test: T2. Size: M (time box 2 days). Accept: the Simulator works,
  or a written list of what blocks it (then P7 stops and the owner decides).
- **P7-A Simulator integration.** Scope: the Simulator window streamed like other apps;
  `wsmac` helpers (`xcrun simctl` list, boot, install, launch, screenshot); a sample app built
  with `xcodebuild` and run in the Simulator from `wsmac`; tuning from P5's harness. Test: T1, T2.
  Size: L.
- **P7-B iPhone USB path and wireless debugging: needs an iPhone, not planned.** Revisit only if
  the owner gets one (it would ride on H11-1 and H11-2).
- **Optional: real MacBook comparison.** If the owner has a MacBook, the owner runs the same sample
  app and Simulator there once, as a reference for P7-A's frame rate and behaviour (owner-run,
  T3). Not a gate.
- **Owner:** Apple sign-ins when asked; the optional MacBook run.
- **Accept:** spec P7 AC on the Simulator: a sample app runs in the iOS Simulator from Xcode in
  WSMac, driven from `wsmac`.

### 4.7 P8 rest (0.1.0)

- **Signing: skipped (owner, 2026-12-10: "skip this").** Releases stay unsigned through 0.2.0, so
  the updater stays off (`kUpdaterEnabled=false`; it refuses unsigned installers by design) and
  L-115 is accepted. The release notes document the SmartScreen warning and the `SHA256SUMS`
  check. **Planned route (owner, 2026-12-10: "probably I'll go with SignPath Foundation later"):**
  SignPath Foundation after 0.2.0, when the repository goes public (section 9); Azure Trusted
  Signing is the fallback. The updater (P8-3: publisher, feed host, end-to-end test) follows
  signing.
- **P8-4 winget manifest (TD-46), only if the repository is public.** winget needs an anonymous
  download URL; unsigned installers are accepted but may get extra review. Owner submits the PR to
  `microsoft/winget-pkgs`. Size: S.
- **P8-5 Notices for maclator and rebar (L-805).** Scope: confirm whether the shipped binaries
  contain them; keep or drop their MIT texts with evidence. Size: S.
- **P8-6 Long paths (L-113).** Scope: decide whether the installer offers to turn on Windows long
  paths (an administrator setting); run a setup from a non-ASCII data root to Downloading. Owner:
  the decision. Size: S.
- **P8-7 Upstream offers (spec 4.5).** Scope: list WSMac security fixes worth offering to WSM
  (P1 API auth and WebDAV fixes first) with patch files; the owner posts. Size: M.
- **Accept:** 0.1.0 gates (section 1).

---

## 5. Feature tickets

### #11 USB, serial and hardware protocols (0.2.0-alpha.1)

**Owner's devices (2026-12-10):** a USB-to-TTL adapter, a Raspberry Pi, an ESP32-S3 and an
ESP32-C6 (both with native USB: USB-serial and USB-JTAG), and a USB Bluetooth adapter (for #10).

- **H11-1 Spike and T2 of the existing USB passthrough.** Scope: the inherited Settings card and
  `/api/usb/*` routes on a real guest. Attach each device, check it in macOS
  (`system_profiler SPUSBDataType`, `ioreg -p IOUSB`, `ls /dev/cu.*`), detach, and check Windows
  gets it back. Find out which Windows driver QEMU's libusb needs (UsbDk or WinUSB) and what
  installing it changes for each device. Read each device's VID:PID and the USB-TTL adapter's
  chip (CP210x, CH340, FTDI or PL2303) first, since macOS ships drivers for some of them only.
  Output `docs/roadmap/reports/H11-usb-spike.md`. Depends: none past P3; host prep during beta.1
  testing. Test: T2. **Owner:** the driver install (administrator); plug the devices when asked.
  Size: M.
- **H11-2 Hardening.** Scope: one VM per device; re-attach after a macOS restart; hot-unplug;
  refuse hubs, the keyboard and mouse in use and the boot disk; clear card UX; the guest cannot
  attach (route stays bearer-token only, not `guest_reachable`). Test: T1 route tests, T2 with the
  ESP32-S3 (unplug during use, macOS restart while attached). Size: M.
- **H11-3 Serial console to the Raspberry Pi.** Scope: the Pi's UART (GPIO 14/15, `enable_uart=1`
  on the Pi, set by the owner) through the USB-TTL adapter passed to macOS; `screen
  /dev/cu.<adapter> 115200` in macOS gives the Pi's login prompt, typing works both ways. Also
  check the alternative of a Windows COM port mapped by a QEMU chardev, and pick one for Settings
  and `.wsmacconfig`. Test: T2. Owner: wire the adapter (TX, RX, GND only; 3.3 V levels). Size: M.
- **H11-4 ESP32 flashing and USB-JTAG from macOS.** Scope: in the guest, install esptool and
  ESP-IDF (Homebrew Python from P4-D1; downloads only); with the ESP32-S3 and ESP32-C6 attached
  (their built-in USB-Serial/JTAG):
  - `esptool.py chip_id` and `idf.py -p /dev/cu.usbmodem* flash monitor` of the `hello_world`
    example on each board, including the reset into the bootloader (the device re-enumerates; the
    passthrough must follow it, which H11-2's re-attach covers);
  - OpenOCD from ESP-IDF over the boards' USB-JTAG (`openocd -f board/esp32s3-builtin.cfg`, and
    the C6 equivalent) reaches the target, and `idf.py gdb` stops at `app_main`.
  Test: T2. Size: M.
- **H11-5 Security review and limits** (attach stays gated; the guest cannot attach; driver
  changes documented). Size: S.
- Other protocol adapters (I2C/SPI/GPIO, CAN) wait for hardware; USB/IP (usbipd-win) stays out
  unless the owner asks.

### #10 Bluetooth (0.2.0-alpha.2)

**Devices:** the owner's USB Bluetooth adapter (already connected to this PC); the ESP32-S3 and
ESP32-C6 as BLE peers (both have BLE 5; the C6 also has 802.15.4, not used here).

- **H10-1 Spike.** Scope:
  - **Identify the adapter's chipset first** (VID:PID in Windows Device Manager, then the chip
    vendor: Broadcom, Intel, Realtek, CSR or other) and check whether macOS 14, 15 and 26 drive it
    natively. Recent macOS supports few third-party chipsets; if it needs an OpenCore kext, that
    needs a licence and maintenance review and the owner's yes.
  - Option 1: pass the adapter to macOS (H11-1 path). Option 2: keep devices on Windows and
    forward audio and input through WSMac's paths (no BLE).
  - Output `docs/roadmap/reports/H10-bluetooth-spike.md` with the recommendation. Depends: H11-1,
    H11-2; host prep (chipset ID) during beta.1 testing. Test: T2. Size: M.
- **H10-2 Implement the chosen option.** Size: M to L.
- **H10-3 T2 with the ESP32 boards** on each supported macOS: flash a BLE peripheral example on
  each board (ESP-IDF `bleprph` or the NimBLE GATT server, through H11-4), then in macOS:
  - BLE scan shows both boards (System Settings > Bluetooth or a small CoreBluetooth script run
    over `wsmac`, for example with Python `bleak`);
  - connect, read and write a GATT characteristic;
  - pairing and bonding with the example's security mode, and reconnect after a macOS restart;
  - detach the adapter: Windows gets it back.
  Size: S to M.
- **H10-4 Security review** (attach stays gated by `kUsb`; the guest cannot attach). Size: S.

---

## 6. Known limits triage

Fix-next = alpha.2; fix-later = the release named; accept = documented, no work planned;
resolve = already fixed or covered, move to "Resolved" in A2-10.

| Limit | Decision | Release | Task |
|---|---|---|---|
| L-01 GTX 1050 Ti | fix-next (T2 on shipped QEMU, then Resolved) | alpha.2 | A2-9 |
| L-02 Windows 10 WHPX patch | accept (standing gate 4) | - | - |
| L-03 only Tahoe | resolve (Sequoia, Sonoma supported; rest in L-313, L-317) | alpha.2 | A2-10 |
| L-04 storage folder Install | fix-next (T2 on the installer) | alpha.2 | R-1 |
| L-05 host memory | accept | - | - |
| L-06 no installer test | fix-next | alpha.2 | R-1 |
| L-07 `wsm_core_tests` not in CI | accept | - | - |
| L-08 guest reaches API | resolve (P1, T2 403) | alpha.2 | A2-10 |
| L-09 TCC over SSH | resolve (superseded by L-314) | alpha.2 | A2-10 |
| L-10 exit 255 | resolve (handled with L-230) | alpha.2 | A2-10 |
| L-11 data root in install folder | accept through 0.2.0; check when the updater comes | - | - |
| L-12 no headless quit | fix-later | beta.1 (alpha.N if early) | P5-Q1 |
| L-14 shared GPU cache | accept (needs an upstream setting) | - | - |
| L-17 WSM Discord link | fix-next | alpha.2 | A2-4 |
| L-18 Recovery dropped keys | fix-later (busy-host T2) | beta.1 | P3-Z |
| L-19 open part (installer Terminal check) | fix-later | beta.1 | P5-W2 |
| L-20 first launch no window | fix-later | beta.1 | P5-W4 |
| L-103 A5 T2 rest | fix-later (Edge fetch, `.dmg`, shortcut on the R-1 install) | beta.1 | B-2 |
| L-105 reims-ctl timeouts in setup | fix-next (log check) | alpha.2 | A2-8 |
| L-106 cancel setup T2 | fix-next | alpha.2 | A2-8 |
| L-107 C4 with running VM | fix-later | beta.1 | P5-Q1 |
| L-109 isolation residuals | accept | - | - |
| L-110 share drops | fix-later (drop tests) | beta.1 | B-2 |
| L-111 password managers | accept until the owner has one on the host | - | - |
| L-113 long paths | fix-later | 0.1.0 | P8-6 |
| L-114 unbounded input queue | fix-later | beta.1 | P5 |
| L-115 updater | accept through 0.2.0 (unsigned, owner skipped signing); SmartScreen note in the release notes | - | - |
| L-118 free space 0, socket folders | fix-next | alpha.2 | A2-4 |
| L-119 Alt+F4 close | fix-next | alpha.2 | A2-5 |
| L-201 shell tests skipped | fix-next | alpha.2 | A2-4 |
| L-202, L-203 Git Bash only | resolve (deployed and run on guests in P2 T2); check text | alpha.2 | A2-10 |
| L-211 VS Code on writable drive | fix-next (security) | alpha.2 | A2-4 |
| L-212 host-only security checks | fix-later (recheck list on a guest) | beta.1 | B-2 |
| L-214 IPv6 loopback | fix-next | alpha.2 | A2-4 |
| L-215 `/Volumes` name clash | fix-later (readlink check) | beta.1 | B-2 |
| L-216 Terminal, VS Code visual | fix-next (owner T3 on the installed build) | alpha.2 | R-1 |
| L-217 share table, NFD | fix-later | beta.1 | B-2 |
| L-218 M1/L5 unchecked | accept (UNC data roots unsupported, documented) | - | - |
| L-224 WHPX exit 4 | fix-next (runner pin only, local release) | first release after the quota | A2-2, Q-4 |
| L-227 Git Bash Ctrl+C | fix-next | alpha.2 | A2-4 |
| L-229 slow first dev server | fix-later (measure) | beta.1 | P5-W3 |
| L-230 127 on shutdown | fix-later | beta.1 | B-2 |
| L-231 `--ssh-proxy` hang | fix-later | beta.1 | B-2 |
| L-301 stale `qemu.pid` | accept (shortcut documented) | - | - |
| L-302 default-instance readers | fix-later | beta.1 | B-1 |
| L-303 I3 T2 | fix-next | alpha.2 | A2-8 |
| L-304 disk pick | resolve (V2 T2 verdicts) after the A2-8 log line | alpha.2 | A2-8 |
| L-305 export/import | accept rest (app launch on an import in B-1 T2) | beta.1 | B-1 |
| L-306 Recovery robustness (b) | fix-later | beta.1 | P3-Z |
| L-307 GPU refusal path | fix-later | beta.1 | P3-Z |
| L-308 Tahoe headless, Ctrl+C | fix-next | alpha.2 | A2-8 |
| L-309 pinned QEMU guest test | fix-next | alpha.2 | A2-9 |
| L-310 Sequoia/Sonoma | resolve | alpha.2 | A2-10 |
| L-311 Recovery Terminal | resolve (measured; per-profile values) | alpha.2 | A2-10 |
| L-312 Setup Assistant 14/15 | accept (progress divisor cosmetic) | - | - |
| L-313 window geometry | fix-next | alpha.2 | A2-5 |
| L-314 file access switch | accept the manual switch; probe T2 fix-next | alpha.2 | R-2 |
| L-315 proxy T1 gaps (WPAD, PAC) | fix-later (WPAD) | beta.1 | B-2 |
| L-316 apply at next start | accept (live apply only on demand) | - | - |
| L-317 one-instance ssh entry | fix-later | beta.1 | B-1 |
| L-318 setup key/frame routes | fix-next | alpha.2 | A2-4 |
| L-319 shared app list | fix-later | beta.1 | B-1 |
| L-320 import keeps account | accept (documented; `--repair` works) | - | - |
| L-321 storage move through wsmacd | fix-later (owner frees the VM) | beta.1 | B-2 |
| L-322 WebView2 at 150 % | fix-later (real scaling) | beta.1 | P6-G2 |
| L-323 quoting | resolve (rest is `wsl` behaviour) | alpha.2 | A2-10 |
| L-324 login-window restart | resolve (logout branch host-tested) | alpha.2 | A2-10 |
| L-801 WSM's QEMU | resolve (release builds QEMU) | alpha.2 | A2-10 |
| L-802 GPL sources | fix-next | alpha.2 | A2-1 |
| L-803, L-804 reims revisions | fix-next (runner build) | first release after the quota | A2-3 |
| L-805 maclator, rebar | fix-later | 0.1.0 | P8-5 |
| L-806 GitHub archive bytes | accept (procedure) | - | Q-2 |
| L-807 release workflow never ran | accept until after 0.2.0 (local releases; drift check A2-14) | after 0.2.0 | A2-14 |
| L-808 runner pin | accept with procedure (lock refresh = re-pin; artifact backup on `H:`) | - | Q-2 |
| L-809 installer PATH | fix-next | alpha.2 | R-1 |
| L-810 WSM's reims-ctl | fix-next (runner build) | first release after the quota | A2-3 |
| L-811 local releases | accept through 0.2.0; one entry per local release; the WSM 0.2.6 reims copy ends with L-810 | every release | A2-13 |

---

## 7. Parallelism map

**Lanes.** The coordinator runs at most 5 agents: host-only agents plus at most one agent per VM
lane (lane 1 and lane 2, Global Constraints).

| Lane | Rule | Tasks |
|---|---|---|
| **Host** (no VM; builds with `--parallel 2`) | up to 4 at once; disjoint files; no heavy build during a setup or a benchmark | Q-2, Q-CI, A2-1, A2-3 (code part), A2-4, A2-6, A2-7, A2-10, R-1 script, P4-S0/D1 and host parts of each P4 task, P5-S0/Q1/H1/D1/D2/W1 code, P6-N1/N3/U2/U4/G1 code, B-1 code, P8-5/6/7, H11-5, H10-4 |
| **VM lane 1** (product tests through WSMac, 5 GB) | one agent; setups exclusive (no lane 2, no builds) | A2-2, A2-5 T2, A2-8, A2-9, R-1 storage-folder step, P3-Z, P4 T2 steps, P5 T2 runs, P6 T2 steps, B-1 T2, P7-S1, P7-A, H11-1 attach/driver part and H11-2 (WSMac's USB card), H10-1 chipset/attach check |
| **VM lane 2** (light, `reims-ctl` direct, 3-4 GB, other GPU) | only after the memory check; only when no build runs; never during a setup | R-2 file-access probe (probe and checks over ssh; the `wsmac --enable-file-access` CLI text is rechecked in lane 1 when it runs anyway), CLI T2 rechecks over ssh (L-211, L-227, L-318 side checks, A2-4 guest parts), H11-3 Pi serial console, H11-4 ESP32 flashing and USB-JTAG, H10-3 BLE scan, connect and pairing |
| **Exclusive host** | nothing else runs (P5 benchmark rule) | P5-H2, P5-H3, P5 before/after runs, P5-W2/W3 setup run |
| **Runner** | after the quota reset only; coordinator starts one run at a time; owner starts release runs | Q-3 or Q-4 (QEMU re-pins), PR CI; B-3 only with the owner's yes |
| **Owner** | decisions and clicks; never blocks the host lane | section 9 |

**Lane 1 queue for alpha.2:** A2-2 (WHPX, until its time box) → R-1 first run (dev VMs stopped;
lane 2 off too) → A2-5 T2 (three versions) → [local release draft] → A2-9 GTX test → A2-8 Tahoe
fresh install (exclusive) → R-1 storage-folder step.

**Lane 2 queue for alpha.2:** R-2 file-access probe on `sequoia-t` (owner's clicks), then on
Tahoe when lane 1 is not running `wsmac-default` → A2-4 guest-side rechecks. From week 4: H11-3,
H11-4, then H10-3 once H10-1 has picked the adapter path.

**Can run together (examples):** A2-1 + A2-4 + A2-6 + Q-CI on the host while A2-2 holds the VM.
A2-7 (review) runs after A2-4 and A2-5 are on their branches. During A2-8's setup, host agents
only review or write docs.

**Must not run together:** two setups; a setup and anything else on the host (lane 2, builds); a
P5 benchmark and anything else; lane 2 and a build; two agents in one VM lane; two runner
dispatches of the same pin (pin policy needs two runs, started one after the other so the
coordinator can compare); a P5 benchmark and any build.

---

## 8. Execution order: the first tasks

Start now (before the quota resets):

1. A2-1 L-802 full sources: finish, verify locally, draft PR (host, in flight).
2. A2-2 WHPX investigation continues with local QEMU builds (VM lane 1, in flight; ships
   only through runner builds, on the first local release after the quota returns).
3. Q-CI CI minute savings PR (host, S).
4. Q-2 lock and archive liveness check (host, S).
5. A2-4 fix batch (host, M).
6. A2-6 Orchard leftovers, keyboard and Narrator (host, S).
7. R-1 installer script (host now); its first run on alpha.1's local installer after A2-2 frees
   the VM lane (M).
8. R-2 file-access probe on Sequoia and Tahoe (VM lane after A2-2 pauses, owner clicks, S).
9. A2-5 window buttons per macOS version (host code now; T2 in the VM lane, M).
10. A2-7 security review of the changes since the last review (host, M).

Then: A2-10, the local alpha.2 build (A2-13), A2-9, A2-8, R-1 on the local installer, owner
publishes alpha.2 (no quota needed). In early January, when the quota returns: Q-1, Q-3
or Q-4, A2-3, Q-5; the new pins ride on the next local release. Meanwhile P3-Z and P4-S0 (P4 first: it is the
owner's main use case), with P5 and P6 host work in parallel and their T2 runs queued behind P4's
in the VM lane.

---

## 9. After 0.2.0: repo move or going public

The owner may move the project to a new GitHub account next month, or make it public after 0.2.0
(owner, 2026-12-10). Either way, run this checklist first (task X-1; host only; Size M; owner does
every step on GitHub):

- [ ] **History scan** of all branches and tags for secrets, local paths and emails: tokens and
  keys (`ghp_`, `github_pat_`, `BEGIN ... PRIVATE KEY` beyond the 11 pinned public blocks of
  L-811), `api-token`, passwords, host paths (`H:\`, `C:\Users\<name>`), personal emails in
  commits and docs. Report findings; any history rewrite is the owner's decision.
- [ ] **Issue template:** no WSM links (L-17 done in A2-4), contact links for the new home.
- [ ] **Updater feed URL** (`kReleaseDownloadPrefix` in `src/wsm-core/include/wsm/product.hpp`)
  and `.github/` links point to the new owner/repo; the updater test vectors follow.
- [ ] **Branch protection** on `main` in the new repo (PR required, CI check required; mind the
  path-filter note in R-4), CODEOWNERS updated.
- [ ] **Re-point** the gh remotes (`origin`, `-R xzZero/WSMac` in docs and scripts), artifact links
  (`source_runs` run URLs in `qemu-manifest.json`, `H:\WSMac-artifacts` stays the source of the
  bytes), badges and README links, release-note links.
- [ ] **Actions:** the new account's minutes and secrets;
  public repositories get standard runners free, which ends the minutes rule for CI.
- [ ] **Code signing with SignPath Foundation** (planned route, owner 2026-12-10):
  - The owner applies to SignPath Foundation for the project. Its open-source requirements include
    a public repository, an OSI-approved licence (WSMac is Apache-2.0 with GPL components; check
    that the mix is accepted) and its build and signing-policy rules.
  - Wire signing into the release script (and `release.yml`, which is in use again after 0.2.0);
    `verify-release.ps1` then checks Authenticode signatures; set `kUpdatePublisher` and start P8-3.
  - The owner holds the SignPath account and any tokens; agents never see or store the secrets.
  - **Unverified, possible conflict:** SignPath's foundation program may sign only artifacts built
    by a CI system it trusts (for example GitHub Actions with build provenance), not local builds.
    Check its current rules before applying. If so, signed releases come from `release.yml` on the
    runner, which needs Actions minutes for each release (about 100 to 140 billed min, R-4, or
    free once the repository is public).
- [ ] **Releases:** decide whether old releases move (re-upload with the same `SHA256SUMS`) or stay
  linked from the old repository.

## 10. Owner decisions and steps

Needed for alpha.2:

1. **Q-1:** the Actions reset date and plan.
2. **L-802:** approve the full-source bundle (A2-1).
3. **Installer test (R-1): decided 2026-12-10,** on this PC, installed on `H:`; the owner allows
   stopping the dev `dist` WSMac and its VMs for the run.
4. **alpha.1 assets:** kept as they are (no runner rebuild before 0.2.0).
5. **Publish alpha.2 from the local build** (QEMU unchanged; WHPX and reims-ctl from source wait
   for the first local release after the quota returns). At the quota reset: merge the re-pin (Q-4). No release is rebuilt on the runner before 0.2.0.
6. **L-17: decided 2026-12-10,** remove the Discord link (A2-4).
7. **R-2:** turn on the Full Disk Access switch in `sequoia-t` and `wsmac-default` when asked.
8. **L-216:** look at the Windows Terminal profile and VS Code Remote-SSH on the installed build.
9. **Merges, tag `v0.1.0-alpha.2`, publish.**

Needed for beta.1 and later:

10. **Xcode and Apple sign-ins:** download `Xcode.xip` for P4-X1 and P4-A1 (and P7-S1), and sign
    in yourself in the VM if Xcode or the Simulator asks. Agents never see the credentials.
11. **Signing: skipped (decided 2026-12-10);** unsigned through 0.2.0.
12. **Windows 11 coverage (R-3).**
13. **Repository visibility:** winget (P8-4) and later signing through SignPath need a public repository; while
    the repository is private, testers need access to report bugs (alpha checklist item).
14. **Hardware for #10 and #11 (decided 2026-12-10):** USB Bluetooth adapter (connected), Raspberry
    Pi, ESP32-S3, ESP32-C6, USB-to-TTL adapter. Still needed: the UsbDk or WinUSB driver install
    (administrator), the Pi's UART enabled and wired, plugging devices when asked.
15. **P7 (decided 2026-12-10):** Simulator path only; no iPhone. Optional: a reference run on the
    owner's MacBook, if there is one.
16. **P6-X0:** if text input or window actions need an Accessibility grant, whether the owner
    clicks "Allow" once per install (no TCC writes either way).
17. **R-5 for 0.1.0:** run the RTX 3080 installer test on the release candidate and send the
    evidence; tell the coordinator that PC's Windows version (step 11 runs only on Windows 11).
