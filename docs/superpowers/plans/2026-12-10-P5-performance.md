# P5 Performance on Linux: Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Make Quince measurably faster and cheaper at idle on the owner's laptop. First a repeatable benchmark harness and a recorded baseline. Then WSMac's P5 changes that beta.1 did not ship (fewer copies per frame, a quieter guest watcher, shorter setup waits), plus the Linux host questions WSMac never had: disk layout, cache and aio on a rotational HDD, golden-image overlays, and vCPU pinning on 8 threads. Every change ships with a before/after number, or it is reverted.

**Architecture:** WSMac's P5 is ported, not redesigned. The beta.1 import already carries WSMac P5's shipped code: Q1 (`POST /api/quit`, `wsmac --quit`), H1 (`stats.hpp`, the `presented` and `input_samples` diagnostics, thread names), W1 (sleep ledger), W3 (`first_run_work_may_start`) and W4 (`should_relaunch`). P1, P2 and P3 port the files that hold that code, so Quince P5 checks it is there (S0) and runs its T2 parts. New work:

- the Linux port of the bench driver `src/wsmac-bench/main.cpp` (Win32 calls become `/proc` and `/sys` reads);
- the WSMac P5 tasks still todo in beta.1 (H2, H3, F1, F2, F3, D2, W2, Z1);
- two Linux host tasks, K1 (disk) and K2 (CPU).

WSMac's D1 (drop the 400 ms window poll) has no Linux counterpart: QEMU runs with `-display none` and no Wayland or X11 in its environment (P1 I21), so there is no window to hide. Its `set_on_started` hook comes back only if K2 needs it. The Wayland window path and frame pacing belong to P3 and are **inputs** here, not tasks.

**Tech Stack:** C++20, GCC 13.3, CMake 3.28 with Ninja, nlohmann/json 3.12.0 (vendored), Linux `/proc` (`stat`, `task/*/stat`, `task/*/comm`, `io`, `status`, `smaps_rollup`, `diskstats`, `meminfo`, `cpuinfo`), `/sys` (`block/*/queue`, `class/drm`, `class/power_supply`, `devices/system/cpu`), `sched_setaffinity`, `posix_fadvise`, `qemu-img` from the reims QEMU build, `reims-ctl`, `powerprofilesctl`, bash with `jq`, `socat` and GNU `dd` (installed; dev scripts only). No Python (owner). Guest: macOS Tahoe 26 shell tools (`sysctl`, `top`, `vm_stat`, `ps`, `dd`, `cp`), run through `quince -e`.

**Spec:** [docs/superpowers/specs/2026-12-10-quince-design.md](../specs/2026-12-10-quince-design.md):

- section 3 (host facts: 8 threads, 46 GB, kernel 7.0);
- section 5.2 (keep `window_streamer`'s JXA watcher protocol; P3 owns the Wayland client);
- section 7 (phases; P5 follows WSMac's numbering);
- section 8 (method: T1/T2, STATUS, one commit per task).

**Source plan:** WSMac [2026-12-08-P5-performance.md](2026-12-08-P5-performance.md) (in the tree since the beta.1 import), and the shipped code on WSMac `origin/release/0.1.0-beta.1`: `a84f44e` (H1), `895109d` and `f7f6e24` (Q1), `7a4409b` (W1), `9e24238` (W3), `64048aa` (W4), and its `docs/roadmap/reports/P5-bench/README.md` (the protocol). Task IDs match WSMac's where the work matches; new tasks use K. The owner approved WSMac's releases and plans as Quince's own (2026-12-11): this plan ports them and does not re-brainstorm.

**Rulings it follows:** `.superpowers/sdd/plans-p1-p2/rulings-round5.md` (P5 owns `wsmac-bench` → `quince-bench`, moved out of P3; C++ throughout, no Python; the kernel-7.0 patches ship in P8 and the T2 env sets `QUINCE_REIMS_KERNEL_70=1`), `ruling-parallel-vms.md` (owner 2026-12-11: golden image plus qcow2 overlays, at most 3 VMs at once at 8 GB and 2-4 vCPU each, no parallel full-disk writes on the HDD) and `ruling-macos-versions.md` (benchmarks run on Tahoe, the only version with the reims Metal GPU; a Sequoia or Sonoma number is never compared with a Tahoe one).

## Inputs from earlier phases

P5 starts after P3 is merged. S0 checks every row against the code and records the result. A `missing` row becomes a step in the task named in the last column, and is never assumed.

| # | From | What P5 needs | If missing |
|---|---|---|---|
| P1-a | P1 C2 | `Provisioner::pause_ms(uint32_t ms, std::source_location)` feeding `SleepLedger` (beta.1 W1, `sleep_ledger.hpp`), and the `[sleeps] provisioner.cpp:<line> <s>s, ...` line at setup end | W2 Step 1 ports it (T1 test `wsmac_sleep_ledger_tests` already builds) |
| P1-b | P1 A5a/A5b | `POST /api/quit` with `WsmdContext::request_quit` set to `quinced`'s SIGTERM stop path; `/api/stream/*` routes registered when P3's streamer runs | H1 wires `request_quit` |
| P1-c | P1 V1 (I20, I21) | T2 root and env (`~/Working_2/.quince-dev/t2/...`, `QUINCE_REIMS_KERNEL_70=1`), QEMU `-display none`, no `WAYLAND_DISPLAY`/`DISPLAY` in QEMU's env, `AnonHugePages 0 kB` | blocker: STATUS `blocked (P1 V1)` |
| P2-a | P2 A2 | `quince --quit` (beta.1 `Verb::Quit`, help text with "on Linux"), `quince -e <argv>` | H1 adds the verb port in `cli_args.cpp`/`cli_control.cpp` |
| P3-a | P3 W2, W7 | `window_streamer` ported with the VNC capture path; `/api/stream/windows` entries with `bundle`, `presented` and `skipped`; `/api/stream/latency` with `input_to_frame_ms` and `input_samples` (beta.1 fields kept) | blocker |
| P3-b | P3 W1 | `WaylandHost`: one `xdg_toplevel` per Mac window, `wl_shm` buffers from a two-buffer `ShmRing` per surface (no pool per frame), a `SurfaceQueue` per surface (at most one commit waiting for its `wl_surface.frame` callback; a newer frame replaces the waiting one). Counters per window: `WindowSink::Stats{presented, skipped}` (`presented` = commits, `skipped` = frames replaced before commit), served by W2 | H1 adds the `skipped` field only (additive JSON); pacing itself stays P3's, and P5 only measures it |
| P3-c | P3 W1, W2 | `input_to_frame_ms` ends at the `wl_surface.commit` of the next changed frame (P3 uses no `wp_presentation`); `/api/stream/status` says `"latency_end":"commit"` | H1 records `commit` in `env.latency_end` |
| P3-d | P1 A5b, P3 W1, W2 | Long-lived threads named with `pthread_setname_np` (Linux limit: 15 bytes), as P3's Global Constraints list them: `wsmac-watch`, `wsmac-vnc`, `wsmac-capture`, `wsmac-input`, `wsmac-dump`, `wsmac-menubar`, `wsmac-setupgrd` (beta.1's `wsmac-setup-guard` is 17 bytes), `wsmac-wayland`; plus P1 A5b's `quinced` threads, kept from beta.1 `wsmd.cpp` (`wsmac-main`, `wsmac-supervise`; provided by P1 (task A5b)). `wsmac-hide-poll` and `wsmac-winevent` are Windows-only and gone | H1 fixes the names |
| P3-e | P3 W2 | `prewarm_apps`, `fetch_system_icons`, `tune_simulators` gated by `first_run_work_may_start` (W3) and the `should_relaunch` re-launch (W4), as in beta.1 `window_streamer.cpp`; the relaunch line `relaunch <bundle>: no window after 45 s` goes to `logs/window-stream.log` | blocker for W3/W4 T2 |
| P3-f | P3 M1 | `quince-manager` (C++, WebKitGTK 6) closes with its window; its "Quit Quince" stops `quinced` too (`POST /api/quit`), so benchmarks run with the Manager closed and nothing of it left | none needed |
| P3-g | P3 S0 | the porting-map rows `src/wsmac-bench/CMakeLists.txt` and `main.cpp` already moved from P3 to P5 | H1 moves them |
| G3 | P1 V1 Step 4b (I24; review r6 P5-M1) | Golden image `~/Working_2/.quince-dev/vms/golden/tahoe-<date>.qcow2` from Quince's own install (the `wsm` user, Quince's key, Remote Login on; not the P0 G3 gate disk), read-only, in the ledger, with `tahoe-<date>.guest/` and `tahoe-<date>.fw/` (the producing VM's `opencore.qcow2`, `OVMF_CODE.fd`, `OVMF_VARS.fd`; round 6 I2): a VM booted from it or a copy of it uses those firmware files | blocker for every T2 step |

## Global Constraints

- **Branch and worktree:** `phase/P5-performance` from `main` after P3 merged, in `~/Working_2/Quince-P5`, with ledger lines for the worktree (`clone`, remove: `git -C ~/Working_2/Quince worktree remove ~/Working_2/Quince-P5`) and `build/` (`build`, remove: `rm -rf ~/Working_2/Quince-P5/build`). Agents push only `phase/*` and `feature/*`. They never push `main`, tags or `upstream`, never force-push and never merge. The owner merges.
- **Build and test** (CLAUDE.md §13): `cmake -S . -B build -G Ninja && cmake --build build && ctest --test-dir build --output-on-failure`. Focused: `ctest --test-dir build -R '^<name>$' --output-on-failure`. Every task ends with the full suite green.
- **Commits** end with the repository's attribution trailer from the session instructions. Every perf commit body has the metric, the before and after medians, the noise band and the verdict.
- **Everything stays in `~/Working_2`.** Scratch goes in `~/Working_2/.quince-dev/tmp/p5/`. VM disks go in `~/Working_2/.quince-dev/vms/`. Never use `/tmp`, `~/.local`, `~/.config` or `~/.cache`. Every disk image, overlay, copy and download is one `LEDGER.tsv` line, written in the same step, with an exact `remove` command.
- **No new dependencies or tools.** No `fio`, `perf`, `sysstat`, `vmtouch` or apt package. Measurement uses `/proc`, `/sys`, `qemu-img`, `reims-ctl`, guest shell tools, and bash dev scripts using the installed `jq`, `socat` and GNU `dd`. No Python anywhere (owner, rulings round 5). No sudo: root-only knobs (`isolcpus`, I/O scheduler, `drop_caches`, KVM `halt_poll_ns`, THP sysfs) are recorded, never changed. A recommendation that needs one goes to `HUMAN-QUEUE.md`.
- **Kernel and THP:** the kernel stays 7.0 (owner; 7.0.0-44 with NVIDIA 580.196.07). Guest RAM stays on 4 KiB pages, because the L-001 kernel-7.0 workaround (`QUINCE_REIMS_KERNEL_70=1`) makes QEMU use `MADV_NOHUGEPAGE` and skip the huge-page collapse. Those patches ship as `packaging/patches/` files (P8 B1); the shipped `AppRun` sets the variable below 7.2 with no AMD GPU, and the T2 env sets it here. No task turns THP or hugetlbfs on, or measures it. Every result's `env` records `kernel`, `quince_reims_kernel_70` and QEMU's `smaps_rollup` `AnonHugePages`. A run where that value is not `0 kB` is discarded.
- **Host facts (record them; do not change them):** Dell Precision 7520, i7-7920HQ, 4 cores and 8 threads (cores 0-3 have sibling threads 4-7), 46 GB RAM, Intel HD 630 and Quadro M2200. The only disk is `sda`, WDC WD5000LPVT, a 5400 rpm rotational laptop HDD (`rotational=1`, scheduler `mq-deadline`), ext4 on `/dev/sda2`. Ubuntu 24.04 GNOME on Wayland.
- **Benchmark VM:** 4 vCPU and 8 GB (`/api/settings/resources`). Never changed for a benchmark, except K2's parallel runs, which use the ruling's 2-4 vCPU and 8 GB per VM. The VM's GPU is whatever the instance has (HD 630 unless H3 says otherwise), recorded per result. The guest desktop is a flat colour (no wallpaper), as in WSMac.
- **Benchmark disk:** H2 and every "before/after" run use a full standalone copy of the golden image, `~/Working_2/.quince-dev/vms/bench/bench-full.qcow2` (made once by `qemu-img convert`), because users run a full image, not an overlay. Overlays are what T2 uses: K1 measures them against the full copy.
- **Benchmark conditions (every run):**
  - The host is exclusive: no build, `cargo`, ctest, other agent's VM or second VM (except K2's parallel runs), and no file copy on `sda`.
  - Manager closed. GNOME session idle, with no other window animating.
  - AC online (`/sys/class/power_supply/AC*/online` = 1), the same `powerprofilesctl get` profile and CPU governor as the baseline.
  - The guest has settled: 1-minute load average under 1.5, or 10 min after boot, whichever comes first. The wait is recorded.
  - Thermal: `core_throttle_count` (sum over `/sys/devices/system/cpu/cpu*/thermal_throttle/`) must not grow during the run.
  - Page cache: "cold" runs call `posix_fadvise(POSIX_FADV_DONTNEED)` on every image in the VM's backing chain first. "Warm" runs do not.

  A run that breaks a condition is discarded and noted, never averaged in.
