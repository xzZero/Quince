# P5 Performance: Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Make WSMac measurably faster and cheaper at idle: a repeatable benchmark harness and a recorded baseline first, then fewer copies per frame, no 400 ms poll, a quieter guest window watcher, shorter setup waits, and faster app launches right after setup. Every change ships with a before/after number.

**Architecture:** A small, unshipped C++ tool `wsmac-bench.exe` drives the running WSMac through its authenticated API (P1 token, `wsm::api::request`) and the `wsmac` CLI. It writes one JSON file per run. wsmacd gains only diagnostics it lacks today: a sample counter on `/api/stream/latency`, a per-window presented-frame count on `/api/stream/windows`, thread names, and a per-call-site sleep ledger in the setup log. Optimisations change `window_streamer.cpp`, `wsmd.cpp` and `provisioner.cpp` in place. No new layers.

**Tech Stack:** C++20, CMake ≥ 3.25, MSVC (VS 2022 Build Tools), nlohmann/json 3.12.0 (vendored), Win32 (`GetProcessTimes`, `GetThreadTimes`, `GetProcessIoCounters`, `GetProcessMemoryInfo`, DXGI adapter list), PowerShell. Guest: macOS Tahoe 26 shell tools (`sysctl`, `top`, `vm_stat`, `ps`) through `wsmac`.

**Spec:** [docs/superpowers/specs/2026-12-06-wsmac-roadmap-design.md](../specs/2026-12-06-wsmac-roadmap-design.md), phase P5 (measure first, M5.1 to M5.3, AC), sections 7 and 10. TD details: [docs/wsm-analysis/WSM-architecture.md](../../wsm-analysis/WSM-architecture.md) TD-27, TD-30. Limits: [docs/roadmap/limitation.md](../../roadmap/limitation.md) L-12, L-18, L-20 (L-20 is on `origin/phase/P0-bootstrap`; S0 merges it). WSM's own numbers: [docs/PERFORMANCE.md](../../PERFORMANCE.md).

**Baseline.** Written against `origin/phase/P3-instances` `29eee5c`. Names read there: `WindowStreamer::capture_loop`, `vnc_loop`, `dump_loop`, `setup_assistant_loop`, `input_loop`, `menubar_loop`, `watch_loop`, `kWindowScript` (the guest JXA watcher, `delay(0.05)`), `latency_json()`, `debug_json()`, `frames_by_win_`, `Frame`, `GuestWin` (`window_streamer.hpp`/`.cpp`); `hide_runtime_windows_once` and the `Sleep(400)` thread (`wsmd.cpp`); `Provisioner::pause_ms`, `Provisioner::log`, `Provisioner::set` (`provisioner.cpp`, log `logs\provision.log`, lines `HH:MM:SS [state] title — detail`); `register_wsmd_routes`, `WsmdContext` (`wsmd_routes.hpp`); `wsm::api::request`, `run_job`, `ensure_service` (`wsm-core/include/wsm/api_client.hpp`); `read_api_token` (`api_token.hpp`); `wsmac::parse_args`, `Verb` (`src/wsmac-cli/include/wsmac/cli.hpp`). Locate code by symbol, not line.

**Task order.** S0, Q1, H1, H2 (baseline, T2), H3 (T2), F1, F2, F3, D1, D2, W1, W2 (T2 setup run), W3, W4, then Z1. F1 and F2 both edit `capture_loop`: run one after the other. W2, W3 and W4 share one "after" setup run, made once W4 is implemented. Every optimisation task measures on its own commit, against the baseline or against the previous task's "after" run when that task moved the same metric.

## Global Constraints

- Branch `phase/P5-performance`, created from `phase/P5-P6-plans` (which holds this plan and is based on `origin/phase/P3-instances`). Worktree `H:\Coding\WSMac-P5`. Agents push only `phase/*` and `feature/*`. Never push `main` or tags, and never force-push. The owner merges.
- Tools: CMake `H:/Tools/CMake/bin`, GitHub CLI `H:/Tools/GitHubCLI`, VS Build Tools `H:/Tools/VS2022BuildTools`. No new toolchain, profiler or package (no WPT/xperf install). Measurement uses Win32 calls and guest shell tools only.
- Build and test (worktree root):
  - Configure: `H:/Tools/CMake/bin/cmake.exe -S . -B build/dev -G "Visual Studio 17 2022" -A x64`
  - Build: `H:/Tools/CMake/bin/cmake.exe --build build/dev --config Release --parallel 2`
  - Test: `H:/Tools/CMake/bin/ctest.exe --test-dir build/dev -C Release --output-on-failure`
- **Host:** i5-8400 (6 cores), 16 GB RAM, Windows 10 19045, Intel UHD 630 and GTX 1050 Ti. **VM:** 4 vCPUs, 5 GB (`/api/settings/resources`); do not change them for a benchmark. The VM's GPU is whatever the instance has; every result file records it.
- **The guest desktop is a flat colour on purpose.** It keeps VNC dirty areas small. Do not change it, and do not benchmark with a wallpaper.
- **Benchmark conditions (every run):** no build, `cargo`, test run or other agent's VM work on the host (L-18; CPU load also skews every number); Manager window closed; host on AC power and the same Windows power plan as the baseline (recorded); the guest settled first (1-min load average < 1.5, or 10 min after boot, whichever comes first; the wait is recorded); one VM. A run that breaks a condition is discarded and noted, never averaged in.
- **Gain rule.** For each metric, the baseline is 3 runs of the scenario on the same build. Noise band = max(5 %, (highest run median − lowest run median) / middle run median). A change counts as a gain only if the median of 3 "after" runs beats the baseline median by more than the noise band, and no other harness metric in the same scenario gets worse by more than its band. A change without a gain is reverted, and the report says so.
- Result files: `docs/roadmap/reports/P5-bench/<yyyy-mm-dd>-<task>-<before|after|baseline>-<n>.json` (a few KB each, committed). Summary tables go in `docs/roadmap/reports/P5.md`.
- `wsmac-bench.exe` is a development tool: built by CMake into `build/dev/bin`, never added to `packaging/build-release.ps1`'s copy list (P8a owns packaging).
- New tests: one executable per task, `wsmac_<area>_tests`, P1's `CHECK` style, registered in `tests/CMakeLists.txt` (CI runs `wsmac_.*`). Each task ends with the full ctest passing.
- Test tiers (spec 7.3). **T2** steps need the real VM on the owner's PC, on `H:`, one VM at a time; they are marked **T2**. A result that only reached T1 is reported as "not verified on a real VM". Every benchmark run is T2.
- Waits that come right before typing into macOS Recovery (`boot_into_recovery`, the Recovery Terminal steps) are out of scope for W2: they exist because keystrokes were dropped (L-18, L-19).

