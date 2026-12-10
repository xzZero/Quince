# P5 benchmark protocol (wsmac-bench)

`wsmac-bench.exe` is a development tool (P5 H1). CMake builds it into the build folder's
`bin\Release` beside `wsmacd.exe`; it is never packaged. It sends the API token only to the
`wsmacd.exe` beside it, so to measure an install, copy `wsmac-bench.exe` next to that install's
`wsmacd.exe` (never into the owner's `dist` folder without the owner's yes).

## Conditions for every run (from the P5 plan's Global Constraints)

- **Exclusive host.** No build, `cargo`, test run or other agent's VM work (L-18; CPU load skews
  every number). No lane-2 VM. One VM only.
- Manager window closed. Host on AC power, the same Windows power plan as the baseline (the result
  records `powercfg /getactivescheme`).
- The guest settled: 1-minute load average under 1.5, or 10 minutes after boot, whichever comes
  first. Pass the wait with `--settle <seconds>`; the start load average is recorded.
- VM resources as `/api/settings/resources` says (4 vCPUs, 5 GB on the owner's PC); never changed
  for a benchmark. The guest desktop stays a flat colour (no wallpaper).
- A run that breaks a condition is discarded and noted, never averaged in.

## Gain rule

For each metric the baseline is 3 runs of the scenario on the same build. Noise band =
max(5 %, (highest run median − lowest run median) / middle run median). A change is a gain only
if the median of 3 "after" runs beats the baseline median by more than the band, and no other
metric of the same scenario gets worse by more than its band. A change without a gain is
reverted and the report says so. (`stats.hpp`: `noise_band`, `compare`.)

## Scenarios

All print one JSON object; `--out <file>` also writes it; `--label <git describe>` goes into
`env.label`. Every result has an `env` block: date, CPU, RAM, DXGI adapters, the VM GPU
(`/api/settings/gpu`), VM resources, power plan, stream status (transport), settle wait and the
guest load average at the start. During a scenario the tool posts `/api/vm/keepalive` every 30 s.

| Command | What it does | Metrics |
| --- | --- | --- |
| `idle --seconds 120 [--window com.apple.calculator]` | Optional app opened, no input | CPU % of one core for `wsmacd.exe`, `WsmacManager.exe` (if running) and this install's QEMU; wsmacd per thread by name; working set, private bytes; wsmacd write bytes; guest load average, top 5 (`top -l 2`), `vm_stat`; `qemu_visible_windows` |
| `frames --seconds 10` | Opens Calculator, then a Terminal printing numbers forever | Terminal fps (`presented` delta / s), wsmacd CPU ms per presented frame, QEMU CPU % |
| `keys --count 50` | TextEdit with an empty file; per key: latency, `POST /api/stream/key a`, 300 ms, latency | `input_to_frame_ms` of fresh samples only; stale count |
| `launch --app <id> --bundle <bundle> --proc <name> --runs 5` | Quits the app, waits until its window is gone, 5 s, launches, polls windows every 20 ms | launch-to-first-frame (its own window's first presented frame), timeouts (120 s) |
| `api --count 200` | `GET /api/health` and `GET /api/vm/status` alternately | round trip per path |
| `trace --seconds 900 --interval 10` | Guest load average and top 5 every interval | time series |
| `setup-phases <provision.log>` | Offline; parses the last setup in the log | seconds per state, total |

Setup states (`prov_state_name` in `provisioner.cpp`): preparing, downloading, creating, booting,
disk, copying, installing, first_boot, finishing, ready, failed. Since P5 W1 a setup also ends
with one `[sleeps] provisioner.cpp:<line> <seconds>s, ...` line (top 10 fixed waits).

`input_to_frame_ms` runs from the key's queue time in wsmacd to the compositor present of the next
changed frame. It leaves out the Windows compositor (about one display refresh) and can be
shortened by an unrelated frame (TextEdit's caret blink); the 300 ms gap and 50 keys keep that
visible in the spread. WSM's own "key to visible pixels" (31 ms median, `docs/PERFORMANCE.md`) is a
different measure and is not compared.

## wsmacd diagnostics the harness reads (P5 H1)

- `/api/stream/latency`: `input_samples` (count of stored `input_to_frame_ms` values).
- `/api/stream/windows`: each entry's `presented` (frames presented for that window).
- Thread names (`SetThreadDescription`): `wsmac-main`, `wsmac-supervise`, `wsmac-capture`,
  `wsmac-vnc`, `wsmac-dump`, `wsmac-input`, `wsmac-menubar`, `wsmac-watch`, `wsmac-setup-guard`,
  `wsmac-hide-poll`, `wsmac-winevent`. Other threads are summed as `unnamed`.

## Files

Results: `docs/roadmap/reports/P5-bench/<yyyy-mm-dd>-<task>-<before|after|baseline>-<n>.json`.
Summary tables: `docs/roadmap/reports/P5.md`.

## Running a baseline (H2, T2, exclusive host)

1. Build Release at the commit to measure. `wsmac --quit`, start WSMac, start the VM, add
   Calculator, TextEdit and Terminal with `add-builtin` if missing (note their registry ids).
2. Each scenario 3 times, with `wsmac --quit` and a fresh VM start between rounds:
   `idle --seconds 120`, `idle --seconds 120 --window com.apple.calculator`, `frames --seconds 10`,
   `keys --count 50`, `launch` x5 each for Calculator, TextEdit and Terminal (warm), `api --count 200`;
   plus a cold Terminal launch as the first launch after each VM start.
3. `setup-phases` on the newest complete setup in `logs\provision.log`.