- **Gain rule (WSMac, unchanged).** Per metric, the baseline is 3 runs on the same build. Noise band = max(5 %, (highest run median − lowest run median) / middle run median). A change is a gain only if the median of 3 "after" runs beats the baseline median by more than the band, and no other metric of that scenario gets worse by more than its band. A change without a gain is reverted, and the report says so. Code: `wsmac::bench::noise_band`, `compare`.
- **Parallel VMs (ruling).** P5 benchmark steps never run beside another VM, because neighbours are noise. Only K2 Steps 5-6 run 2-3 VMs, on purpose. Steps that write a whole disk (`qemu-img convert`, a macOS install in W2) run alone, with no other VM and no other disk-heavy work. T1 tasks need no VM. Every T2 step below is marked **[T2]** and, when relevant, **[T2 alone]** or **[T2 parallel ok]**.
- **Result files:** `docs/roadmap/reports/P5-bench/<yyyy-mm-dd>-<task>-<before|after|baseline>-<n>.json` (a few KB each, committed). Summary tables go in `docs/roadmap/reports/P5.md`. Protocol: `docs/roadmap/reports/P5-bench/README.md`.
- **The bench tool is a development tool.** `quince-bench` is built by CMake into `build/bin`, never packaged (P8 owns packaging) and never installed. It sends the API token only to the `quinced` its root names (beta.1 rule).
- **Names:** internal names stay (`wsm::`, `src/wsmac-bench`, `wsmac::bench`, `tests/wsmac_*`). The binary is `quince-bench`; it runs `quince` from its own `bin` dir.
- **No history, no keys, no WSML:** no WSMac commits on the branch (upstream fixes by `git cherry-pick` only); no token, key or password in a result file, commit or log excerpt (the `env` block names paths and versions only); no WSM-Linux code (no licence). Files that exist only on WSMac `origin/release/0.1.0-beta.1` are marked **(beta.1 import)**.
- **Tests:** one executable per `tests/*_tests.cpp`, the file's `CHECK` style, registered before the single `set_tests_properties(...)` call in `tests/CMakeLists.txt` (P1 S0 sandbox).
- **Porting map and STATUS:** the commit that finishes a task appends `P5 done <ID>` to each row it ports, adds a `builds | P5 | new in P5 <ID>` row per new file, and keeps `scripts/porting-map-check.sh docs/quince-analysis/porting-map.md` at exit 0. Then the STATUS row is set to `done` with the hash.
- **Limitations** go under `### P5` in `docs/roadmap/limitation.md`, from L-501: L-501 no QEMU-window check on Wayland (D1); L-502 for HDD results that cannot carry over to an SSD (K1); then T2 findings.
- **Test tiers:** T1 is CTest on this host and on CI. T2 is the real VM. A result that reached only T1 is reported as "not verified on a real VM". Every benchmark run is T2.

## Review Focus