## Review Focus

1. **A benchmark that measures the wrong window.** Launch and frame metrics must match the window by bundle id and wait for its first presented frame, not for any frame. Pinned in Task H1 (`launch_result_needs_matching_bundle`).
2. **A latency sample read twice.** `/api/stream/latency` keeps only the last value; a key whose frame never came must not reuse the previous key's number. Pinned in Task H1 (`stale_latency_sample_rejected`) through `input_samples`.
3. **A QEMU window flashing on the desktop after the poll is gone (TD-30).** The hook can miss a window created before it was installed. Pinned in Task D1 (`hide_retries_after_start`) and its T2 step (`qemu_visible_windows == 0` across 3 VM starts).
4. **Slower window appearance from a slower guest watcher.** A longer idle poll must not delay a new app window by more than its own period. Pinned in Task D2 (watcher period stays 50 ms for 2 s after any list change; launch metric checked).
5. **A shortened setup wait that fires early.** An event wait replacing a fixed sleep keeps the old sleep as its upper bound and the step's old timeout. Pinned in Task W2 (`event_wait_never_longer_than_sleep`).

---

### Task S0: Phase start

**Files:** `docs/roadmap/STATUS.md`

- [ ] **Step 1: Merge** `git fetch origin upstream`, then `git merge --no-ff origin/phase/P3-instances` (if it moved since `29eee5c`), `git merge --no-ff origin/phase/P1-security` (brings `82a0ceb`: graceful quit never kills, `/api/apps/quit-unconfirmed`, `/api/apps/force-quit`, L-117) and `git merge --no-ff origin/phase/P0-bootstrap` (brings L-20). Resolve `STATUS.md` and `limitation.md` by keeping every row and entry. Merge `upstream/main` only if it has new commits (spec section 9).
- [ ] **Step 2: Check names** listed under Baseline: `git grep -n "latency_json\|frames_by_win_\|hide_runtime_windows_once\|pause_ms\|kWindowScript" -- src`. Note any difference in the S0 STATUS row.
- [ ] **Step 3: Build and full ctest.** Expected: all pass.
- [ ] **Step 4: Commit** `chore(P5): merge P3, P1 and P0 tips` and push `phase/P5-performance`.

### Task Q1: Authenticated quit route and `wsmac --quit` (L-12)

The harness restarts WSMac between scenarios; today only the tray can quit it.

**Files:**
- Modify: `src/wsm-runtime/include/wsm/wsmd_routes.hpp` (`WsmdContext`), `src/wsm-runtime/src/wsmd_routes.cpp`, `src/wsm-runtime/src/wsmd.cpp` (sets the callback), `src/wsmac-cli/include/wsmac/cli.hpp`, `src/wsmac-cli/src/cli_args.cpp`, `src/wsmac-cli/src/cli_control.cpp`, `src/wsmac-cli/src/main.cpp`
- Test: `tests/wsmac_wsmd_routes_tests.cpp`, `tests/wsmac_cli_args_tests.cpp`, `tests/wsmac_cli_control_tests.cpp`

**Interfaces:**
- Produces: `WsmdContext::request_quit` (`std::function<void()>`); wsmd sets it to `g_tray_request.store(TrayAction::Quit)`, so the route takes the tray's Quit path (guest shutdown, then exit).
- Produces: `POST /api/quit` → 202 `{"ok":true}`; token and Host checks as every route (router default). Not exclusive.
- Produces: `Verb::Quit` for `wsmac --quit`; help line `  --quit              Shut macOS down and quit WSMac on Windows`. It posts `/api/quit`, then waits up to 180 s for the `wsmacd.exe` of this install to exit. Exit 0 when it exited, 1 on timeout or no reply.

- [ ] **Step 1: Failing tests.** Routes: `quit_needs_token` (no token → 401, `request_quit` not called); `quit_calls_once` (with token → 202, counter == 1). CLI args: `parse_args({"--quit"}).opt.verb == Verb::Quit`. CLI control: against the test HTTP server, `--quit` with a server that answers 202 and a fake "process exited" probe → exit 0; with no exit before the (test-shortened) deadline → 1.
- [ ] **Step 2: Run.** Expected: FAIL (no route, no verb).
- [ ] **Step 3: Implement** per Interfaces. The wait uses the same install-path check as the tray code (`process_runs_executable`), never an image-name kill.
- [ ] **Step 4: Run** the tests, then full ctest. Expected: PASS.
- [ ] **Step 5: Docs.** L-12 to Resolved with the commit; HUMAN-QUEUE and RESTART lose the Ctrl+Break workaround.
- [ ] **Step 6: Commit** `feat(api): authenticated quit route and wsmac --quit (L-12)`.

### Task H1: Benchmark harness `wsmac-bench.exe`

