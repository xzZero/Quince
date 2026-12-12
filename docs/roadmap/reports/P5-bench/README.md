# P5 benchmark protocol (quince-bench)

`quince-bench` is a development tool (P5 H1; Linux port of WSMac beta.1's `wsmac-bench`, source
`src/wsmac-bench`). CMake builds it into the build folder's `bin/` beside `quinced` and `quince`; it
is never packaged or installed (P8 owns packaging). It sends the API token only to the `quinced`
beside it (`wsm::api::request` checks the listener's `/proc/<pid>/exe`), and runs guest commands
through the `quince` beside it. To measure another root's install, copy `quince-bench` into that
install's `bin/` next to its `quince` and `quinced` (a dev build folder; never into a release folder
or an AppImage).

## Conditions for every run (from the P5 plan's Global Constraints)

- **Exclusive host.** No build, `cargo`, ctest, other agent's VM or second VM (except K2's
  parallel runs), and no file copy on `sda`. Builds and VM tests share 8 threads and one 5400 rpm
  HDD: any of them skews every number.
- Manager closed, with nothing of it left running. GNOME session idle, with no other
  window animating.
- AC online (`/sys/class/power_supply/AC*/online` = 1), the same `powerprofilesctl get` profile and
  CPU governor as the baseline (both recorded in `env`).
- The guest settled: 1-minute load average under 1.5, or 10 minutes after boot, whichever comes
  first. Pass the wait with `--settle <seconds>`; the start load average is recorded.
- Thermal: `throttle_count` (sum of `/sys/devices/system/cpu/cpu*/thermal_throttle/core_throttle_count`)
  must not grow during the run: compare `env.throttle_count` of the run with the next one.