1. **A benchmark that measures the wrong process or thread.**
   - On Linux, a `comm` can hold spaces and parentheses (QEMU's `CPU 0/KVM`), and the QEMU of another root can run at the same time.
   - Expected: `/proc/<pid>/stat` is parsed from the **last** `)`. QEMU is found through this root's `<vm dir>/qemu.pid` and checked against `/proc/<pid>/exe`, never by process name.
   - Pinned in Task H1 (`proc_stat_comm_with_paren`, `qemu_pid_must_match_exe`).
2. **A latency or launch sample read twice, or the wrong window** (WSMac Review Focus 1 and 2, kept). Pinned in Task H1 (`launch_result_needs_matching_bundle`, `stale_latency_sample_rejected`, from beta.1 `wsmac_bench_tests`).
3. **`cache=none` (O_DIRECT) wins one VM and loses three.**
   - With writeback caching, the overlays of up to 3 VMs share the golden image's pages in the host page cache. O_DIRECT bypasses that cache, so every VM reads the golden image from the HDD again.
   - Expected: K1 recommends overlay settings only from runs that include K2's 3-VM boot, not from a single-VM number.
   - Pinned in Task K1 Step 7 (the recommendation names both numbers) and K2 Step 5 (3-VM boot with both cache settings).
4. **A QEMU option this build lacks.** `aio=io_uring` needs QEMU built with liburing, and `aio=native` needs `cache.direct=on`.
   - Expected: an unsupported combination is recorded as "not available", never shipped. A shipped `-set drive.disk.*` line is tested as a string, and QEMU accepted it on T2.
   - Pinned in Task K1 Step 2 (probe) and Step 8 (`qemu_extra_args_disk_tuning`).
5. **A shortened setup wait that fires early** (WSMac Review Focus 5). An event wait keeps the old sleep as its upper bound. Pinned in Task W2 (`event_wait_never_longer_than_sleep`).

---

## Order

S0 → H1 → H2 → H3 → K1 → K2 → F1 → F2 → F3 → D2 → W2 → Z1.

- F1 and F2 both edit `capture_loop`: run them one after the other.
- K1 and K2 are measure-first. Their code steps run only on a gain.
- W2's "after" setup run is the shared after-run for W2, W3 and W4 (WSMac's rule).
- T1 parts of F1, F2, D2 and W2 may be written while T2 waits; their T2 steps keep the order above.

---

### Task S0: Phase start, inputs check, shipped beta.1 P5 items

**Files:** `docs/roadmap/STATUS.md`, `docs/roadmap/reports/P5.md` (created, "Inputs" section)