**Files:**
- Create: `src/wsmac-bench/CMakeLists.txt`, `src/wsmac-bench/main.cpp`, `src/wsmac-bench/include/wsmac_bench/stats.hpp`, `docs/roadmap/reports/P5-bench/README.md` (the protocol below, verbatim, for whoever reruns it)
- Modify: `CMakeLists.txt` (`add_subdirectory(src/wsmac-bench)`), `src/wsm-runtime/include/wsm/window_streamer.hpp` (`GuestWin::presented`, `diag_samples_`), `src/wsm-runtime/src/window_streamer.cpp` (`latency_json`, `debug_json`, thread names), `src/wsm-runtime/src/wsmd.cpp` (thread names)
- Test: `tests/wsmac_bench_tests.cpp`

**Interfaces:**
- Produces (`stats.hpp`, namespace `wsmac::bench`, header-only, no Win32):
  - `struct Summary { size_t n; double min, p50, p95, p99, max, mean; };` `Summary summarize(std::vector<double> samples);` nearest-rank percentiles; empty input gives all zeros and `n == 0`.
  - `double noise_band(const std::vector<double>& run_medians);` the Global Constraints rule: max(0.05, (max − min) / middle value); fewer than 2 runs gives 0.05.
  - `enum class Verdict { Gain, NoGain, Regression };` `Verdict compare(double base_median, double after_median, double band, bool lower_is_better);`
  - `std::optional<double> launch_ms(const nlohmann::json& windows, std::string_view bundle, double elapsed_ms);` elapsed when some entry has `bundle` equal and `presented > 0`, else `nullopt`.
  - `std::optional<double> fresh_latency(const nlohmann::json& before, const nlohmann::json& after);` `after["input_to_frame_ms"]` only if `after["input_samples"] > before["input_samples"]`.
  - `std::map<std::string, double> setup_phase_seconds(std::istream& provision_log);` seconds spent in each `[state]` from consecutive `HH:MM:SS [state]` lines of the last setup in the log (the last `[preparing]` or first state line after a `[failed]`/`[ready]` starts a new setup; midnight wrap adds 24 h).
- Produces (wsmacd diagnostics, additive JSON fields only):
  - `/api/stream/latency` adds `"input_samples": <count of stored input_to_frame_ms values>`.
  - `/api/stream/windows` entries add `"presented": <frames presented for that window>` (incremented where `frames_.fetch_add(1)` runs, under `mu_`).
  - Long-lived threads get `SetThreadDescription` names: `wsmac-capture`, `wsmac-vnc`, `wsmac-dump`, `wsmac-input`, `wsmac-menubar`, `wsmac-watch`, `wsmac-setup-guard`, `wsmac-hide-poll`, `wsmac-winevent`, `wsmac-main`.
- Produces (CLI; every subcommand prints one JSON object and, with `--out <file>`, writes it): `wsmac-bench <scenario> [--label <text>] [--out <file>]`. All requests use `wsm::api::request` with `read_api_token(resolve_wsm_root())`; guest commands run `wsmac.exe -e <argv>` from the same `bin` folder. Every result has an `"env"` object: WSMac `git describe` (passed as `--label`), date, CPU name, RAM, DXGI adapter names, VM GPU (`/api/settings/gpu`), VM cpus and MiB (`/api/settings/resources`), power plan (`powercfg /getactivescheme`), stream transport (`/api/stream/status`), settle wait in s, guest 1-min load average at start. During a scenario the tool posts `/api/vm/keepalive` every 30 s.

| Scenario | What it does | Metrics |
| --- | --- | --- |
| `idle --seconds 120 [--window com.apple.calculator]` | Optional app open, no input | CPU % of one core per process (`wsmacd.exe`, `WsmacManager.exe` if running, `qemu-system-x86_64.exe` of this install) and per wsmacd thread by name; working set and private bytes; wsmacd I/O write bytes; guest load average and top 5 processes by CPU (`top -l 2 -s 5 -n 5 -o cpu -stats pid,command,cpu`, second sample); guest `vm_stat` free and compressed pages; `qemu_visible_windows` (top-level windows of this install's QEMU without `WS_EX_TOOLWINDOW` or left of −30000) |
| `frames --seconds 10` | Opens Calculator, then runs `/tmp/wsmac-bench.command` (`while :; do printf '%s\n' $RANDOM; done`) in Terminal via `open` | fps of the Terminal window (`presented` delta / s); wsmacd CPU ms per presented frame; qemu CPU %; wsmacd I/O write bytes |
| `keys --count 50` | Opens an empty `/tmp/wsmac-bench.txt` in TextEdit; per key: read latency, `POST /api/stream/key {"qcode":"a"}`, wait 300 ms, read latency | `input_to_frame_ms` summary of fresh samples; count of stale samples |
| `launch --app <registry id> --bundle <bundle id> --proc <process name> --runs 5` | Per run: `wsmac -e pkill -x <proc>`, wait until no window has the bundle, settle 5 s, `POST /api/apps/launch {"id"}`, poll `/api/stream/windows` every 20 ms | launch-to-first-frame ms summary; runs that timed out (120 s) |
| `api --count 200` | `GET /api/health`, `GET /api/vm/status` alternately | round-trip ms summary per path |
| `trace --seconds 900 --interval 10` | Guest load average and top 5 processes every interval | time series |
| `setup-phases <provision.log>` | Parses a log; no API | seconds per state, total |

Note: `input_to_frame_ms` runs from the key's queue time in wsmacd to the compositor present of the next changed frame. It leaves out the Windows compositor (about one display refresh) and can be shortened by an unrelated frame (TextEdit's caret blink); the 300 ms gap and 50 keys keep that visible in the spread. WSM's own "key to visible pixels" (31 ms median, `docs/PERFORMANCE.md`) is a different measure and is not compared.

- [ ] **Step 1: Failing tests** `wsmac_bench_tests`:

```cpp
auto s = summarize({5, 1, 3, 2, 4});
CHECK(s.n == 5 && s.min == 1 && s.p50 == 3 && s.max == 5 && s.mean == 3);
CHECK(summarize({}).n == 0);
CHECK(noise_band({100, 104, 110}) > 0.09 && noise_band({100, 101, 102}) == 0.05);
CHECK(compare(100, 80, 0.05, true) == Verdict::Gain && compare(100, 97, 0.05, true) == Verdict::NoGain
      && compare(100, 120, 0.05, true) == Verdict::Regression);
auto w = json::parse(R"([{"bundle":"com.apple.Terminal","presented":0},{"bundle":"com.apple.calculator","presented":3}])");
CHECK(!launch_ms(w, "com.apple.Terminal", 900));                       // launch_result_needs_matching_bundle
CHECK(*launch_ms(w, "com.apple.calculator", 900) == 900);
CHECK(!fresh_latency(json{{"input_samples",7},{"input_to_frame_ms",30}},
                     json{{"input_samples",7},{"input_to_frame_ms",30}}));   // stale_latency_sample_rejected
CHECK(*fresh_latency(json{{"input_samples",7}}, json{{"input_samples",8},{"input_to_frame_ms",41}}) == 41);
std::istringstream log("10:00:00 [preparing] Preparing\n10:05:00 [downloading] Getting macOS\n10:35:00 [ready] Done\n");
auto ph = setup_phase_seconds(log);
CHECK(ph["preparing"] == 300 && ph["downloading"] == 1800);
```

- [ ] **Step 2: Run** build. Expected: FAIL, `Cannot open include file: 'wsmac_bench/stats.hpp'`.
- [ ] **Step 3: Implement** `stats.hpp`, then the wsmacd diagnostics, then `main.cpp` per Interfaces. Check the state names `setup_phase_seconds` sees against `prov_state_name` in `provisioner.cpp` and use them in the README.
- [ ] **Step 4: Run** the test, then full ctest. Expected: PASS.
- [ ] **Step 5: Smoke (T2, 5 min).** With the VM running: `wsmac-bench api --count 20` and `wsmac-bench idle --seconds 10` print JSON with every field set. Expected: no zero CPU for qemu, `qemu_visible_windows` 0.
- [ ] **Step 6: Commit** `feat(bench): wsmac-bench harness and stream diagnostics`.

### Task H2: Baseline (T2)

**Files:** `docs/roadmap/reports/P5-bench/*-H2-baseline-*.json`, `docs/roadmap/reports/P5.md`

- [ ] **Step 1: Prepare.** Build Release at the H1 commit, copy nothing into `dist`. `wsmac --quit`, start WSMac, start the VM, add Calculator, TextEdit and Terminal with `add-builtin` if missing (note their registry ids).
- [ ] **Step 2: Run each scenario 3 times** (fresh `wsmac --quit` and VM start between the 3 rounds): `idle --seconds 120` with no app window; `idle --seconds 120 --window com.apple.calculator`; `frames --seconds 10`; `keys --count 50`; `launch` ×5 each for Calculator, TextEdit, Terminal (warm); `api --count 200`. Plus a cold launch: Terminal as the first launch after VM start, once per round (3 values).
- [ ] **Step 3: Setup baseline.** Run `setup-phases` on the newest complete setup in `logs\provision.log` (P0 B6 or P3 T2). No complete setup in the log: mark B8 "pending W2 Step 1" in the report.
- [ ] **Step 4: Report.** `P5.md` gets the baseline table (metric, median, p95, noise band) and the `env` block. Expected: every metric has 3 runs, or a written reason.
- [ ] **Step 5: Commit** `docs(P5): baseline measurements`.

### Task H3: GPU placement (T2, measurement only)

The VM and WSMac's compositor (`D3D11CreateDevice` with the default adapter) can share the UHD 630. Since P3 M3.6 the VM can use the GTX 1050 Ti.

- [ ] **Step 1:** Record the compositor's adapter (`wsmacdbg bench` prints it) and the VM GPU from H2's `env`.
- [ ] **Step 2:** Switch the VM GPU in Settings (P3 R3 GPU choice; VM stopped), then repeat H2 Step 2's `idle --window`, `frames` and `keys` scenarios 3 times.
- [ ] **Step 3:** Apply the gain rule per metric. A gain on `frames` or `keys` without an `idle` regression: write a HUMAN-QUEUE entry proposing the default GPU order (numbers, recommendation). No code change in P5. Restore the original GPU.
- [ ] **Step 4: Commit** `docs(P5): GPU placement measurements`.

---

## M5.1: Frame path (TD-27 short term)

Today, per presented frame on the VNC path: VNC rects are copied into `fb_`; each window is cropped from `fb_` into a new `o.px`; rows are compared with the last frame; the frame is uploaded with `UpdateSubresource`; and `frames_by_win_[wid].px = o.px` copies the whole window again for `hit_caption` and `/api/stream/dump`. Every window is cropped on every wakeup, even when QEMU's dirty area does not touch it.

### Task F1: No second full copy per frame

**Files:** Modify `src/wsm-runtime/include/wsm/window_streamer.hpp` (`Frame`, `frames_by_win_`), `src/wsm-runtime/src/window_streamer.cpp` (`capture_loop`, `hit_caption`, `debug_dump_frame`)

**Interfaces:** `frames_by_win_` is removed. The capture thread's per-window last frame (`prev`) becomes the member `std::map<uint32_t, Frame> last_frames_` guarded by `frame_mu_`; `Frame { int w = 0, h = 0; std::vector<uint8_t> px; }` unchanged. `capture_loop` moves `o.px` into it (no copy) and reuses the previous buffer for the next crop with `std::swap`. `hit_caption` and `debug_dump_frame` read `last_frames_` under `frame_mu_`.

