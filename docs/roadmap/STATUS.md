# Quince roadmap status

Source of truth for resume. States: todo, in_progress, done, blocked.

| Phase | Task | Title | State | Commit | Updated |
| --- | --- | --- | --- | --- | --- |
| P0 | A1 | Toolchain under `~/Working_2` | done | ledger | 2026-12-10 |
| P0 | A2 | Public GitHub repo with fresh history | done | 5f37f9c | 2026-12-10 |
| P0 | A3 | Feasibility gate | blocked | owner decision: kernel 7.2 (L-001) | 2026-12-10 |
| P0 | B1 | Roadmap files and working method | done | a86e860 | 2026-12-10 |
| P0 | B2 | Porting map | done | dec21b1 | 2026-12-10 |
| P0 | B3 | Remove Windows-only files and rename products | done | 719d160 | 2026-12-10 |
| P0 | B4 | Linux CMake build of the portable core | done | b3c81dc, faecb44 | 2026-12-10 |
| P0 | B5 | CI on GitHub Actions | done | ef3eb10 | 2026-12-10 |
| P0 | B6 | Graphify, phase review and PR | done | 184b71a | 2026-12-10 |
| P0 | beta.1 | Import WSMac 0.1.0-beta.1 tree (PR #3) | in_progress | 145a69f | 2026-12-11 |
| P1 | sync | Sync WSMac release/0.1.0-beta.1 @ 4d55789 (import 2ba1e26, backlog `docs/quince-analysis/wsmac-sync-0.1.0-beta.1-4d55789.md`) | done | 2ba1e26; backlog closed: 6 rows done (223f18f, 904063d, d29e92e, 05c56a1, 2ba1e26, f039ba3), 5 n/a on Linux | 2026-12-12 |
| P1 | sync | Sync WSMac release/0.2.0 @ 37617e6 (import fac30cf, backlog `docs/quince-analysis/wsmac-sync-0.2.0-37617e6.md`) | done | fac30cf; backlog closed: 3 rows done (a3dec4e, 7eea4b4, b67ed18), 3 n/a on Linux | 2026-12-12 |
| P1 | S0 | Phase start, sandbox and the test-registration guard | done | 0d686d9 | 2026-12-11 |
| P1 | K1 | Names, XDG paths and the `wsm-core` build | done | 52e2deb..a800e28 | 2026-12-11 |
| P1 | K4 | Linux GPU list and fallback on a hybrid laptop (NVIDIA plan insert) | done | cfbe005 | 2026-12-11 |
| P1 | K2 | KVM host probe, storage and VM detection | done | e411566 | 2026-12-11 |
| P1 | C0 | Owned child processes (job objects → process groups) | done | 2449e20..95551c5 | 2026-12-11 |
| P1 | K3 | QMP over POSIX AF_UNIX | done | 6725126..989a74c | 2026-12-11 |
| P1 | A2 | `ApiRouter`, guest-peer check and `/proc` ownership (TD-01, TD-40) | done | fd19c64..97234cf | 2026-12-11 |
| P1 | A3 | The shared `0600` secret writer and the API token (TD-01, replaces DPAPI) | done | 7e2292f | 2026-12-11 |
| P1 | A4 | `HttpServer`, `api_client` and the server-identity check over POSIX (TD-04) | done | bcc34f5..5ea2e95 | 2026-12-11 |
| P1 | C1 | reims-ctl runner, runtime host and the CLI-only mode (TD-04) | done | 835839d..7accde8 | 2026-12-11 |
| P1 | C3 | Job runner, log rotation and guest clock on Linux (TD-04, TD-42, WSMac P4 E1) | done | 97614da | 2026-12-11 |
| P1 | E3 | Hardened system `ssh`, pinned host key, `0600` key, SSH ports (TD-12, TD-33) | done | 2017562..1b2c286 | 2026-12-11 |
| P1 | E4 | Socket dir in `$XDG_RUNTIME_DIR` (TD-13, TD-20) | done | 61952f2..0e8f6af | 2026-12-11 |
| P1 | E2 | Runtime password in a `0600` file (TD-10) | done | a163419 | 2026-12-11 |
| P1 | C2 | Provisioner and setup on Linux (TD-17, setup end to end) | done | 3a91986 | 2026-12-11 |
| P1 | K5 | macOS version profiles and version-aware create (ruling 16) | done | c87516e | 2026-12-11 |
| P1 | E1 | Share policy and WebDAV for `~/Quince-share` (TD-06, TD-22) | done | da04076..b9d9f2d | 2026-12-11 |
| P1 | G1 | Headless guest link (I8) | done | 738e198 | 2026-12-11 |
| P1 | A6 | Headless app pipeline: library and install (owner ruling, 2026-12-10) | done | f7f6c6f | 2026-12-11 |
| P1 | A5a | Route table on Linux, route groups by phase (TD-01, TD-40, TD-47) | done | d1c0096 | 2026-12-11 |
| P1 | C4 | Single instance, stop signals and the systemd user unit (TD-11, TD-14, TD-45) | done | de8db40 | 2026-12-11 |
| P1 | A5b | `quinced` main and lifecycle | done | 760bdce..e004a7b | 2026-12-11 |
| P1 | V1 | Phase verification, I21 evidence, report, PR | done (T2: online-installer route fails, L-114; offline route and all Step 5 checks pass) | part A: docs: P1 report; part B: docs: P1 T2 results | 2026-12-11 |
| P1 | Q1 | reims QEMU build scripts for Linux | done | ae64876..553d4dc | 2026-12-11 |
| P2 | S0 | Sync with P1, record its outputs (Step 6 T2 guest facts re-checked in B4) | done | dff559e..db146de | 2026-12-11 |
| P2 | A1 | `quince` builds on Linux; test doubles; service start | done | 54f9d5e..8140077 | 2026-12-11 |
| P2 | A2 | Control verbs | done | 8140077..10383ae | 2026-12-11 |
| P2 | A3 | Headless guest link (not needed: I8 present, guest_link.hpp:39) | done | none (not needed) | 2026-12-11 |
| P2 | B1 | Guest command wrapper | done | 10383ae..76fee21 | 2026-12-11 |
| P2 | B2 | Session runner over the system ssh | done | 76fee21..9791588 | 2026-12-11 |
| P2 | B3 | Keep-awake and idle | done | 9791588..b74ab34 | 2026-12-11 |
| P2 | L120 | L-120 group wait + Stopping message (extra, controller ruling) | done | 223f18f | 2026-12-11 |
| P2 | L114 | Online (recovery) installer route in the guest (extra; a T2 spike, running) | in_progress | | 2026-12-11 |
| P2 | B4 | [T2] M2.2 conformance: lane a (Tahoe 26.7.3) and lane b (Tahoe overlay) 11 PASS 0 FAIL 1 SKIP each (case 15: C0 + graphical session); lane c, Sequoia and Sonoma not verified (no golden images, I24) | done | ab00dcf..cecd366 | 2026-12-11 |
| P2 | C0 | [T2, owner] File access for SSH sessions (L-201) | blocked | owner grants Full Disk Access | 2026-12-11 |
| P2 | C1 | quincepath and host path mapping | done | db146de..54f9d5e (guest side in C2 0c0d002) | 2026-12-11 |
| P2 | C2 | Guest helpers and /Volumes links | done | 223f18f..94dd4f3 | 2026-12-11 |
| P2 | C3 | Current folder mapped; --cd | done | 94dd4f3..eb0dad8 | 2026-12-11 |
| P2 | D1 | Guest-to-Linux interop endpoint | done | 94dd4f3..dd66e3e | 2026-12-11 |
| P2 | D2 | Guest interop shim | done | dd66e3e..5ac424b | 2026-12-11 |
| P2 | D3 | QUINCEENV | done | 5ac424b..28c435b | 2026-12-11 |
| P2 | E2 | Port forwarder in quinced | done | 28c435b..9bf3cd6 | 2026-12-11 |
| P2 | E3 | [T2] npm run dev reachable at localhost:3000 | blocked | owner approval of the Node pkg download | 2026-12-11 |
| P2 | F1 | Config keys for P2 | done | 9bf3cd6..7f4d5b0 | 2026-12-11 |
| P2 | F2 | ssh config Include, .desktop launcher, --ssh-proxy | done | 7f4d5b0..f516bd2 | 2026-12-11 |
| P2 | F3 | quince-debug | done | f516bd2..907f6f3 | 2026-12-11 |
| P2 | F4 | NVIDIA module and PRIME check in doctor | done | ab99750..c60162d | 2026-12-11 |
| P2 | X1 | Keychain verbs and routes | done | 907f6f3..9ffb5f6 | 2026-12-11 |
| P2 | X2 | --devtools: CLT and MacPorts | done | 9ffb5f6..46759a4 | 2026-12-11 |
| P2 | X3 | Guest Git credentials | done | 46759a4..38dd38e | 2026-12-11 |
| P2 | P2-PROC | Faster `/proc` socket-owner scan | done | 38dd38e..c2cc0f6 | 2026-12-11 |
| P2 | S1 | Sweep S1: security minors | done | c2cc0f6..2623b62 | 2026-12-11 |
| P2 | S2 | Sweep S2: remaining minors and its fix round | done | 2623b62..ab00dcf | 2026-12-11 |
| P2 | P2-SYNC | Merge the WSMac 0.2.0 import; L-405 (3 h devtools limit, exit 258) | done | f74c6f7..a3dec4e | 2026-12-11 |
| P2 | FW | Final whole-branch review fix wave | done | e15b511..3689387 | 2026-12-11 |
| P2 | G1 | Xcode in the guest (owner) | done | Xcode 26.6 (17F113), /Applications/Xcode.app 4.8G (`quince du -sh`), Tahoe 26.7.3, T2 lane a | 2026-12-11 |
| P2 | G2 | [T2] xcodebuild sample app (conformance case 14) | done | lane a, case 14 PASS, 32.9 s | 2026-12-11 |
| P2 | G3 | [T2 spike] iOS Simulator | done | verdict "does not boot" (time-boxed): iOS 26.5 (23F77) runtime installed (10.6 GB download, ~21 min), device boots to the Apple logo but `bootstatus` stays at Data Migration (CloudTabsMigrator) for 46+ min; no home screen. Report reports/S2.7-ios-simulator.md | 2026-12-11 |
| P2 | Z1 | [T2] P2 conformance (lane a 11P/0F/4S, lane b 11P/0F; B3 idle FAIL -> L-205), review, report, PR (#8) | done | c9fa11d | 2026-12-11 |
| P2 | P2-L205 | CLI-only idle pause: the app-sync scan no longer restarts the idle timer (L-205 resolved; T2 lane b paused ~6:00 after `quince true`, resumed by `quince true`, stayed awake during `quince sleep 400`) | done | 37c6fee, 83ff0ae..952ee21 | 2026-12-11 |
| P2 | P2-JOBS | API jobs and route-driven guest commands count as busy, so quinced does not idle-pause mid-job; app-sync flag is RAII | done | (this commit) | 2026-12-11 |
| P2 | P2-L114 | Online (Recovery) installer route: `WSM_INSTALL_ONLINE=1` staging, Recovery's `startosinstall` downloads macOS in the guest (L-114 resolved; T2 lane c: Sequoia from the online DMG alone to "macOS is ready", 3 h 8 min; conformance 1-11 on lane c, see P2 report) | done | 947241f.. | 2026-12-11 |
| P8 | S0 | Phase start, inputs, owner questions | done | 37c6fee..2a3e4e4 | 2026-12-12 |
| P8 | B1 | Kernel-7.0 patches and the SDL helper become shipped files | done | f98e3d3..5254059 | 2026-12-12 |
| P8 | B2 | Reproducible Linux build of QEMU, reims-ctl and reims-util | done | 4d3e3d5..934925c | 2026-12-12 |
| P8 | B3 | QEMU build workflow, pin manifest and ship gate | done | 934925c..927f8a4 | 2026-12-12 |
| P8 | G1 | GPL source bundle | done | d05d864..93479ed | 2026-12-12 |
| P8 | N1 | Notices, licences and LEGAL.md | done | 5bf3a56..2714e8c | 2026-12-12 |
| P8 | A1 | AppImage build | done | 051ba28..7eea4b4 | 2026-12-12 |
| P8 | A2 | AppRun: dispatch, kernel rule, install and uninstall | done | 4ec1a4d..6638988 | 2026-12-12 |
| P8 | A3 | Stable paths in AppImage mode | done | f039ba3..d0075f6 | 2026-12-12 |
| P8 | V1 | verify-release.sh | done | 6638988..dcf0b5a | 2026-12-12 |
| P8 | W1 | Release workflow | done | 927f8a4..927e881 | 2026-12-12 |
| P8 | D1 | Release checklist and notes | done | dcf0b5a..93d70ba | 2026-12-12 |
| P8 | Z1 | Local dry run, clean-system tests, report, PR | done (Z1(b) pending owner, HUMAN-QUEUE P8-Z1b) | 90b13db..HEAD | 2026-12-12 |
| P8 | Z2 | Downloaded-draft gates | done (beta.1 and beta.2 published 2026-12-12; beta.2 gates in docs/release/0.1.0-beta.2-checklist.md) | - | 2026-12-12 |
| P5 | S0 | Phase start, inputs checked | done (T1), except wsmac_storage_move_tests and wsmac_wsmd_routes_tests: timed out or failed under host load 17, re-run on a quiet host owned by P5-Z1 | 6706aed | 2026-12-12 |
| P5 | Q1 | Quit verb and `POST /api/quit` (ported in P1/P2, T1 done; T2 in H1 Step 7 and Z1) | T1 pending the same re-run (Z1) | 6706aed | 2026-12-12 |
| P5 | W1 | Sleep ledger (ported in P1, T1 done; T2 in W2 Step 8, deferred) | done (T1) | 6706aed | 2026-12-12 |
| P5 | W3 | `first_run_work_may_start` (ported in P3, T1 done; T2 in Z1) | done (T1) | 6706aed | 2026-12-12 |
| P5 | W4 | `should_relaunch` (ported in P3, T1 done; T2 in Z1) | done (T1) | 6706aed | 2026-12-12 |
| P5 | H1 | Linux quince-bench, P1-c T2 re-check (Step 7), main-thread label (`main`, by tid; quinced not renamed), `env.latency_end` | done (T1); Step 7 T2 pending (queued behind the alpha); wsmac_storage_move_tests deferred to a quiet host (Z1) | e579e1b | 2026-12-12 |
| P5 | H2 | Baseline benchmark (T2, alone) | todo | - | 2026-12-12 |
| P5 | K1 | Disk layout, cache and aio on the HDD (owner cut: L0 vs L1, default vs C2) | done (T1); Steps 3, 4, 6, 7 T2 pending (queued); wsmac_storage_move_tests deferred to a quiet host | d844a42 | 2026-12-12 |
| P5 | D2 | Idle CPU of the guest watcher, behind `[experimental] quietWatcher` (off by default) | done (T1); Step 5 T2 pending (queued); wsmac_storage_move_tests deferred to a quiet host | cfe4c3d | 2026-12-12 |
| P5 | Z1 | Phase close, report, PR | todo | - | 2026-12-12 |
| P5 | F1 | One copy per frame: the crop reuses the frame before's buffer and swaps into `last_frames_` (was `frames_by_win_` plus `prev`); no per-frame allocation, zero fill or second copy | done (T1, owner approved 2026-12-12); T2 before/after in the P5 session (`P5.md` F3/F1/F2 recipe) | (this PR) | 2026-12-12 |
| P5 | F2 | Dirty windows only, behind `[experimental] dirtyWindowsOnly` (off by default: the crop choice before F2, one damage box): VNC damage kept as rects; `window_needs_crop` (`stream_dirty.hpp`) also redraws on geometry, cover/stacking or corner change, redo, or damage taken while a window waited | done (T1, owner approved 2026-12-12); T2 before/after in the P5 session | (this PR) | 2026-12-12 |
| P5 | F3 | Frame path: crop and alpha in one pass (`crop_opaque_bgra`), PPM and swizzle decision (`P5.md` F3) | done (T1, owner approved 2026-12-12); T2 before/after in the P5 session | 2e21b17 (PR #46) | 2026-12-12 |
| P5 | H3, W2, K2 | Deferred to the post-alpha plan (owner 2026-12-12) | todo (deferred) | - | 2026-12-12 |
| P3 | S0 | Phase start, inputs (Real names J1-J25, K1-K8), porting-map rows, owner queue | done | 37c6fee..e2ee4dc | 2026-12-11 |
| P3 | W0 | Wayland build, lazy display, headless children | done | 255665c..2532e1d | 2026-12-11 |
| P3 | W1 | `WaylandHost` (replaces `RootlessCompositor`) | done | e2ee4dc..897396f | 2026-12-11 |
| P3 | W2 | `WindowStreamer` on Linux | done | 2532e1d..f9fda25 | 2026-12-11 |
| P3 | W3 | Keyboard, pointer and scroll input; Keyboard settings | done | merged into phase/P3-desktop by 88d92d6 (115/115 tests) | 2026-12-12 |
| P3 | W4 | Window behaviour: focus, resize, minimise, close, popups, menu bar, scale | done | merged into phase/P3-desktop by 88d92d6 (115/115 tests) | 2026-12-12 |
| P3 | W5 | Clipboard both ways | done | merged into phase/P3-desktop by 88d92d6 (115/115 tests) | 2026-12-12 |
| P3 | W6 | Files dropped on a Mac window | done | merged into phase/P3-desktop by 88d92d6 (115/115 tests) | 2026-12-12 |
| P3 | W7 | Desktop routes and `quinced` wiring; CLI-only and no-display behaviour | done | merged into phase/P3-desktop by 88d92d6 (115/115 tests) | 2026-12-12 |
| P3 | L1 | `.desktop` launchers in step with the app registry | done | merged into phase/P3-desktop by 88d92d6 (115/115 tests) | 2026-12-12 |
| P3 | L2 | App icons from the guest into hicolor | done | merged into phase/P3-desktop by 88d92d6 (115/115 tests) | 2026-12-12 |
| P3 | L3 | Document types for "Open With" | done | merged into phase/P3-desktop by 88d92d6 (115/115 tests) | 2026-12-12 |
| P3 | L4 | `quince-launch` | done | merged into phase/P3-desktop by 88d92d6 (115/115 tests) | 2026-12-12 |
| P3 | M1 | `quince-manager` host (C++, WebKitGTK 6, libadwaita); single instance and the L-326 quit race | done | merged into phase/P3-desktop by 88d92d6 (115/115 tests) | 2026-12-12 |
| P3 | M2 | Quince theme from Orchard, and the icon set | done | merged into phase/P3-desktop by 88d92d6 (115/115 tests) | 2026-12-12 |
| P3 | M3 | Manager wording and bridge for Linux; library pin | done | merged into phase/P3-desktop by 88d92d6 (115/115 tests) | 2026-12-12 |
| P3 | B1 | macOS version and GPU badge; macOS versions per instance in Settings | done | merged into phase/P3-desktop by 88d92d6 (115/115 tests) | 2026-12-12 |
| P3 | G1 | Settings: General, Resources, GPU, Sharing, Interop, Developer, About; `quince --config`; `docs/settings.md` | done | merged into phase/P3-desktop by 88d92d6 (115/115 tests) | 2026-12-12 |
| P3 | N1 | Network and Ports pages; forwarding rules | done | merged into phase/P3-desktop by 88d92d6 (115/115 tests) | 2026-12-12 |
| P3 | N2 | Proxy page and GNOME proxy settings | done | merged into phase/P3-desktop by 88d92d6 (115/115 tests) | 2026-12-12 |
| P3 | N3 | SSH page (WSL-style `ssh quince-guest`) | done | merged into phase/P3-desktop by 88d92d6 (115/115 tests) | 2026-12-12 |
| P3 | D1 | Storage page: location move, disk size, free up space | done | merged into phase/P3-desktop by 88d92d6 (115/115 tests) | 2026-12-12 |
| P3 | D2 | USB passthrough and the Devices page | done | merged into phase/P3-desktop by 88d92d6 (115/115 tests) | 2026-12-12 |
| P3 | V1 | [T2] Done-when on GNOME, in parallel lanes | partly: the owner's beta.2 session on GNOME passed (typing in TextEdit, Mac windows, Manager, 150 %; 2026-12-12); the lane-based V1 run and HUMAN-QUEUE P3 (a)/(b) are not recorded | | 2026-12-12 |
| P3 | FR | Final whole-branch review (daemon, UI, desktop) and its fix wave | done | the fix commits after 88d92d6 on phase/P3-desktop | 2026-12-12 |
| P7 | retry | iOS Simulator retry (12 GB, 6 vCPU) (docs/roadmap/reports/P7-retry.md) | retry done 2026-12-12: boots (25 min first, <1 min later), data migration fails, screen corrupted on reims; shipped as experimental | n/a | 2026-12-12 |
| P3 | FR-M6 | Deviation: `quince-install.desktop` claims only `application/x-apple-diskimage` and `application/x-xar`; zip and tar were dropped, reversing plan round 6 I6, because "Open With" for every archive offered Quince (and could make it the default) even with file associations off | done | (fix wave) | 2026-12-12 |
| P3 | FU-1 | Follow-up: the storage folder `/api/setup/storage` makes is now `Quince-Runtime` (moves already made it). Migration: none needed and none done; an existing `WSMac-Runtime` is kept and used through `storage-path.txt` and the links, never renamed; the next move makes `Quince-Runtime` | done (merged PR #48) | feature/p3-fu1-runtime-folder | 2026-12-12 |
| P3 | Z1 | Phase close | done (T1 115/115, report docs/roadmap/reports/P3.md, merged PR #11; V1 partly, see above) | 45c165b | 2026-12-12 |
| P4 | S0 | Phase start, inputs, owner queue (waiver: P3 not merged into main, owner wants the release 2026-12-11; P4 branches from P3 head 47a9243) | done | see git log | 2026-12-11 |
| P4 | V3 | new-instance form in Settings (draft removed from P3 B1; must check existing instances and reset the licence tick) | done | 3f76547 | 2026-12-12 |
| P4 | R1 | Instance routes on Linux (P3 I3, L1, L2; P4 V1, V2 routes) | done | 5b7c997 | 2026-12-12 |
| P4 | V2 (plan) | Per-instance macOS version and GPU mode: `graphics` on `/api/instances`, the fallback log line, clone keeps its macOS (L-403) | done | d756a36 | 2026-12-12 |
| P4 | A2 | Offline snapshots (`instance_snapshot`) build and pass on Linux | done | d8b6d61 | 2026-12-12 |
| P4 | A1 | Export, import and clone on Linux with size and checksum checks | done | 47c26a2, fix 32fe1ec | 2026-12-12 |
| P4 | X1 | Resource-change checks on Linux | done | c584959 | 2026-12-12 |
| P4 | T0 | T2 harness: golden images and parallel lanes (`tests/t2/quince-t2-lane.sh`) | done | 00c23d8, fix 879d771 | 2026-12-12 |
| P4 | C1 | CLI instance verbs (snapshot, restore, clone), GPU column, one exit-code rule | done | 0f3da74, fix 246ce28 | 2026-12-12 |
| P4 | T2 | [T2] Instance and CLI suites, version matrix (lanes b/c, headless): Sequoia Steps 1-5, 7-11 PASS (6 partial: boot reached the progress screen, login window not confirmed in 10 min); Sonoma 1-3, 10, 11 PASS; Tahoe (fallback display) 1-3, 8, 10, 11 PASS; Step 12 crash runner PASS. Not run on Sonoma (4-9) and Tahoe (4-7, 9, repair): same code path PASS on Sequoia (owner cut for beta.1). Pending owner/lane a: Tahoe [gpu] Step 2, Step 8 share check, `--integrate`, GNOME streaming. Fixes 3748be1 (clone space check without vms/), de1a909 (lane script). See reports/P4.md | done | 3748be1, de1a909 | 2026-12-12 |
| P4 | T2-FU | Follow-ups from T2: L-406 (backing-chain space check), L-407 (hash while extracting), L-408 (READY column in `quince -l -v`) | done (c61dfa8 L-111, 38e2014, e95fc94, ec3c371; T2 pending, queued) | | 2026-12-12 |
| P4 | V1 | [T2] macOS versions on Linux: Sequoia PASS (15.8.3, golden `sequoia-2026-12-12`); Sonoma steps 1-3 PASS (14.8.9), the rest cut by the owner; Sequoia and Sonoma gates passed on beta.1 | done | | 2026-12-12 |
| P4 | Z1 | Phase close: merge of P3, T1 121/121, report, PR | done (T2 suites on Sequoia, Sonoma, Tahoe: reports/P4.md "T2 results"; merged PR #12, #20) | a7f1abe | 2026-12-12 |
| P6 | S0 | Phase start, inputs checked | done | (this commit) | 2026-12-12 |
| P6 | U2 | Instance name on the library page: a line under the library title (`macOS instance: <name>`; with several instances ` · Default` or ` · Default is <name>` and the count); the General runtime card keeps its line for several instances (`instances_test`, `a11y_test`) | done (T1 and a browser walk against a mock quinced; GNOME check queued in `reports/P6-keyboard-walk.md`) | (this PR) | 2026-12-12 |
| P6 | N1b | Horizontal scroll as Shift + vertical wheel (experimental, off by default; `WindowStreamer::set_horizontal_scroll`, wired to `[experimental] horizontalScroll` in quinced; T2 in N4) | done (T1; not verified on a real VM) | b07886d | 2026-12-12 |
| P6 | N2a | Host keymap, key routing and `zwp_text_input_v3` (experimental, off by default: `WindowStreamer::set_text_input`, wired to `[experimental] textInput` in quinced; text sink from N2b; libxkbcommon0 is a host prerequisite of the AppImage) | done (T1; not verified on a real VM) | c6329f1 | 2026-12-12 |
| P6 | N2b | Text channel: pasteboard helper (transient, concealed, restored) and Command+V through QMP, input held in order during a paste, held modifiers lifted; text valid UTF-8 and <= 4096 bytes (security review I1); `text: <n> paste(s), max <ms> ms` latency line at most once a minute (X0 dropped, owner 2026-12-12); after a helper failure waiting texts are dropped and new ones for 5 s (review I1); experimental, `[experimental] textInput` off by default (L-603) | done (T1; not verified on a real VM; T2 pending (queued): one owner session) | (this commit) | 2026-12-12 |
| P6 | X0 | [T2] Text channel spike | dropped (owner 2026-12-12: N2b is the design; latency from its log line in the owner session) | - | 2026-12-12 |
| P6 | G2 | Fractional scaling: `wp_fractional_scale_v1` per window, the pointer loaded at the host scale and shown through a viewport (sharp at 125-200 %), `host_scale` in `/api/stream/windows`; pointer mapping unchanged (logical / ui_scale). Behind `[experimental] fractionalScale` (off by default: it changes the pointer at 200 %); Mac window rendering unchanged | done (T1; not verified on a real VM; T2 pending (queued): one owner session, 150 % only) | (this commit) | 2026-12-12 |
| P6 | UI-9 | Keyboard-only pass of the Manager (Chromium walk against a mock quinced, every page): fixed the tile menu key and Shift+F10 (opened nothing where the browser sends no contextmenu), Tab out of the tile menu (left it open), the menu of a System Apps tile (opened outside the modal dialog, so inert), Esc on that menu (also closed the dialog), focus after System Apps closes (back on its folder) and after Remove (first tile), Esc in a filled search field (left Settings; now clears it first). Tests in `library_menu_test`, `settings_nav_test` | done (T1 and browser walk; the owner walk on GNOME/WebKitGTK stays queued in `reports/P6-keyboard-walk.md`) | (this PR) | 2026-12-12 |
| P6 | N4 | [T2/T3] Input matrix (US, German) | done (owner 20-minute session passed 2026-12-12: US and German typing with textInput, 150 % with fractionalScale) | - | 2026-12-12 |
| P6 | Z1 | Report, PR | todo | - | 2026-12-12 |
| P6 | U4 | Setup error, diagnostics export | done (T1; T2 cut, owner 2026-12-12) | beta.1 import | 2026-12-12 |
| P6 | U5 | Force quit | done (T1; T2 cut, owner 2026-12-12) | beta.1 import | 2026-12-12 |

P4 output for P3 (J14, V2): every `/api/instances` item now carries `graphics` (`"reims-vgpu"` or `"vmware-svga"`, `graphics_for` of the instance's recorded macOS and `[runtime] graphics`, the value P1's start path sets); the other keys are beta.1's, unchanged. P3 B1's `versionBadge` reads it.


P1 start (S0, 2026-12-11): branch `phase/P1-core` is based on the PR #3 import (4bdba48 is an ancestor of HEAD) with the plans merged. `origin/main` does not have the beta.1 import yet (the owner merges PR #3); `origin/main` is an ancestor of this branch. P0 A3 is blocked (L-001), so no P0 go/no-go is recorded. `git merge origin/main` before V1's PR; never rebase a pushed branch. `instance_apps_file` and `tests/wsmac-install-xcode-tests.sh` exist, so A6 follows its main path. `git merge-base HEAD upstream/main` fails (no WSMac history). CTest registers 32 tests after S0 (CI `QUINCE_MI73` is 32). P1 ends with N_TESTS registered tests; P1 sweep and final fix wave 553d4dc..6dbe910; report `docs/roadmap/reports/P1.md`.

P2 start (S0, 2026-12-11): branch `phase/P2-cli` at dff559e (P1 #5 and the beta.1 sync #6 merged); `git merge-base HEAD upstream/main` fails. Baseline: 73 CTest tests, all pass (build dir `~/Working_2/.quince-dev/tmp/p2-build`). Real names of I1 to I25 are in the plan's Inputs table; A3 is not needed (I8 present).

P3 start (S0, 2026-12-11): branch `phase/P3-desktop` at 37c6fee (the last reviewed P2 commit). P2 is NOT merged into main yet (PR xzZero/Quince#8 open), so the "P1 and P2 merged" prerequisite is waived by controller ruling. `git merge-base HEAD upstream/main` fails. Real names (J1-J25, K1-K8) were recorded from this branch's code; `origin/phase/P2-cli` already has one newer commit (947241f, online installer L-114) and may gain more (long-job idle fix), so re-check J/K names that touch setup or idle at the next sync. J22 (golden image and lane script) and J23 (api_port, per-root sockets) both exist, so V1, D1 and D2 keep their lane tags. Owner queue: HUMAN-QUEUE "P3 (a)-(e)".

P6 start (S0, 2026-12-12): branch `phase/P6-ui-input` at 3cda2c3 (the P6 plan on `phase/P8-release` 79cffac); `git merge-base HEAD upstream/main` fails. Build dir `~/Working_2/.quince-dev/tmp/p6-build`, TMPDIR `~/Working_2/.quince-dev/tmp/p6-tmp` (both ledgered). Inputs I1-I6 re-checked with the plan's grep: unchanged (`keymap` closes the fd at `wayland_host.cpp:416`, `wl_cursor_theme_load` at :1007, `kGuestPasteCommand` in `clipboard_bridge.hpp:24`, `wheel-left` in `input_map.hpp:38`, `rt-version` in the Manager). Guest input source: no source sets one (`git grep "HIToolbox\|AppleSelectedInputSources\|InputSource" -- src` finds nothing), so the guest keeps whatever input source macOS setup chose (not checked on a real guest: T2 pending (queued)); N2's positional keys assume ABC/US (O-1: owner accepted 2026-12-12, the guest input source stays ABC/US). Manager tasks U2 and UI-9 run in `Quince-P6M` (`feature/P6-manager`).

## Phase assignments from the beta.1 import

Owner-accepted (PR #3 review, 2026-12-11); the porting map carries them:

- P1: `keyboard_map.hpp` (pure `KeyboardMap`/`MacKey` types split out of `input_map.hpp`, needed by `wsmac_config.hpp` and `wsmd_routes.hpp`), `guest_clock`.
- P2: `keychain`, `devtools`, `git_credential`.
- P3: `input_map` (VK/`KeyMapper` parts), `port_rules`, USB (`usb_passthrough`, usb filter test).
- P4: `instance_snapshot`.
- P4 (P3 G1 review M1): `instance_archive.cpp` still accepts only 4096..65536 MiB of memory and falls back to 5120, while Settings > Resources now allows up to host − 4096 MiB. Export/import or clone of an instance above 64 GiB comes back at 5 GB; align the archive range with the Settings map in P4.
- P5: `wsmac-bench` (rulings round 5: P5 H1).

The P1 and P2 plans are amended for these in the next plan round.