- [ ] **Step 1: Branch** `phase/P5-performance` from `main` (P3 merged), worktree and ledger lines. `git merge-base HEAD upstream/main` fails (no WSMac history; review r6 X-M3).
- [ ] **Step 2: Check the inputs table.** For each row, find the symbol: `git grep -n "pause_ms\|SleepLedger\|request_quit\|Verb::Quit\|input_samples\|\"presented\"\|pthread_setname_np\|first_run_work_may_start\|should_relaunch\|wl_surface_frame\|skipped" -- src`. Record `present` or `missing` per row in `P5.md`. For each `missing`, add a STATUS row naming the task that now owns it (last column of the inputs table).
- [ ] **Step 3: Thread names.** Every literal passed to `pthread_setname_np` is ≤ 15 bytes (`git grep -n pthread_setname_np -- src`). A longer one is fixed in H1.
- [ ] **Step 4: Shipped beta.1 P5 items, T1.** `ctest -R 'wsmac_(bench|sleep_ledger|stream_dirty|wsmd_routes|cli_args|cli_control)_tests'` passes. Record WSMac's Q1, H1 (stats part), W1, W3 and W4 as "ported in P1/P2/P3, T1 done; T2 in H1 Step 7, W2 Step 8 and Z1". Add STATUS rows `P5 Q1`, `P5 W1`, `P5 W3` and `P5 W4` with that state.
- [ ] **Step 5: Disk and golden image facts.** Record in `P5.md`:
  - `lsblk -d -o NAME,ROTA,MODEL`;
  - `cat /sys/block/sda/queue/scheduler`;
  - `df -h ~/Working_2`;
  - the golden image path, size and `qemu-img info -U`;
  - `reims-ctl command quince-default` drive and device lines (today: `ide-hd` on AHCI `sata.3`, `rotation_rate=1`, the default writeback cache with `aio=threads`, and `-set drive.disk.detect-zeroes=on -set drive.disk.l2-cache-size=32M` from `wsmac_qemu_extra_args`);
  - whether `-name` carries `debug-threads=on` (today: no, so QEMU's threads are unnamed).
- [ ] **Step 6: Full build and ctest.** Expected: all pass.
- [ ] **Step 7: Commit** `chore(P5): phase start, inputs checked`.

### Task H1: Benchmark harness `quince-bench` on Linux

**Files:**
- Modify (beta.1 import): `src/wsmac-bench/CMakeLists.txt` (target `quince-bench`, links `quince-core` and `nlohmann_json`; no DXGI or psapi), `src/wsmac-bench/main.cpp` (Win32 → `/proc`, `/sys`)
- Create: `src/wsmac-bench/include/wsmac_bench/procfs.hpp`, `docs/roadmap/reports/P5-bench/README.md` (WSMac beta.1's protocol, with Linux values)
- Modify: `CMakeLists.txt` (`add_subdirectory(src/wsmac-bench)` if P0 left it out), `docs/quince-analysis/porting-map.md` (rows `src/wsmac-bench/CMakeLists.txt` and `main.cpp`: P3 S0 already moved them to P5; append `P5 done H1`, or move them here if P3 S0 did not)
- Modify, only for a `missing` S0 row: `src/wsm-runtime/src/window_streamer.cpp` (`skipped` counter, thread names), `src/wsm-runtime/src/wsmd.cpp` (`request_quit`, thread names), `src/wsmac-cli/src/cli_control.cpp` (`--quit` help: "Shut macOS down and quit Quince")
- Test: `tests/wsmac_bench_tests.cpp` (beta.1 import; extended)

**Interfaces:**
- Consumes: `wsm::api::request`, `read_api_token`, `resolve_wsm_root` (P1 I3-I5); `VmPaths` (P1 K1) for `<vm dir>/qemu.pid`; `stats.hpp` unchanged (`summarize`, `noise_band`, `compare`, `launch_ms`, `fresh_latency`, `setup_phase_seconds`).
- Produces (`procfs.hpp`, namespace `wsmac::bench`, header-only, pure):
  - `struct ProcStat { std::string comm; char state; uint64_t utime, stime; };` and `std::optional<ProcStat> parse_proc_stat(std::string_view line);`. The comm is between the first `(` and the **last** `)`. Fields 14 and 15 count from after that `)`.
  - `uint64_t parse_proc_io_write_bytes(std::istream&);` (`write_bytes:`), and `std::optional<uint64_t> parse_kb_field(std::istream&, std::string_view key);` (for `status`, `smaps_rollup` and `meminfo`: `VmRSS`, `RssAnon`, `AnonHugePages`, `MemTotal`).
  - `struct DiskStat { uint64_t sectors_read, sectors_written, io_ms; };` and `std::optional<DiskStat> parse_diskstats(std::istream&, std::string_view dev);`.
  - `double cpu_percent(uint64_t ticks_delta, double seconds, long clk_tck);` (percent of one core).
  - `bool qemu_pid_matches(std::string_view exe_link, std::string_view expected_qemu);` (true only on an exact path match; the ` (deleted)` suffix is false).
- Produces (scenarios: WSMac's table, kept, with Linux metrics; every scenario prints one JSON object, and `--out <file>` also writes it):

| Scenario | Linux metrics (in place of WSMac's Win32 ones) |
| --- | --- |
| `idle --seconds 120 [--window <bundle>]` | CPU % of one core for `quinced`, `quince-manager` (if running) and this root's QEMU, from `/proc/<pid>/stat`; per thread by `comm` from `/proc/<pid>/task/*/stat` (unnamed QEMU threads summed as `qemu-other`, and the 4 busiest listed by tid); `VmRSS`, `RssAnon`; `quinced` `write_bytes`; the host disk's `sectors_written` and `io_ms` delta (device of the VM disk, `stat` → `/sys/dev/block/<maj:min>`); guest load average, top 5 and `vm_stat` (unchanged). `qemu_visible_windows` becomes `qemu_headless`: true when QEMU's argv has `-display none` and its `environ` has no `WAYLAND_DISPLAY` or `DISPLAY` (L-501) |
| `frames --seconds 10` | Terminal fps (`presented` delta / s), `skipped` delta, `quinced` CPU ms per presented frame, QEMU CPU % |
| `keys --count 50` | unchanged (`input_to_frame_ms` of fresh samples; stale count) |
| `launch --app <id> --bundle <b> --proc <p> --runs 5 [--cold]` | unchanged; `--cold` adds the page-cache drop of the image chain before each run |
| `api --count 200` | unchanged |
| `trace --seconds 900 --interval 10` | unchanged |
| `setup-phases <provision.log>` | unchanged |
| `boot --runs 3` (new) | per run: `POST /api/vm/stop`, wait stopped, `--cold` drop, `POST /api/vm/start`, then ms until `/api/vm/status` `guest_connected` |
| `disk` (new) | in the guest, through `quince -e`: `dd if=/dev/urandom of=$HOME/qb.bin bs=1m count=1024 && sync` (MB/s; zeros are not used because `detect-zeroes=on` stores them as nothing); `cp -R /Applications/Safari.app $HOME/qb.app && sync` (s); host `sectors_written` and `io_ms`; VM disk file growth (`qemu-img info -U` `disk size` delta of the top image). It removes both files afterwards |

  Every result's `env` object has:
  - `label` (`git describe`), date, kernel (`uname -r`), CPU model, `MemTotal`;
  - GPUs (`/sys/class/drm/card*/device/{vendor,device}`), the VM GPU (`/api/settings/gpu`) and VM resources;
  - `power_profile` (`powerprofilesctl get`), `ac_online`, `governor`, `throttle_count`;
  - `session` (`XDG_SESSION_TYPE`), transport (`/api/stream/status`), `latency_end` (P3-c);
  - `quince_reims_kernel_70` (from `/proc/<quinced>/environ`) and `anon_huge_kb` (QEMU `smaps_rollup`);
  - the disk: device model, `rotational`, scheduler, `layout` (`full` or `overlay`, from `qemu-img info -U --backing-chain`), `cluster_size`, `extended_l2`, the drive and device options from QEMU's argv (controller, `cache.direct`, `aio`, `discard`);
  - `vcpu_affinity` (`Cpus_allowed_list` of QEMU's threads);
  - the settle wait and the guest load average at start.

  During a scenario the tool posts `/api/vm/keepalive` every 30 s.

- [ ] **Step 1: Failing tests** added to `wsmac_bench_tests` (the beta.1 checks stay):

```cpp
auto s = parse_proc_stat("4242 (CPU 0/KVM) S 1 2 3 4 5 6 7 8 9 10 120 30 0 0");
CHECK(s && s->comm == "CPU 0/KVM" && s->utime == 120 && s->stime == 30);
auto p = parse_proc_stat("7 (a) b) R 1 2 3 4 5 6 7 8 9 10 5 6 0 0");   // proc_stat_comm_with_paren
CHECK(p && p->comm == "a) b" && p->state == 'R' && p->utime == 5);
CHECK(!parse_proc_stat("garbage"));
std::istringstream io("rchar: 1\nwrite_bytes: 4096\n"); CHECK(parse_proc_io_write_bytes(io) == 4096);
std::istringstream sm("Rss: 100 kB\nAnonHugePages:        0 kB\n");
CHECK(*parse_kb_field(sm, "AnonHugePages") == 0);
std::istringstream ds("   8       0 sda 10 0 800 5 20 0 1600 7 0 30 12\n");
auto d = parse_diskstats(ds, "sda"); CHECK(d && d->sectors_read == 800 && d->sectors_written == 1600 && d->io_ms == 30);
CHECK(cpu_percent(100, 1.0, 100) == 100.0);
CHECK(qemu_pid_matches("/w/bin/qemu-system-x86_64", "/w/bin/qemu-system-x86_64"));   // qemu_pid_must_match_exe
CHECK(!qemu_pid_matches("/w/bin/qemu-system-x86_64 (deleted)", "/w/bin/qemu-system-x86_64"));
CHECK(!qemu_pid_matches("/usr/bin/qemu-system-x86_64", "/w/bin/qemu-system-x86_64"));
```

- [ ] **Step 2: Run.** `cmake --build build`. Expected: FAIL, `wsmac_bench/procfs.hpp: No such file or directory`.
- [ ] **Step 3: Implement** `procfs.hpp`, then port `main.cpp` per Interfaces. Remove every Win32, DXGI and psapi call; the Global Constraints gate grep of P1 applies to `main.cpp`. Then fix any `missing` S0 rows listed under Files.
- [ ] **Step 4: Run** the test, then full ctest. Expected: PASS.
- [ ] **Step 5: README.** Port WSMac beta.1's `P5-bench/README.md`:
  - Linux conditions (the Global Constraints list);
  - the new `boot` and `disk` scenarios;
  - the state names, read from `prov_state_name` in `provisioner.cpp`;
  - the thread names;
  - "QEMU's threads are unnamed (no `debug-threads=on`); vCPU threads are found through K2's script";
  - how to copy `quince-bench` beside another root's `quince` (never into a release folder).
- [ ] **Step 6: Commit** `feat(bench): quince-bench on Linux (/proc, /sys), boot and disk scenarios`.
- [ ] **Step 7: Smoke [T2 alone, 10 min].** VM on `bench-full.qcow2` (made in H2 Step 1; if H2 has not run yet, an overlay is fine for a smoke).
  - `quince-bench api --count 20`, `idle --seconds 10` and `disk`. Expected: every `env` field is set, QEMU CPU is not zero, `qemu_headless` is true and `anon_huge_kb` is 0.
  - Then `quince --quit` with the VM running. Expected: exit 0 within 180 s, and no QEMU of this root left (WSMac's Q1 T2).

### Task H2: Baseline [T2 alone]

**Files:** `docs/roadmap/reports/P5-bench/*-H2-baseline-*.json`, `docs/roadmap/reports/P5.md`

- [ ] **Step 1: Full benchmark disk (alone, full-disk write).**
  - With no VM running: `qemu-img convert -p -O qcow2 <golden> ~/Working_2/.quince-dev/vms/bench/bench-full.qcow2`. Record the wall time and MB/s: this is the HDD's sequential copy number for K1.
  - Ledger line (`vm`, remove `rm -f ...bench-full.qcow2`).
  - With the VM stopped, rename the T2 VM's `disk.qcow2` to `disk.qcow2.orig` (ledger) and hard-link `bench-full.qcow2` in its place.
- [ ] **Step 2: Prepare.** Build at the H1 commit. `quince --quit`, start `quinced` (P1 V1 Step 3 line), start the VM, add Calculator, TextEdit and Terminal with `add-builtin` if missing (note their registry ids).
- [ ] **Step 3: Each scenario 3 times**, with `quince --quit` and a fresh VM start between rounds:
  - `idle --seconds 120`;
  - `idle --seconds 120 --window com.apple.calculator`;
  - `frames --seconds 10`;
  - `keys --count 50`;
  - `launch` ×5 each for Calculator, TextEdit and Terminal (warm);
  - `launch --cold --runs 1` for Terminal as the first launch after each VM start;
  - `boot --runs 1`;
  - `disk`;
  - `api --count 200`.
- [ ] **Step 4: Setup baseline.** `setup-phases` on the newest complete setup in `logs/provision.log` (P1 V1's install). If there is none, mark it "pending W2 Step 1".
- [ ] **Step 5: Report.** `P5.md` gets the baseline table (metric, median, p95, noise band) and the `env` block. Expected: every metric has 3 runs, or a written reason.
- [ ] **Step 6: Commit** `docs(P5): baseline measurements`.

### Task H3: GPU placement [T2 alone, measurement only; only if G4 passed]

On this PRIME laptop, GNOME draws on the HD 630. A VM on the HD 630 shares it with the desktop; a VM on the M2200 does not.

- [ ] **Step 1:** If the NVIDIA plan's G4 is not `pass`, record "H3 skipped: M2200 not usable (G4)" and commit only that.
- [ ] **Step 2:** With the VM stopped, switch its GPU (P1 K4 `gpu_choice`; `reims-ctl set --gpu`), then repeat H2 Step 3's `idle --window`, `frames` and `keys` 3 times. Record `nvidia-smi --query-gpu=power.draw,temperature.gpu --format=csv` at the start and end of each run (battery and thermal cost on a laptop).
- [ ] **Step 3:** Apply the gain rule. A gain on `frames` or `keys` without an `idle` or thermal regression becomes a HUMAN-QUEUE entry proposing the default GPU order (numbers, recommendation). No code change in P5. Restore the original GPU.
- [ ] **Step 4: Commit** `docs(P5): GPU placement measurements`.

---

## M5.4 (Linux): host disk and CPU

### Task K1: Disk layout, cache and aio on the HDD; overlays against a full disk

The VM disk is a qcow2 file on a 5400 rpm HDD. T2 VMs will run from overlays over one golden image (ruling). This task measures what that costs, picks the cache and aio settings for the product and for T2 overlays, and quantifies what an SSD would change.

**Files:**
- Create: `scripts/bench-disk-chain.sh` (dev script, never packaged: makes the layouts below under `vms/bench/`, prints ledger lines, drops the page cache of a chain with `dd if=<image> iflag=nocache count=0 status=none` per file (GNU dd calls `posix_fadvise(POSIX_FADV_DONTNEED)` on the whole file), removes its files with `--clean`)
- Modify, only on a gain: `src/wsm-runtime/include/wsm/runtime_sockets.hpp` (`wsmac_qemu_extra_args`), and, only if the controller wins, `src/wsm-runtime/include/wsm/reims_args.hpp`, `src/wsm-runtime/src/reims_args.cpp` and `src/wsm-runtime/src/provisioner.cpp` (create step)
- Test, only on a gain: `tests/wsmac_runtime_sockets_tests.cpp`, `tests/wsmac_reims_args_tests.cpp`

**Interfaces:**
- Consumes: `quince-bench boot`, `disk` and `launch --cold` (H1); H2's baseline (layout `full`, AHCI, writeback, threads).
- Produces (only on a gain):
  - `wsmac_qemu_extra_args(socket_dir)` gains `-set drive.disk.cache.direct=<on|off>` and/or `-set drive.disk.aio=<threads|native|io_uring>` and/or `-set drive.disk.discard=unmap`, after its existing `detect-zeroes` and `l2-cache-size` lines.
  - `std::string set_disk_controller(const VmPaths& vm, std::string_view controller);` → the `reims-ctl set <vm> --disk-controller <ahci|virtio|nvme>` argv string, run by the provisioner at VM creation only (an installed VM keeps its controller).
- Produces (always): the "Overlay settings for T2 VMs" section of `P5.md`: the `qemu-img create` options and the `-set` lines the ruling should use, plus a one-line proposal for the controller to add to `ruling-parallel-vms.md`. The controller edits the ruling; this task does not.

**Layouts and settings measured** (every row: `boot --runs 3 --cold`, `launch --cold` for Terminal ×3, `disk` ×3, and the top image's growth):

| Row | Layout | Drive settings |
|---|---|---|
| L0 | `full`: `bench-full.qcow2` (H2) | default (writeback, `aio=threads`), AHCI |
| L1 | `overlay`: `qemu-img create -f qcow2 -F qcow2 -b <golden> ov-default.qcow2` (64 KiB clusters, the ruling's command) | default, AHCI |
| L2 | `overlay`: same, with `-o cluster_size=128k,extended_l2=on` (sub-cluster allocation: a 4 KiB guest write copies 4 KiB from the backing file, not 64 KiB) | default, AHCI |
| C1-C4 | the better of L1/L2, and L0 | C1 `cache.direct=off,aio=io_uring`; C2 `cache.direct=on,aio=threads`; C3 `cache.direct=on,aio=native`; C4 `cache.direct=on,aio=io_uring` |
| T1 | the best layout and cache row | `discard=unmap` added (macOS trims because the device reports `rotation_rate=1`; QEMU's default `discard=ignore` drops the TRIMs, so images only grow) |
| D1-D2 | the best row so far | controller `virtio` (`virtio-blk-pci`, slot 6), then `nvme` (`reims-ctl set --disk-controller`) |

- [ ] **Step 1: Script.** Write `scripts/bench-disk-chain.sh` with `make <L1|L2> <golden> <out>`, `drop <image>` (fadvise over `qemu-img info -U --backing-chain` files) and `--clean`. Register CTest `bench_disk_chain_syntax` (`bash -n`) and `bench_disk_chain_dry` (with `QUINCE_BENCH_DRY=1` it prints the exact `qemu-img create` line for L2 and makes nothing; the test greps `cluster_size=128k,extended_l2=on`). Run: FAIL before the script exists, PASS after. Commit `test(bench): disk-chain helper for K1`.
- [ ] **Step 2: Probe [T2, no VM needed].** For each C-row option set and for `discard=unmap`, run the reims QEMU with `-machine none -nodefaults -drive if=none,id=d,file=<ov>,format=qcow2,<opts> -qmp stdio` and the input `{"execute":"qmp_capabilities"}{"execute":"query-named-block-nodes"}{"execute":"quit"}`. Record "available" (the node shows the options, including on the backing node) or the error ("not available", for example no liburing). Unavailable rows are skipped and named in the report; P8 is told if io_uring is missing from the release build.
- [ ] **Step 3: Layout rows [T2 alone].** L0, L1, L2: 3 rounds each, with a fresh overlay per round (`make`, run, `--clean`). The overlay files are ledgered. Settings go in through a local, uncommitted edit of `wsmac_qemu_extra_args` in a scratch worktree build under `~/Working_2/.quince-dev/tmp/p5/build-k1` (ledgered), so no product code changes before the decision.
- [ ] **Step 4: Cache and aio rows [T2 alone].** C1-C4 on the better overlay layout and on L0. Record the effective options of the backing node too (from Step 2's probe on the same chain): with `cache.direct=on` the golden image is read with O_DIRECT and leaves the host page cache.
- [ ] **Step 5: TRIM and controller rows [T2 alone].** T1, then D1 and D2. For D1 and D2, record whether macOS boots from the existing installed system on that controller (OpenCore finds the APFS volume); a row that does not boot is recorded and skipped.
- [ ] **Step 6: HDD share and SSD estimate.** From L0's `launch --cold` and `boot` runs: the share of wall time the host disk was busy (`io_ms` delta / wall ms), and sectors read. Write the HUMAN-QUEUE entry "SSD for the VM disks (owner's suggestion)": the measured disk-busy share of a cold boot, a cold launch and H2 Step 1's copy, so the owner sees what an SSD can save at most. This is an estimate: it is marked as such and is L-502. Also record, without changing it, the scheduler (`mq-deadline`) and that `bfq` or `none` need root.
- [ ] **Step 7: Recommend.** Write in `P5.md`:
  - the table of every row against L0, by the gain rule;
  - **product** (full images): the winning settings, or "keep defaults";
  - **T2 overlays**: the `qemu-img create` options and `-set` lines, chosen only together with K2 Step 6's 3-VM boot numbers (Review Focus 3);
  - the one-line proposal for `ruling-parallel-vms.md`.
- [ ] **Step 8 (only on a product gain): Failing test.** In `wsmac_runtime_sockets_tests`, `qemu_extra_args_disk_tuning`: `wsmac_qemu_extra_args("/run/q")` contains exactly the chosen `-set drive.disk.<key>=<value>` substrings, after `l2-cache-size=32M`. If the controller won, also add `set_disk_controller_args` to `wsmac_reims_args_tests`: `set_disk_controller(vm, "virtio")` names `--disk-controller virtio` and the VM name. Run: FAIL.
- [ ] **Step 9 (only on a gain): Implement** per Interfaces, then run the test and full ctest. Expected: PASS.
- [ ] **Step 10 (only on a gain): After [T2 alone].** 3 runs of H2's `boot`, `launch --cold`, `disk`, `idle` and `keys` on the commit. Acceptance: the gain holds, and no other scenario regresses beyond its band.
- [ ] **Step 11: Commit** `perf(vm): disk cache and aio settings measured on HDD (K1)` with the numbers, or `docs(P5): disk layout and overlay cost measured, defaults kept`. Clean every overlay (`--clean`) and record the ledger removals.

### Task K2: vCPU pinning and parallel VMs on 4 cores / 8 threads

**Files:**
- Create: `scripts/bench-vcpu-pin.sh` (dev script: reads vCPU thread ids with QMP `query-cpus-fast` over the VM's QMP socket, found by reims-ctl's rule as P1 K1's `qmp_socket_path` states it (round 6 I1; reims-ctl `vm.rs:1021-1043`): `<vm dir>/qmp.sock` when that path is under 100 bytes, else `$XDG_RUNTIME_DIR/reims-ctl/<name>.qmp` when that is at most 103 bytes, else the script stops with "hashed QMP path: use quince-debug"; through `socat - UNIX-CONNECT:<socket>` and `jq -r '.return[]."thread-id"'`, then pins them with `taskset -p -c`; `--show` prints the current affinity)
- Modify, only on a gain: `src/wsm-runtime/include/wsm/runtime_host.hpp`, `src/wsm-runtime/src/runtime_host.cpp`, `src/wsm-runtime/src/wsmd.cpp`, `src/wsm-runtime/include/wsm/wsmac_config.hpp` (key `[runtime] pinVcpus`), new `src/wsm-runtime/include/wsm/vcpu_pin.hpp`
- Test, only on a gain: `tests/wsmac_vcpu_pin_tests.cpp`

**Interfaces (only on a gain):**
- `void RuntimeHost::set_on_started(std::function<void()> f);`: WSMac D1's interface. It is called once after each successful VM start or resume, on the starting thread, after `reims-ctl` returned.
- `std::vector<int> vcpu_cpu_plan(int vcpus, int cores, int threads_per_core, int slot);`: one host CPU per vCPU. It uses the first thread of each core (`0..cores-1`) for slot 0, then the sibling threads (`cores..2*cores-1`) for slot 1. It wraps when `vcpus` exceeds the threads in the slot, and is empty when `vcpus <= 0`.
- `bool pin_threads(const std::vector<pid_t>& tids, const std::vector<int>& cpus);`: `sched_setaffinity` per thread, with tid *i* on `cpus[i % cpus.size()]`. False on any error, which is logged; it never throws.
- `quinced` gets the vCPU tids from QMP `query-cpus-fast` over a short-lived connection to `RuntimeHost::qmp_socket()` (P1 C1: `active_vm(root).qmp_sock()`, i.e. P1 K1's `qmp_socket_path`, reims-ctl's rule; never a fixed `<vm dir>` join; `qmp_unix`, P1 K3), held only for that query; `reims-ctl` uses the same socket only to stop the VM.

- [ ] **Step 1: Script.** Write `scripts/bench-vcpu-pin.sh`. CTest `bench_vcpu_pin_syntax` (`bash -n`). Commit `test(bench): vCPU pin helper for K2`.
- [ ] **Step 2: Unpinned baseline.** H2's numbers (4 vCPU, unpinned) are the before for the single-VM rows.
- [ ] **Step 3: Single VM, pinned [T2 alone].** 3 runs each of `idle --window`, `frames`, `keys` and `launch` with the 4 vCPUs pinned:
  - P1 to `0-3` (one thread per core; the siblings stay free for QEMU's I/O threads, `quinced` and GNOME);
  - P2 to `0,4,1,5` (two cores with both threads).

  Record per-vCPU CPU % in `idle` (by tid from the script).
- [ ] **Step 4: Decide single VM.** By the gain rule against H2. Record the verdict. No code yet.
- [ ] **Step 5: Parallel boot [T2 parallel ok, overlays only, no other disk work].** With K1's recommended overlay layout, start 1, then 2, then 3 VMs from fresh overlays of the golden image at the same moment: 8 GB and 2 vCPU each, SSH ports from 54222-54321, one per VM; `quince` instances if P4 landed, else `reims-ctl` VMs built by P1 V1 Step 4b's lane recipe: their own `vm.toml` copies (name, MAC and `ssh_port` changed), the golden's `.fw/` firmware copied per VM (own `OVMF_VARS.fd`, round 6 I2) and each registered in its registry (round 6 I9), with distinct names (`p5-1`, `p5-2`, `p5-3`), so their QMP fallback paths never collide (round 6 I1). Measure ms until each answers `ssh -p <port> true`. Run it twice: with K1's cache choice for overlays, and with the other `cache.direct` value (Review Focus 3). Keep ≥ 12 GB free (`MemAvailable`); a run that drops below is stopped and recorded.
- [ ] **Step 6: Neighbour cost [T2 parallel ok].** The bench VM (4 vCPU, `bench-full`) runs `launch` ×5 for Terminal and `keys` with 0, 1 and 2 idle overlay neighbours (2 vCPU each), unpinned, and then with disjoint pinning (bench VM on `0-3`, neighbours on `4-5` and `6-7`). Record the medians.
- [ ] **Step 7: Report.** In `P5.md`:
  - boot time for N = 1, 2 and 3 VMs and both cache settings;
  - neighbour cost;
  - the recommendation for the ruling: how many VMs are worth it on the HDD, and whether to pin.
- [ ] **Step 8 (only if Step 4 or 6 shows a gain): Failing test** `wsmac_vcpu_pin_tests`:

```cpp
CHECK((vcpu_cpu_plan(4, 4, 2, 0) == std::vector<int>{0, 1, 2, 3}));
CHECK((vcpu_cpu_plan(2, 4, 2, 1) == std::vector<int>{4, 5}));
CHECK((vcpu_cpu_plan(6, 4, 2, 0) == std::vector<int>{0, 1, 2, 3, 0, 1}));
CHECK(vcpu_cpu_plan(0, 4, 2, 0).empty());
CHECK(!pin_threads({999999}, {0}));                        // no such thread: false, no throw
// on_started: RuntimeHost on fake_reims_ctl: one successful start → callback count 1; failed start (fake exit 1) → unchanged
```

  Run: FAIL (missing header).
- [ ] **Step 9 (only on a gain): Implement** per Interfaces. `pinVcpus` defaults to the measured winner. `quinced` pins once per start through `set_on_started`, using the host topology from `/sys/devices/system/cpu/cpu*/topology/core_id`. Run the test and full ctest: PASS.
- [ ] **Step 10 (only on a gain): After [T2 alone]** as Step 3 on the commit, plus `--show` proves the affinity after a VM restart.
- [ ] **Step 11: Commit** `perf(vm): pin vCPUs to one thread per core (K2)` with the numbers, or `docs(P5): vCPU pinning and parallel VMs measured, not adopted`.

---

## M5.1: Frame path (TD-27 short term)

The Linux frame path has the same shape as WSMac's VNC path: VNC rects go into `fb_`, each window is cropped into `o.px`, and then the copy that P3 makes into the window's `wl_shm` buffer. The second full copy (`frames_by_win_[wid].px = o.px`) and the crop of windows QEMU did not change are still in the code P3 ported.

### Task F1: No second full copy per frame

**Files:** Modify `src/wsm-runtime/include/wsm/window_streamer.hpp` (`Frame`, `frames_by_win_`), `src/wsm-runtime/src/window_streamer.cpp` (`capture_loop`, `hit_caption`, `debug_dump_frame`).

**Interfaces:** WSMac F1's, unchanged. `frames_by_win_` is removed. The per-window last frame becomes the member `std::map<uint32_t, Frame> last_frames_`, guarded by `frame_mu_`. `capture_loop` moves `o.px` into it and reuses the previous buffer with `std::swap`. `hit_caption` and `debug_dump_frame` read `last_frames_` under `frame_mu_`.

- [ ] **Step 1: Check.** If P3's port already crops straight into the `wl_shm` buffer and keeps no second copy (no `frames_by_win_`, or no whole-frame assignment), record "F1 done by P3" with the line reference, and go to Step 5 with no code change.
- [ ] **Step 2: Implement.** Hold `frame_mu_` only for the move/swap, never during the crop or the `wl_shm` copy.
- [ ] **Step 3: Full ctest.** Expected: PASS.
- [ ] **Step 4: After [T2 alone].** 3 runs of `frames` and `idle --window`. Then `POST /api/stream/dump` for the Terminal window writes a BMP that opens and shows the window, and dragging a popup's title bar still works (`hit_caption`). Acceptance: `quinced` CPU ms per frame shows a gain; fps and `idle` show no regression.
- [ ] **Step 5: Commit** `perf(stream): one copy per frame, not two (TD-27)` with the numbers, or `docs(P5): F1 measured, no gain, reverted` (or `done by P3`).

### Task F2: Skip windows outside QEMU's dirty area

**Files:** Modify `src/wsm-runtime/include/wsm/stream_dirty.hpp` (beta.1 import; WSMac's F2 named this header, and beta.1 created it for W3/W4), `src/wsm-runtime/src/window_streamer.cpp` (`capture_loop`). Test: `tests/wsmac_stream_dirty_tests.cpp` (beta.1 import; extended).

**Interfaces:** WSMac F2's: `struct PxRect { int x0, y0, x1, y1; };` (half-open) and `bool window_needs_crop(PxRect window_with_shadow, PxRect dirty, bool geometry_changed, bool stack_changed, bool redo);`, namespace `wsm::runtime`, added beside the W3/W4 rules. It is used on the VNC path only.

- [ ] **Step 1: Failing test:** WSMac F2's seven `CHECK`s, verbatim (disjoint, overlapping, touching half-open, empty dirty rect, and each of the three flags).
- [ ] **Step 2: Run.** Expected: FAIL (`window_needs_crop` not declared).
- [ ] **Step 3: Implement** `window_needs_crop` and call it in `capture_loop` before a window is cropped. The rectangle includes `sh_side`/`sh_below`. `geometry_changed` = differs from `prev_geom`; `stack_changed` = not `settled`; `redo` = in `redo`. A skipped window commits nothing to its surface (P3-b pacing is unchanged).
- [ ] **Step 4: Run** the test, then full ctest. Expected: PASS.
- [ ] **Step 5: After [T2 alone].** 3 runs of `frames` (Calculator stays static beside Terminal) and `idle --window`. Manual check: a menu opened over Calculator, then closed, leaves no stale pixels on the Wayland window. Acceptance: CPU ms per frame beats F1's after.
- [ ] **Step 6: Commit** `perf(stream): crop only windows QEMU changed (TD-27)`.

### Task F3: Screendump PPM round trip (measure, then decide)

On Linux, the screendump path (`dump_loop`, `setup_assistant_loop`) writes PPM files. On this HDD those writes cost more than on WSMac's SSD, unless they land on tmpfs.

- [ ] **Step 1: Measure.** From H2: `transport` in `env`, `quinced` `write_bytes` in `idle` and `frames`, and the PPM path the streamer uses (`git grep -n "\.ppm" -- src`). Also run `idle --seconds 120` during a Setup Assistant screen in W2's setup (record only).
- [ ] **Step 2: Decide.**
  - Transport `vnc`, `write_bytes` under 1 MB per 120 s, and PPM files already under `$XDG_RUNTIME_DIR/quince` (tmpfs): no gain is available. Record that and skip Steps 3-5.
  - PPM files on the data root (`sda`): move them to `runtime_socket_dir()/dump/` (tmpfs, `0700`), using the same path helper as P1 E4. This is the only change.
- [ ] **Step 3 (conditional): Failing test** in `wsmac_runtime_sockets_tests`: `screendump_path_on_runtime_dir`, where the dump path helper returns a path under `runtime_socket_dir()`.
- [ ] **Step 4 (conditional): Implement**, then run ctest.
- [ ] **Step 5 (conditional): After [T2, during W2's setup run].** `write_bytes` during Setup Assistant is lower, and the setup guard still clicks through one Setup Assistant.
- [ ] **Step 6: Commit** `docs(P5): screendump path measured, kept` or `perf(stream): screendumps on tmpfs, not the HDD`.

## M5.2: Idle cost (TD-30)

**WSMac D1 (400 ms window poll): no task.** The poll hid QEMU's Win32 window. On Linux, QEMU runs with `-display none` and without a display in its environment (P1 I21), so there is nothing to hide, and no portable way to list another client's Wayland windows. H1's `qemu_headless` field replaces `qemu_visible_windows`, and Z1 checks it. L-501 records the gap.

### Task D2: Quieter guest window watcher

**Files:** Modify `src/wsm-runtime/src/window_streamer.cpp` (`kWindowScript`). Test: `tests/wsmac_stream_dirty_tests.cpp`.

**Interfaces:** WSMac D2's, unchanged (guest-side, platform-neutral). The script keeps `delay(0.05)` while the window list changed within the last 2 s, and `delay(0.25)` otherwise. The pasteboard check is time-based (300 ms since the last one, `Date.now()`). The `W`/`K`/`C`/`A` output lines stay.

- [ ] **Step 1: Failing test** `watcher_backs_off`: `kWindowScript` contains `delay(0.25)`, `Date.now()` and `delay(0.05)`.
- [ ] **Step 2: Run.** Expected: FAIL.
- [ ] **Step 3: Implement** per Interfaces.
- [ ] **Step 4: Run** the test, then full ctest. Expected: PASS.
- [ ] **Step 5: After [T2 alone].** 3 runs of `idle --window com.apple.calculator` (guest top 5: the `osascript` line, and the load average) and `launch` ×5 for Calculator and Terminal. Acceptance: guest `osascript` CPU shows a gain; the launch median is not worse than baseline by more than its band plus 250 ms; text copied in a guest app pastes into GNOME Text Editor within 1 s (manual check; `wl-clipboard` is not a prerequisite, P3 W5).
- [ ] **Step 6: Commit** `perf(stream): guest window watcher backs off when idle`.

## M5.3: Setup time and launch after setup

WSMac's W1 (sleep ledger), W3 (quiet-guest wait) and W4 (re-launch) shipped in beta.1 and arrive through P1 C2 and P3 (S0 checked them). Their T2 runs are below.

### Task W2: Event waits for the measured slow sleeps (T2)

**Files:** Modify `src/wsm-runtime/src/provisioner.cpp` (only the call sites chosen in Step 2). Test: `tests/wsmac_sleep_ledger_tests.cpp` (`event_wait_never_longer_than_sleep`).

**Interfaces:** `bool Provisioner::wait_until(std::function<bool()> done, uint32_t max_ms, uint32_t poll_ms = 500, std::source_location at = std::source_location::current()) const;`. It polls `done` every `poll_ms` through `pause_ms` (so the ledger and cancel still work), returns true as soon as `done` is true, and returns false after `max_ms`. `max_ms` is the fixed sleep it replaces.

- [ ] **Step 1: Before [T2 alone, full-disk write: no other VM, no other disk work].**
  - One full Tahoe setup of a fresh VM `bench-setup` (`quince --install --version tahoe --name bench-setup --accept-license`; the owner accepts Apple's license as in P1 V1 Step 4; it reuses the downloaded Tahoe online installer that P1 V1 Step 3 linked into the root's installers dir with its `.sha256` sidecar (P1 K5, round 6 C2: `--installer`, the VM network on), so macOS itself downloads from Apple during the install (about 19.7 GB, the Tahoe profile's `download_bytes`, into the guest disk, not stored as an installer). Without that link, K5 falls back to `--macos tahoe --offline`, a 13-20 GB offline image written to the HDD first: then ≥ 100 GB must be free. With it, ≥ 80 GB free on `~/Working_2`; else HUMAN-QUEUE; review r6 P5-M2).
  - Keep `provision.log`, run `setup-phases` on it and record the `[sleeps]` line.
  - From "macOS is ready": `trace --seconds 900 --interval 10`, and at ready + 60 s `launch --runs 1` for Terminal (W3's before).
  - If W1's `[sleeps]` line is missing (S0 row P1-a), port it first (T1 test `wsmac_sleep_ledger_tests` builds) and redo this step.
  - Then `quince --unregister bench-setup` (disk removed; ledger lines for the VM and its removal).
- [ ] **Step 2: Choose.** From the `[sleeps]` line, take each call site with ≥ 60 s in total that waits for something observable (QMP `query-status`, a Setup Assistant template match, SSH answering, a file appearing). Skip waits right before typing into Recovery (WSMac L-18, L-19: dropped keystrokes). Write the list and the signal for each into `P5.md` before editing.
- [ ] **Step 3: Failing test** `event_wait_never_longer_than_sleep` (WSMac's): `done` true on the 3rd poll returns true after about `2 * poll_ms`; `done` always false returns false after `max_ms` (±1 poll); cancel set returns false at once. Test-sized `poll_ms` = 10.
- [ ] **Step 4: Run.** Expected: FAIL (no `wait_until`).
- [ ] **Step 5: Implement** `wait_until` and change each chosen site.
- [ ] **Step 6: Run** the test, then full ctest. Expected: PASS.
- [ ] **Step 7: Commit** `perf(setup): event waits for the slow fixed sleeps`.
- [ ] **Step 8: After [T2 alone, full-disk write].** One full setup of a fresh `bench-setup` on this commit, as in Step 1. This one run serves W2, W3 and W4:
  - **W2:** total setup time and each changed state beat Step 1 by more than 5 % (one run each, so the band is fixed at 5 %), and setup reaches "macOS is ready" with no retry.
  - **W3:** Terminal launch at ready + 60 s beats Step 1's by more than 5 %, and app icons appear in the Manager within 15 min of ready.
  - **W4 (opportunistic):** launch Calculator at ready + 30 s, and record whether `relaunch <bundle>: no window after 45 s` appears in `logs/window-stream.log`.

  Record before and after per state in `P5.md`. On no W2 gain, revert Step 7's commit. Unregister the VM afterwards (ledger).

---

### Task Z1: P5 verification [T2 alone], report, PR

**Files:** `docs/roadmap/reports/P5.md`, `docs/roadmap/STATUS.md`, `docs/roadmap/limitation.md`, `docs/roadmap/HUMAN-QUEUE.md`, `CHANGELOG.md`, `docs/quince-analysis/porting-map.md`

- [ ] **Step 1:** Clean build and full ctest. `grep -E '\| port \| P5 \|' docs/quince-analysis/porting-map.md | grep -vc 'P5 done'` prints `0`.
- [ ] **Step 2: T2 regression** on the final commit:
  - launch Calculator, TextEdit and Terminal as Wayland windows;
  - type, click and scroll;
  - copy and paste both ways between TextEdit and GNOME Text Editor;
  - close a window;
  - Ctrl+C in `quince sleep 100`;
  - `quince --quit` (exit 0; no QEMU of this root left);
  - `qemu_headless` true and `anon_huge_kb` 0 in a fresh `idle` result.
- [ ] **Step 3: Final run** of every H2 scenario, 3 times. `P5.md` gets:
  - per task, the metric, before, after and verdict;
  - the final-against-baseline table;
  - reverted tasks and why;
  - K1's recommendation;
  - K2's parallel-VM table;
  - the SSD estimate.
- [ ] **Step 4: Records.**
  - STATUS rows, including `P5 Q1`, `W1`, `W3` and `W4` with their T2 results.
  - L-501 and L-502, and any T2 findings from L-503.
  - HUMAN-QUEUE entries: SSD (K1 Step 6), the GPU order (H3, if any) and the ruling proposal (K1 Step 7, for the controller).
  - CHANGELOG `Unreleased`: only the adopted changes.
  - Restore the T2 VM's `disk.qcow2.orig`, and remove `bench-full.qcow2` only when the owner no longer needs it (ledger `remove` line kept).
- [ ] **Step 5: PR.** Build the PR body in `~/Working_2/.quince-dev/tmp/p5-pr-body.md`: the report, a blank line, then the attribution line from the session instructions. Run `gh pr create --base main --head phase/P5-performance --title "P5: performance on Linux" --body-file ~/Working_2/.quince-dev/tmp/p5-pr-body.md`. Do not merge.

Closes WSMac TD-30 for Linux (no poll exists; L-501 records the check that replaced it). Partly closes TD-27 (short-term items only), and L-20 if W4's line is seen and recovered (otherwise "mitigated").

## WSMac P5 items and their Quince home

| WSMac | Quince |
|---|---|
| S0 | S0 (phase start, input check) |
| Q1 | ported by P1 A5a / P2 A2 from the beta.1 import; T2 in H1 Step 7 |
| H1 | `stats.hpp` builds; `main.cpp` ported in H1; diagnostics ported by P3 (input P3-a, P3-d) |
| H2, H3 | H2, H3 (H3 only if G4 passed) |
| F1, F2, F3 | F1, F2, F3 (F3 decides on tmpfs) |
| D1 | none: no QEMU window on Linux (L-501). `set_on_started` returns in K2 only on a gain |
| D2 | D2 |
| W1, W3, W4 | ported by P1 C2 / P3 from the beta.1 import; T2 in W2 Step 8 |
| W2 | W2 |
| Z1 | Z1 |
| (new) | K1 disk and overlays on the HDD; K2 vCPU pinning and parallel VMs |

## Porting-map coverage (rows P5 owns)

| Task | Rows |
|---|---|
| H1 | (beta.1 import) `src/wsmac-bench/CMakeLists.txt`, `src/wsmac-bench/main.cpp` (P3 S0 moved them from P3 to P5; `port`, `P5 done H1`); a new `builds`/P5 row for `src/wsmac-bench/include/wsmac_bench/procfs.hpp` (the README is a doc, outside the map) |
| H1 | `src/wsmac-bench/include/wsmac_bench/stats.hpp`, `tests/wsmac_bench_tests.cpp` (beta.1 import): `builds`/P0, extended in place, no phase change |
| K1 | new `builds`/P5 row `scripts/bench-disk-chain.sh` |
| K2 | new `builds`/P5 row `scripts/bench-vcpu-pin.sh`; on a gain, `src/wsm-runtime/include/wsm/vcpu_pin.hpp` and `tests/wsmac_vcpu_pin_tests.cpp` |
| F2, D2 | `src/wsm-runtime/include/wsm/stream_dirty.hpp`, `tests/wsmac_stream_dirty_tests.cpp` (beta.1 import, `builds`/P0): extended in place |

Every other file P5 touches (`window_streamer.*`, `provisioner.cpp`, `runtime_sockets.hpp`, `runtime_host.*`) is owned by the phase that ported it; P5 changes code only on a measured gain. Z1 Step 1's grep `\| port \| P5 \|` must show only rows with `P5 done`.

## Self-review (plan round 5, 2026-12-11)

1. **Rulings.** P5 owns `quince-bench` (Architecture, H1, coverage; P3 S0 moves the rows first, H1 falls back to moving them). No Python: the two dev scripts use `dd iflag=nocache` and `socat` + `jq`; Z1 and D2 no longer use `wl-paste`/`wl-copy` (not a prerequisite). Kernel wording follows P8's shipped patches. Benchmarks are Tahoe-only (ruling-macos-versions).
2. **P3 inputs match P3's text.** P3-a/b/c: P3 W1 (`ShmRing`, `SurfaceQueue`, `WindowSink::Stats{presented, skipped}`, commit as the latency end) and W2 (`/api/stream/windows` fields, `latency_end`). P3-d: P3's Global Constraints list of thread names, `wsmac-setupgrd` included. P3-e: P3 W2 Step 3. P3-f: P3 M1 (C++ Manager, Quit Quince). P1's `wsmac-main`/`wsmac-supervise` names are provided by P1 (A5b).
3. **Step scan and types.** Unchanged tasks keep their signatures; `procfs.hpp` names match H1's test block.
4. **Review Focus.** Unchanged; the five items still have owning tests.
5. **Proportion.** Edits were in place; no task added.

## Self-review (plan round 6, 2026-12-11; re-run after the round 6 fixes)

1. **Rulings.** Round 6 touches P5 in three places: K2's script and `quinced` find the QMP socket by reims-ctl's rule through P1 K1's `qmp_socket_path` (VM dir under 100 bytes, else `$XDG_RUNTIME_DIR/reims-ctl/<name>.qmp`), never a fixed VM-dir join (I1); K2's parallel `reims-ctl` VMs use P1's lane recipe with per-VM `.fw/` copies, registration and distinct names (I1, I2, I9); W2's setup reuses the Tahoe online installer through P1 K5, with the offline fallback's space need stated (C2, P5-M2). Input G3 now names P1 V1 Step 4b's golden (P5-M1). S0 checks no WSMac history (X-M3).
2. **Inputs match their sources.** P1-a to P1-c, P2-a and P3-a to P3-g are unchanged and still match P1, P2 and P3; G3 matches P1's I24 (`.guest/`, `.fw/`).
3. **Step scan and types.** `RuntimeHost::qmp_socket()` is P1 C1's name; `vcpu_cpu_plan`/`pin_threads` signatures unchanged.
4. **Review Focus.** Unchanged; the five items still have owning tests.
5. **Proportion.** Edits were in place; no task added.