- [ ] **Step 1: Before.** H2's `frames` and `idle --window` results are the before.
- [ ] **Step 2: Implement** per Interfaces. Hold `frame_mu_` only for the move/swap, never during the crop or the upload.
- [ ] **Step 3: Full ctest.** Expected: PASS.
- [ ] **Step 4: After (T2).** 3 runs of `frames` and `idle --window`. Then `POST /api/stream/dump` for the Terminal window writes a BMP that opens and shows the window, and Alt-dragging a popup's title bar still works (`hit_caption`). Acceptance: wsmacd CPU ms per frame shows a gain; fps and `idle` show no regression.
- [ ] **Step 5: Commit** `perf(stream): one copy per frame, not two (TD-27)` with the numbers in the body; on no gain, revert and record it in `P5.md`.

### Task F2: Skip windows outside QEMU's dirty area

**Files:**
- Create: `src/wsm-runtime/include/wsm/stream_dirty.hpp`
- Modify: `src/wsm-runtime/src/window_streamer.cpp` (`capture_loop`)
- Test: `tests/wsmac_stream_dirty_tests.cpp`

**Interfaces:**
- Produces (namespace `wsm::runtime`): `struct PxRect { int x0, y0, x1, y1; };` (half-open, frame pixels) and `bool window_needs_crop(PxRect window_with_shadow, PxRect dirty, bool geometry_changed, bool stack_changed, bool redo);` true if any flag is set, or the rectangles intersect. An empty dirty rect (`x0 >= x1`) intersects nothing.
- Used only on the VNC path; the screendump path crops every window as today.

- [ ] **Step 1: Failing test:**

```cpp
CHECK(!window_needs_crop({0,0,100,100}, {200,200,300,300}, false, false, false));
CHECK(window_needs_crop({0,0,100,100}, {99,99,300,300}, false, false, false));
CHECK(!window_needs_crop({0,0,100,100}, {100,0,200,100}, false, false, false));   // touching, half-open
CHECK(!window_needs_crop({0,0,100,100}, {INT_MAX,INT_MAX,0,0}, false, false, false));   // nothing changed
CHECK(window_needs_crop({0,0,100,100}, {INT_MAX,INT_MAX,0,0}, true, false, false));
CHECK(window_needs_crop({0,0,100,100}, {INT_MAX,INT_MAX,0,0}, false, true, false));
CHECK(window_needs_crop({0,0,100,100}, {INT_MAX,INT_MAX,0,0}, false, false, true));
```

- [ ] **Step 2: Run.** Expected: FAIL (missing header).
- [ ] **Step 3: Implement** `window_needs_crop`, and call it in `capture_loop` before cropping a window. The window rect includes its shadow margins (the same `sh_side`/`sh_below` the cover code uses). `geometry_changed` = differs from `prev_geom`; `stack_changed` = not `settled`; `redo` = in `redo`.
- [ ] **Step 4: Run** the test, then full ctest. Expected: PASS.
- [ ] **Step 5: After (T2).** 3 runs of `frames` (Calculator stays static beside Terminal) and `idle --window`. Plus a manual check: a menu opened over Calculator, then closed, leaves no stale pixels. Acceptance: wsmacd CPU ms per frame shows a gain over F1's after.
- [ ] **Step 6: Commit** `perf(stream): crop only windows QEMU changed (TD-27)`.

### Task F3: PPM disk round trip and CPU swizzle (measure, then decide)

The spec lists "no PPM disk round trip" and "GPU swizzle". Both apply only to the screendump path (`dump_loop` and `setup_assistant_loop` write PPM files; RGB→BGRA happens only for screendumps). VNC frames are already BGRX and never touch the disk.

- [ ] **Step 1: Measure.** From H2: `transport` in `env` and wsmacd I/O write bytes in `idle` and `frames`. Also run `idle --seconds 120` during a Setup Assistant screen if a setup is running in W2 (record only).
- [ ] **Step 2: Decide.**
  - Transport `vnc` and write bytes under 1 MB per 120 s while streaming: no gain is available on the default path. Record "kept for the screendump fallback and the setup guard" in `P5.md` and skip Steps 3–5. This is the expected result, given L-108.
  - Otherwise: the setup guard reads pixels from `fb_` while `vnc_live_` (new `bool WindowStreamer::screen_rgb(std::vector<uint8_t>& rgb, int& w, int& h)`; VNC BGRX converted to RGB in memory; screendump file only without VNC).