- Kernel and THP: `env.kernel`, `env.quince_reims_kernel_70` (from `quinced`'s environ) and
  `env.anon_huge_kb` (QEMU `smaps_rollup` `AnonHugePages`) are recorded. A run where
  `anon_huge_kb` is not 0 is discarded.
- Page cache: "cold" runs (`--cold`) call `posix_fadvise(POSIX_FADV_DONTNEED)` on every image of the
  VM disk's backing chain first; "warm" runs do not.
- VM resources as `/api/settings/resources` says (4 vCPU, 8 GB); never changed for a benchmark,
  except K2's parallel runs (2-4 vCPU, 8 GB per VM). The guest desktop stays a flat colour.
- Benchmarks run on Tahoe only (the reims Metal GPU); a Sequoia or Sonoma number is never compared.
- A run that breaks a condition is discarded and noted, never averaged in.

## Gain rule

For each metric the baseline is 3 runs of the scenario on the same build. Noise band =
max(5 %, (highest run median − lowest run median) / middle run median). A change is a gain only
if the median of the "after" runs beats the baseline median by more than the band, and no other
metric of the same scenario gets worse by more than its band. A change without a gain is
reverted and the report says so. (`stats.hpp`: `noise_band`, `compare`.) Owner cut (2026-12-12):
after-runs are 2; the H2 baseline keeps 3.

## Scenarios

All print one JSON object; `--out <file>` also writes it; `--label <text>` sets `env.label` (default:
`git describe --always --dirty` of the source tree). During a scenario the tool posts
`/api/vm/keepalive` every 30 s.

Every result has an `env` block (paths and versions only, never the token): `label`, `date`,
`kernel` (`uname -r`), `cpu` (model name), `mem_total_kb`, `gpus` (`/sys/class/drm/card*/device/{vendor,device}`),
`vm_gpu` (`/api/settings/gpu`), `vm_resources`, `power_profile`, `ac_online`, `governor`,
`throttle_count`, `session` (`XDG_SESSION_TYPE`), `stream`, `transport`, `latency_end`,
`quince_reims_kernel_70`, `anon_huge_kb`, `pids`, `disk` (device, model, `rotational`, scheduler,
`layout` `full` or `overlay` from `qemu-img info -U --backing-chain`, `cluster_size`, `extended_l2`,
`controller`, `cache.direct`, `aio`, `discard` and the disk's QEMU argv options), `vcpu_affinity`
(`Cpus_allowed_list` per QEMU thread), `settle_wait_s` and `guest_load_1min_start`.

Processes are found by file, never by name: `quinced` and `quince-manager` as the files beside the
tool, QEMU through this root's `<vm dir>/qemu.pid`, kept only when `/proc/<pid>/exe` is this root's
QEMU binary (a `(deleted)` binary does not match). `/proc/<pid>/stat` is parsed from the last `)`
(QEMU's thread comms hold spaces and slashes).

| Command | What it does | Metrics |
| --- | --- | --- |
| `idle --seconds 120 [--window com.apple.calculator]` | Optional app opened, no input | CPU % of one core for `quinced`, `quince-manager` (if running) and this root's QEMU (`/proc/<pid>/stat`); per thread by `comm` (`/proc/<pid>/task/*/stat`); QEMU's unnamed threads summed as `qemu-other`, the 4 busiest by tid; `VmRSS`, `RssAnon`; `quinced` `write_bytes`; host disk `sectors_written` and `io_ms` delta; guest load average, top 5 (`top -l 2`), `vm_stat`; `qemu_headless` |
| `frames --seconds 10` | Opens Calculator, then a Terminal printing numbers forever | Terminal fps (`presented` delta / s), `skipped` delta, `quinced` CPU ms per presented frame, QEMU CPU % |
| `pixels [--reps 50]` (offline: no VM, no API, no `env`) | Crops synthetic windows (2880x1800, 1600x1000, 641x479) out of a 2880x1800 frame, as the capture loop does | ms per crop (`n`, `p50`, ...) for `memcpy` (floor), `two_pass` (before F3), `fused` (`crop_opaque_bgra`, VNC) and `rgb` (screendump) |
| `keys --count 50` | TextEdit with an empty file; per key: latency, `POST /api/stream/key a`, 300 ms, latency | `input_to_frame_ms` of fresh samples only; stale count |
| `launch --app <id> --bundle <bundle> --proc <name> --runs 5 [--cold]` | Quits the app, waits until its window is gone, 5 s, (cold: drops the image chain's cache), launches, polls windows every 20 ms | launch-to-first-frame (its own window's first presented frame), timeouts (120 s) |
| `api --count 200` | `GET /api/health` and `GET /api/vm/status` alternately | round trip per path |
| `trace --seconds 900 --interval 10` | Guest load average and top 5 every interval | time series |
| `setup-phases <provision.log>` | Offline; parses the last setup in the log | seconds per state, total |
| `boot --runs 3 [--cold]` | Per run: `POST /api/vm/stop` (job), wait for `stopped`, (cold: cache drop), `POST /api/vm/start` | ms from the start request until `/api/vm/status` says `guest_connected` |
| `disk` | In the guest through `quince -e`: `dd if=/dev/urandom of=$HOME/qb.bin bs=1m count=1024 && sync`, then `cp -R /Applications/Safari.app $HOME/qb.app && sync`; removes both afterwards | dd MB/s (1024 MB / wall time incl. `sync` and the `quince -e` round trip) and dd's own line, cp seconds, host `sectors_written` and `io_ms` delta, growth of the top image (`qemu-img info -U` `actual-size`) |

`disk` writes random data, not zeros: `detect-zeroes=on` stores zeros as nothing.

`qemu_headless` is true when QEMU's argv has `-display none` and its environ has no
`WAYLAND_DISPLAY` or `DISPLAY` (L-501: on Wayland there is no QEMU window to count, so this replaces
WSMac's `qemu_visible_windows`).

Setup states (`prov_state_name` in `provisioner.cpp`): preparing, downloading, creating, booting,
disk, copying, installing, first_boot, finishing, ready, failed. A setup also ends with one
`[sleeps] provisioner.cpp:<line> <seconds>s, ...` line (top 10 fixed waits, W1).

`input_to_frame_ms` runs from the key's queue time in `quinced` to the `wl_surface.commit` of the
next changed frame (`/api/stream/status` `"latency_end":"commit"`; P3 uses no `wp_presentation`). It
leaves out the compositor (about one display refresh) and can be shortened by an unrelated frame
(TextEdit's caret blink); the 300 ms gap and 50 keys keep that visible in the spread.

## quinced diagnostics the harness reads

- `/api/stream/latency`: `input_samples` (count of stored `input_to_frame_ms` values).
- `/api/stream/windows`: each entry's `presented` (commits) and `skipped` (frames replaced before a
  commit).
- Thread names (`pthread_setname_np`, at most 15 bytes): `wsmac-supervise`, `wsmac-appsync`, `wsmac-watch`,
  `wsmac-capture`, `wsmac-menubar`, `wsmac-dump`, `wsmac-vnc`, `wsmac-input`, `wsmac-setupgrd`,
  `wsmac-wayland`. `quinced`'s main thread is not renamed (that would rename the process for
  `ps`, `pgrep` and the journal): the bench reports the thread whose tid is the pid as `main`. Other
  threads carry the name of the thread that created them. WSMac's
  `wsmac-hide-poll` and `wsmac-winevent` are Windows-only and gone.
- QEMU's threads are unnamed (no `debug-threads=on`); vCPU threads are found through K2's script.

## Files

Results: `docs/roadmap/reports/P5-bench/<yyyy-mm-dd>-<task>-<before|after|baseline>-<n>.json`.
Summary tables: `docs/roadmap/reports/P5.md`.

## Running a baseline (H2, T2, exclusive host)

1. Build at the commit to measure (`nice -n 19`, then wait for the host to go quiet). `quince --quit`,
   start Quince, start the VM on `~/Working_2/.quince-dev/vms/bench/bench-full.qcow2`, add
   Calculator, TextEdit and Terminal with `add-builtin` if missing (note their registry ids).
2. Each scenario 3 times, with `quince --quit` and a fresh VM start between rounds:
   `idle --seconds 120`, `idle --seconds 120 --window com.apple.calculator`, `frames --seconds 10`,
   `keys --count 50`, `launch` x5 each for Calculator, TextEdit and Terminal (warm), `api --count 200`,
   `boot --runs 3`, `disk`; plus a cold Terminal launch as the first launch after each VM start.
3. `setup-phases` on the newest complete setup in `logs/provision.log`.

## K1 disk rows (combined VM session, 2 runs per row)

`scripts/bench-disk-chain.sh` (dev only). Per row, on a quiet host:

1. Layout. L0: the VM on `vms/bench/bench-full.qcow2`. L1: `bench-disk-chain.sh make L1 <golden> vms/bench/ov-L1.qcow2`
   (append the printed line to `LEDGER.tsv`), the VM on that overlay; afterwards `--clean vms/bench`.
2. Cache. Default: no `[runtime] diskCache` line. C2: `[runtime] diskCache = direct` in the T2 root's
   `quince.conf`, then a VM start (applied at the next start). `bench-disk-chain.sh probe <disk>` first, on the
   same chain, records which sets this QEMU accepts.
3. `TERMINAL_APP_ID=<id> EXPECT_CACHE_DIRECT=<off|on> bench-disk-chain.sh row <L0|L1|C2> <dir>`: `boot --runs 2 --cold`,
   `launch --cold --runs 2` (Terminal), `disk` x2. A result whose `env.disk."cache.direct"` is not the
   expected value is reported `DISCARD` and the script exits 1.