- [ ] **Step 3 (conditional): Test.** Add `tests/wsmac_stream_dirty_tests.cpp` case `bgrx_to_rgb_matches_ppm`: a 2×2 BGRX buffer converts to the RGB bytes a PPM of the same pixels holds (pure helper `void bgrx_to_rgb(const uint8_t* src, size_t pixels, uint8_t* dst)` in `stream_dirty.hpp`).
- [ ] **Step 4 (conditional): Implement**, then run ctest.
- [ ] **Step 5 (conditional): After (T2).** Write bytes during the Setup Assistant window are lower; the setup guard still clicks through one Setup Assistant (T2 during W2's setup).
- [ ] **Step 6: Commit** the decision (`docs(P5): screendump path measured, kept`) or the change (`perf(stream): setup guard reads VNC, not PPM files`).

## M5.2: Idle cost (TD-30)

### Task D1: Drop the 400 ms poll thread

**Files:**
- Modify: `src/wsm-runtime/src/wsmd.cpp` (remove `std::thread([] { for (;;) { hide_runtime_windows_once(...); Sleep(400); } })`), `src/wsm-runtime/include/wsm/runtime_host.hpp` and `src/wsm-runtime/src/runtime_host.cpp` (start callback)
- Test: the test file that already builds `RuntimeHost` with `fake_reims_ctl` (`git grep -l RuntimeHost tests/`; if none, a new `tests/wsmac_runtime_start_hook_tests.cpp` using `fake_reims_ctl`)

**Interfaces:**
- Produces: `void RuntimeHost::set_on_started(std::function<void()> f);` called once each time a start or resume of the VM succeeds, on the thread that started it, after `reims-ctl` returned.
- wsmd sets it to start one detached thread that calls `hide_runtime_windows_once(runtime_qemu)` at 1, 3, 10 and 30 s after the start. The WinEvent hook stays.

- [ ] **Step 1: Failing test** `hide_retries_after_start`: a `RuntimeHost` on `fake_reims_ctl` with a counting callback; one successful start → count 1; a failed start (fake exit 1) → count unchanged.
- [ ] **Step 2: Run.** Expected: FAIL (no `set_on_started`).
- [ ] **Step 3: Implement** per Interfaces; remove the poll thread.
- [ ] **Step 4: Run** the test, then full ctest. Expected: PASS.
- [ ] **Step 5: After (T2).** 3 runs of `idle --seconds 120` (no window). Then 3 VM starts from stopped, each followed by `idle --seconds 30`: `qemu_visible_windows` must be 0, and no QEMU window shows in the taskbar or Alt+Tab (look once). Acceptance: wsmacd CPU % at idle shows a gain.
- [ ] **Step 6: Report** in `P5.md`: per-thread CPU after D1. Any wsmacd thread above 0.5 % of one core at idle gets a row "candidate for a later task" (expected: `wsmac-menubar`, 25 wakeups per second). It is not changed here.
- [ ] **Step 7: Commit** `perf(wsmacd): no 400 ms window poll (TD-30)`.

### Task D2: Quieter guest window watcher

The guest JXA watcher (`kWindowScript`) calls `CGWindowListCopyWindowInfo` every 50 ms for as long as WSMac streams, and checks the pasteboard every 6th pass.

**Files:** Modify `src/wsm-runtime/src/window_streamer.cpp` (`kWindowScript`). Test: `tests/wsmac_stream_dirty_tests.cpp` (string checks on the script).

**Interfaces:** the script keeps `delay(0.05)` while the window list changed within the last 2 s, and uses `delay(0.25)` otherwise. The pasteboard check runs when 300 ms have passed since the last one (time-based, `Date.now()`), not every 6th pass. The `W`/`K`/`C`/`A` output lines stay as they are.

- [ ] **Step 1: Failing test** `watcher_backs_off`: `kWindowScript` contains `delay(0.25)` and `Date.now()`, and still contains `delay(0.05)`.
- [ ] **Step 2: Run.** Expected: FAIL.
- [ ] **Step 3: Implement** per Interfaces.
- [ ] **Step 4: Run** the test, then full ctest. Expected: PASS.
- [ ] **Step 5: After (T2).** 3 runs of `idle --window com.apple.calculator` (guest top-5 CPU: the `osascript` line, and the guest load average) and `launch` ×5 for Calculator and Terminal. Acceptance: guest `osascript` CPU shows a gain; launch-to-first-frame median not worse than baseline by more than its band plus 250 ms; copying text in a guest app still reaches the Windows clipboard within 1 s (manual check).
- [ ] **Step 6: Commit** `perf(stream): guest window watcher backs off when idle`.

## M5.3: Setup time and launch after setup

### Task W1: Sleep ledger in the setup log

**Files:**
- Create: `src/wsm-runtime/include/wsm/sleep_ledger.hpp`
- Modify: `src/wsm-runtime/include/wsm/provisioner.hpp`, `src/wsm-runtime/src/provisioner.cpp` (`pause_ms`, the end of setup)
- Test: `tests/wsmac_sleep_ledger_tests.cpp`

**Interfaces:**
- Produces (namespace `wsm::runtime`): `class SleepLedger { public: void add(uint32_t line, uint32_t ms); std::vector<std::pair<uint32_t, uint64_t>> top(size_t n) const; void clear(); };` totals per source line, sorted by total ms descending, ties by line ascending. Thread-safe (its own mutex).
- `Provisioner::pause_ms(DWORD ms, std::source_location at = std::source_location::current()) const` adds the actual time slept to the ledger under `at.line()`. Call sites do not change.
- When setup ends (ready, failed or cancelled), the provisioner logs one line `[sleeps] provisioner.cpp:<line> <seconds>s, ...` with the top 10, then clears the ledger.

- [ ] **Step 1: Failing test:**

```cpp
SleepLedger l; l.add(430, 1000); l.add(673, 15000); l.add(430, 1000); l.add(531, 800);
auto t = l.top(2);
CHECK(t.size() == 2 && t[0] == std::pair<uint32_t, uint64_t>{673, 15000} && t[1] == std::pair<uint32_t, uint64_t>{430, 2000});
l.clear(); CHECK(l.top(5).empty());
```

- [ ] **Step 2: Run.** Expected: FAIL (missing header).
- [ ] **Step 3: Implement** per Interfaces.
- [ ] **Step 4: Run** the test, then full ctest (the recovery tests that run the provisioner with fakes must still pass). Expected: PASS.
- [ ] **Step 5: Commit** `feat(setup): log where setup sleeps`.

### Task W2: Event waits for the measured slow sleeps (T2)

**Files:** Modify `src/wsm-runtime/src/provisioner.cpp` (only the call sites chosen in Step 2). Test: `tests/wsmac_sleep_ledger_tests.cpp` (`event_wait_never_longer_than_sleep`).

**Interfaces:** `bool Provisioner::wait_until(std::function<bool()> done, DWORD max_ms, DWORD poll_ms = 500, std::source_location at = std::source_location::current()) const;` polls `done` every `poll_ms` through `pause_ms` (so the ledger and cancel still work) and returns as soon as it is true, or `false` after `max_ms`. `max_ms` is the fixed sleep it replaces.

- [ ] **Step 1: Before (T2).** One full Tahoe setup of a fresh instance `bench` (`wsmac --install --version tahoe --accept-license`, P3 H2; reuses the downloaded installer; needs ≥ 60 GB free on `H:`, else HUMAN-QUEUE). Host idle throughout (L-18). Keep `provision.log` and run `setup-phases` on it; record the `[sleeps]` line. During the same run, from "macOS is ready": `trace --seconds 900 --interval 10`, and at ready + 60 s `launch` ×1 for Terminal (this is W3's before). Then `wsmac --unregister bench`.
- [ ] **Step 2: Choose.** From the `[sleeps]` line, take each call site with ≥ 60 s total that waits for something observable (QMP `query-status`, a Setup Assistant template match, SSH answering, a file appearing). Skip sites before Recovery typing (Global Constraints). Write the chosen list with its signal into `P5.md` before editing.
- [ ] **Step 3: Failing test** `event_wait_never_longer_than_sleep`: `wait_until` with `done` true on the 3rd poll returns true after about `2 * poll_ms`; with `done` always false returns false after `max_ms` (±1 poll); with cancel set returns false at once. (Uses a test-sized `poll_ms` of 10.)
- [ ] **Step 4: Run.** Expected: FAIL (no `wait_until`).
- [ ] **Step 5: Implement** `wait_until` and change each chosen site.
- [ ] **Step 6: Run** the test, then full ctest. Expected: PASS.
- [ ] **Step 7: Commit** `perf(setup): event waits for the slow fixed sleeps`.
- [ ] **Step 8: After (T2), run in W3 Step 7** (one setup on the W4 commit serves W2, W3 and W4). Acceptance: total setup time and each changed state's time beat Step 1 by more than 5 % (one run each: setup is 40–60 min, so the band is fixed at 5 % and the comparison is per state); setup reaches "macOS is ready" with no retry. Record before/after per state in `P5.md`; on no gain, revert the Step 7 commit.

### Task W3: Quieter guest right after setup

L-20 evidence: right after setup, Terminal took 2–3 min to show a window at guest load average 24–30. Part of that load is WSMac's own first-run work.

**Files:** Modify `src/wsm-runtime/src/window_streamer.cpp` (`prewarm_apps`, `fetch_system_icons`, `tune_simulators` start points). Test: `tests/wsmac_stream_dirty_tests.cpp` (`first_run_work_waits_for_load`).

**Interfaces:** `bool first_run_work_may_start(double guest_load_1min, bool user_launch_pending, int64_t waited_ms);` (in `stream_dirty.hpp`) true when (`guest_load_1min` < 4.0 and no user launch is pending) or `waited_ms` ≥ 600000. The streamer reads the load with `sysctl -n vm.loadavg` every 15 s before each of those jobs, and runs them one after another, not together.

- [ ] **Step 1: Check the trace** from W2 Step 1: list the top guest processes over the first 15 min. Only WSMac-started work is in scope (the three jobs above, `post_setup_cleanup`). Spotlight (`mds*`) and other macOS work are recorded in `P5.md`, not changed.
- [ ] **Step 2: Failing test:**

```cpp
CHECK(first_run_work_may_start(2.0, false, 0));
CHECK(!first_run_work_may_start(24.0, false, 0));
CHECK(!first_run_work_may_start(2.0, true, 0));
CHECK(first_run_work_may_start(24.0, true, 600000));
```

- [ ] **Step 3: Run.** Expected: FAIL.
- [ ] **Step 4: Implement.** A user launch is pending from `POST /api/apps/launch` until that bundle's first presented frame or 120 s.
- [ ] **Step 5: Run** the test, then full ctest. Expected: PASS.
- [ ] **Step 6: Commit** `perf(stream): first-run guest work waits for a quiet guest (L-20)`.
- [ ] **Step 7: After (T2), run after W4 Step 5:** one full setup on the W4 commit, as in W2 Step 1 (this run is also W2 Step 8 and W4 Step 6): Terminal launch at ready + 60 s, and the 15 min trace. Acceptance: launch-to-first-frame beats W2 Step 1's value by more than 5 %, and app icons still appear in the Manager within 15 min of ready.

### Task W4: Re-launch an app that exits without a window (L-20)

**Files:** Modify `src/wsm-runtime/include/wsm/stream_dirty.hpp`, `src/wsm-runtime/src/window_streamer.cpp` (launch bookkeeping). Test: `tests/wsmac_stream_dirty_tests.cpp`.

**Interfaces:** `bool should_relaunch(int64_t requested_ms, int64_t now_ms, bool has_window, int attempts);` true when `!has_window`, `attempts == 0` and `now_ms - requested_ms >= 45000`. The streamer then runs the same `open -b <bundle>` once more and logs `relaunch <bundle>: no window after 45 s` to `logs\window-stream.log`. `open` on an app that still runs only activates it, so a slow app is not started twice.

- [ ] **Step 1: Failing test:**

```cpp
CHECK(!should_relaunch(0, 44999, false, 0));
CHECK(should_relaunch(0, 45000, false, 0));
CHECK(!should_relaunch(0, 90000, true, 0));
CHECK(!should_relaunch(0, 90000, false, 1));
```

- [ ] **Step 2: Run.** Expected: FAIL.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run** the test, then full ctest. Expected: PASS.
- [ ] **Step 5: Commit** `fix(stream): re-launch once when an app shows no window (L-20)`.
- [ ] **Step 6: T2 (opportunistic).** The cause of L-20 is unknown and it does not reproduce on demand. In the W3 Step 7 setup run, launch Calculator at ready + 30 s; record whether the relaunch line appears. L-20 stays open with "mitigated" unless the failure is seen and recovered.

---

### Task Z1: P5 verification (T2), report, PR

- [ ] **Step 1:** Clean build, full ctest.
- [ ] **Step 2: T2 regression** on the final commit: the P0 baseline checklist (setup is covered by the W3 Step 7 run; launch Calculator, TextEdit, Terminal; type, click, scroll, copy and paste both ways; close a window; Ctrl+C in `wsmac sleep 100`; `wsmac --quit`).
- [ ] **Step 3: Final run** of every H2 scenario, 3 times. `P5.md`: per task, the metric, before, after, verdict; the final-vs-baseline table; reverted tasks and why.
- [ ] **Step 4:** STATUS rows; L-12 resolved; L-20 updated; PR `phase/P5-performance` → `main` (owner merges).

Closes: TD-30, L-12. Partly: TD-27 (short-term items only; per-window capture stays long-term), L-20 (mitigated).

---

## Progress notes: beta.1 host-only pass (2026-12-10, `feature/beta1-p4p5-host`)

Per the post-alpha plan (section 4.3) the work starts from `main` (c24d37e), not from
`phase/P5-P6-plans`; S0's merges are not needed (P3, P1 and P0 are on `main`). Only steps that
need no VM were done. Every benchmark run needs an **exclusive host** (no build, no other agent,
no lane-2 VM): those are **T2 pending (exclusive)**. Lanes: lane 1 = WSMac product tests at 5 GB;
lane 2 = light CLI over ssh via `reims-ctl` at 3 to 4 GB.

| Task | State | Notes |
| --- | --- | --- |
| S0 | superseded | branch from `main` |
| Q1 | done T1 (895109d, f7f6e24) | `POST /api/quit` (API token; 501 when wsmacd has no quit callback), `wsmac --quit` waits up to 180 s for this install's `wsmacd.exe` (full-path check). It never starts the service it should stop ("WSMac is not running."). L-12 stays open until its T2 |
| H1 | done T1 (a84f44e) | `wsmac-bench.exe` (`src/wsmac-bench`, not packaged), `stats.hpp` with the plan's tests, `input_samples` on `/api/stream/latency`, `presented` per window on `/api/stream/windows` (own mutex, never taken before `mu_`), thread names (`wsmac-main`, `wsmac-supervise`, `wsmac-capture`, `wsmac-vnc`, `wsmac-dump`, `wsmac-input`, `wsmac-menubar`, `wsmac-watch`, `wsmac-setup-guard`, `wsmac-hide-poll`, `wsmac-winevent`), protocol in `docs/roadmap/reports/P5-bench/README.md` |
| H2, H3 | T2 pending (exclusive) | need H1's smoke first |
| F1, F2, F3, D1, D2 | todo | code changes judged by the gain rule against H2's baseline; not started, so the baseline is taken on unchanged code |
| W1 | done T1 (7a4409b) | `SleepLedger` (`sleep_ledger.hpp`), `pause_ms` records the caller's line (`std::source_location`), one `[sleeps]` line at the end of every setup or repair (ready, failed or cancelled) |
| W2 | todo | `wait_until` is host-only but the sites to change come from W2 Step 1's `[sleeps]` line (T2 setup run) |
| W3 | done T1 (9e24238, `feature/beta1-p4e3-p5w`) | `stream_dirty.hpp` (new; F2 adds to it later): `first_run_work_may_start`, `parse_loadavg`, `user_launch_pending` (a `pending_launches_` entry younger than 120 s; the window list drops it when a window shows, which stands in for "first presented frame"). `wait_for_quiet_guest` reads `sysctl -n vm.loadavg` every 15 s (not activity; no answer counts as busy) before prewarm, the post-setup cleanup and the system icons; cleanup and icons now run in one thread, one after the other; a wait of 15 s or more is logged to `window-stream.log` (`<job>: waited <n> s for a quiet guest`). Deviation: `tune_simulators` is not gated: it starts when the user's Simulator window shows and makes the guest lighter, so holding it on load would delay its own relief |
| W4 | done T1 (64048aa) | `should_relaunch`; `launch_app` starts a 45 s watcher for a request whose app had no window; it re-opens once with the same `gui_open_command` and logs `relaunch <app>: no window after 45 s` |
| Z1 | todo | |

### T2 pending: exact steps

1. **Q1 (lane 1, 5 min):** with WSMac and the VM running, `wsmac --quit`. Expect "Shutting macOS
   down and quitting WSMac...", then "WSMac has quit." within 180 s; no `wsmacd.exe`,
   `WsmacManager.exe` or this install's QEMU left (`tasklist`); the next VM start shows no disk
   check (clean shutdown). Then `wsmac --quit` again: "WSMac is not running.", exit 0. Then L-12
   moves to Resolved.
2. **H1 smoke (lane 1, 5 min, may share a quiet host):** copy `wsmac-bench.exe` next to the
   `wsmacd.exe` that runs (the dev build folder, not `dist`). `wsmac-bench api --count 20` and
   `wsmac-bench idle --seconds 10`. Expect every field set, QEMU CPU above 0,
   `qemu_visible_windows` 0, thread names in `threads_cpu_pct`.
3. **H2 baseline (exclusive host, about 2 h):** the README's "Running a baseline" on the alpha.2
   build, 3 rounds; results to `docs/roadmap/reports/P5-bench/`, table to `P5.md`.
4. **H3 (exclusive host):** plan Task H3 as written.
5. **W1 (any setup run, lane 1, whole host):** after the next full setup, `logs\provision.log`
   ends that setup with one `[sleeps]` line; `wsmac-bench setup-phases <log>` prints the phases.
   W2 Step 1 is that run.
6. **W3 and W4 (lane 1, exclusive host, one full Tahoe setup, about 1 h):** the "before" is W2
   Step 1's run, which must be taken on a build **without** 9e24238 and 64048aa (for example
   02be141), since W3 changes what it measures. The "after" is plan W3 Step 7 on the build with
   both: `wsmac --install --version tahoe --name bench --accept-license`, from "macOS is ready"
   `wsmac-bench trace --seconds 900 --interval 10`; at ready + 30 s launch Calculator (W4 Step 6),
   at ready + 60 s `wsmac-bench launch` Terminal (W3). Record: launch-to-first-frame against the
   before (gain > 5 %), app icons in the Manager within 15 min of ready, the `waited <n> s for a
   quiet guest` lines and any `relaunch <app>: no window after 45 s` line in
   `logs\window-stream.log`. Then `wsmac --unregister bench`. No gain: revert 9e24238 and say so in
   `P5.md`. L-20 stays open ("mitigated" at most) unless the failure is seen and recovered.
