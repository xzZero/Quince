# Dynamic VM resources: Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task by task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** From Settings, the user can move WSMac's storage to another folder or drive, grow a macOS disk, and change memory and CPU without reinstalling. Each change says when it applies, and WSMac can do the restart with the user's consent. No change can damage a running disk or expose the storage through a share.

**Architecture:** The plan has these parts:

- A crash-safe, journaled `StorageMove` (copy, SHA-256 verify, switch the junctions, start check, cleanup).
- `RuntimeHost::grow_disk` (offline `qemu-img resize`), plus a guest `resizeContainer` step at the next login.
- A restart option on the resources route, with a commit-memory check before start.
- Progress and cancel in `JobRunner`.

Every mutating route is a `serial_job` (one lane with VM start and stop and with setup). Design and evidence: [the spec](../specs/2026-12-08-dynamic-resources-design.md).

**Tech Stack:** C++20, CMake ≥ 3.25, MSVC (VS 2022 Build Tools), nlohmann/json, Win32 (junctions, `CopyFile`-free chunked copy, BCrypt SHA-256, `GetVolumeInformationW`, `GlobalMemoryStatusEx`), bundled `qemu-img.exe`, macOS `diskutil`/`plutil` over the existing ssh channel.

**Baseline:** `origin/feature/settings-fda` `efa53ca`. The names below were read there. Locate code by symbol:

- `select_runtime_storage`, `runtime_storage_path`, `junction` (`runtime_storage.cpp`)
- `RuntimeHost::{compact, shutdown, set_resources, resources, pid, vm_dir, current}`
- `serial_job`, `as_job`, `busy_response`, routes `/api/settings/resources`, `/api/setup/storage`, `/api/vm/compact` (`wsmd_routes.cpp`)
- `JobRunner` (`job_runner.hpp`)
- `VmPaths`, `running_instance`, `one_vm_message` (`vm_paths.hpp`)
- `share_protected_paths`, `load_shares` (`share_policy.*`)
- `qcow2_virtual_size` (`vm_toml.hpp`)
- `sha256_handle` (`updater.hpp`)
- `guest_exec` (`window_streamer.hpp`)
- `fake_reims_ctl.cpp`, `wsm_runtime_storage_tests.cpp`, `wsmac-pick-disk-tests.sh` (`tests/`)

**Owner decisions (2026-12-08, spec section 7):** whole storage on fixed drives only; the old copy is deleted only on the user's button; the disk cap is `resources.maxDiskSize` (default 2T), with the 80 % and overcommit warnings; no backup; **no live probes** (P1 to P3 are dropped). The Manager UI pages (Storage, Resources) belong to the UI agent, on the API in spec section 8. This plan does not edit `src/wsm-manager/*`.

**Task order:** S0, J1, M1, M2, M3, M4, D1, D2, R1, C1, then T2: V1, V2, V3; then Z1. M1 to M4 edit `storage_move.*` and `runtime_storage.cpp`. D1 and R1 both edit `runtime_host.cpp`, so run them one after the other.

## Global Constraints

- Branch `feature/dynamic-resources`, worktree `H:\Coding\WSMac-resources`. Push only `feature/*`. Never push `main` or tags, and never force-push. The owner merges.
- Tools: CMake from `H:/Tools/CMake/bin`. Add no new dependency.
- **Build gently:** a Sonoma install may be running on the VM, and it is CPU-sensitive. Run one build at a time with `cmake --build build/dev --config Release --target <t> -- -m:1 -p:CL_MPCount=1`. Do not touch the VM or `dist`.
- New tests: one executable per area, `wsmac_<area>_tests`, P1's `CHECK` style, registered in `tests/CMakeLists.txt`. Bash guest-script tests follow `wsmac-pick-disk-tests.sh`.
- Tiers: **T1** runs on the host only, with temp folders, the fake reims-ctl and a fake qemu-img. **T2** needs the real VM on the owner's PC, one VM at a time, host idle (L-18), and a **throwaway test instance**, never the owner's default instance. A result that only reached T1 is reported as "not verified on a real VM".
- **Never point any test at the real storage** (`storage-path.txt`, `H:\WSMac-share` or the default instance's folder). T1 tests use `GetTempPath`-based roots only.
- **Deletion rule (L-13):** every delete in this feature uses a walker that never follows reparse points and deletes only paths listed in the journal. `std::filesystem::remove_all` on a storage path is forbidden.
- **Share rule:** the storage folder (old, new, or partial) is never under, equal to, or above a share root, and stays in `share_protected_paths` while a move journal exists.
- UI copy: short, plain English, sentence case, as `setup.js`.

## Review Focus

1. **A crash in each move state** resumes or rolls back without losing either copy. Pinned in M2 (`resume_from_each_state`).
2. **Cleanup through a junction:** a junction planted in the old copy must not lead the delete outside it. Pinned in M3 (`cleanup_never_follows_links`).
3. **A resize while QEMU runs** must be refused, even when the route's check raced a start. Pinned in D1 (`grow_refused_while_running`, check under `mu_`).
4. **A shrink request** must be refused before qemu-img runs. Pinned in D1.
5. **A memory restart that cannot start** must come back on the old values. Pinned in R1 (`restart_rolls_back_on_start_failure`).

---

### Task S0: Phase start

- [ ] `git status` is clean on `feature/dynamic-resources`. Record the baseline: run the full ctest and note the pass count.
- [ ] Read the spec sections 2 and 5. Confirm the symbols listed under **Baseline** still exist. If any moved, update this plan first.

### Task J1: JobRunner progress and cancel (T1)

**Files:** `src/wsm-runtime/include/wsm/job_runner.hpp`, `src/wsm-runtime/src/job_runner.cpp`, `wsmd_routes.cpp` (`/api/jobs/cancel`), new `tests/wsmac_job_runner_tests.cpp`.

- [ ] Tests first:
  - `progress_is_reported`: status shows `percent` and `stage`.
  - `cancel_sets_flag`: a cancellable job sees `cancelled()`.
  - `cancel_refused_when_not_cancellable`: 409.
  - `old_jobs_unchanged`: existing `Work` jobs keep the same status JSON.
- [ ] Run them and see them fail.
- [ ] Implement the `start` overload taking `std::function<json(JobControl&)>`, and the route.
- [ ] Run the full ctest. Commit `feat(jobs): progress and cancel for long jobs`.

### Task M1: storage move: checks and copy with hash (T1)

**Files:** new `src/wsm-runtime/{include/wsm,src}/storage_move.{hpp,cpp}`; `runtime_storage.cpp` (move `junction()` and the path checks into shared helpers, with no change in behaviour); new `tests/wsmac_storage_move_tests.cpp`.

- [ ] Tests first, each in a temp root with fake `vms\a\disk.qcow2` (random bytes), `installers\x.img`, a `qmp.sock` placeholder (a reparse point if the test can make one, else a file matched by name), `qemu.pid`, and a junction inside `vms`:
  - `refuses_running_vm`: `qemu.pid` holds this test's own pid, so the move is refused with `one_vm_message`.
  - `refuses_bad_destination`: a drive root, UNC, under the root, under the current storage, a non-empty folder, a FAT volume (injected volume-info function).
  - `refuses_share_overlap`: destination under, equal to, or above a share root.
  - `refuses_low_space`: injected free-space function.
  - `copy_hashes_and_skips`: the copied files match by SHA-256; `*.sock`, `qemu.pid` and the reparse point are not copied; `tmp` exists and is empty.
  - `journal_written_per_file`: every finished file is `done` with its hash before the next starts.
- [ ] Run them and see them fail.
- [ ] Implement the checks and the copy (8 MiB chunks, `.part` then rename, `FlushFileBuffers`). The injected functions (`free_space`, `volume_fs`, `drive_type`) are parameters of a test-only overload; the route uses the real ones.
- [ ] Run the full ctest. Commit `feat(storage): checked, hashed storage copy (M1)`.

### Task M2: storage move: verify, switch, resume, cancel (T1)

- [ ] Tests first:
  - `verify_catches_mismatch`: flip one byte in the destination, so the verify fails and the source and junctions are untouched.
  - `switch_retargets_three_links`: the junctions point to the new target and `storage-path.txt` is updated (tmp + rename).
  - `switch_is_repeatable`: running the switch twice gives the same result.
  - `resume_from_each_state`: for each state (`copying` with a half `.part`, `copied`, `switching` after one of three links, `switched`), resume ends in `switched` with every file's hash matching.
  - `rollback_removes_only_journal_files`: a file the user added in the destination survives rollback.
  - `cancel_during_copy_rolls_back`, and `cancel_refused_after_switching`.
  - `same_volume_uses_rename`: no copy happens (the files keep their file IDs).
  - `pending_journal_blocks_start_and_setup`: `/api/vm/start` and `/api/setup/begin` answer 409 while a journal exists.
- [ ] Run them and see them fail.
- [ ] Implement them. `wsmacd` start reads the journal and only reports it; it never resumes on its own.
- [ ] Run the full ctest. Commit `feat(storage): verify, switch, resume and cancel (M2)`.

### Task M3: storage move: protection and cleanup (T1)

- [ ] Tests first:
  - `old_and_new_protected_while_journal`: `share_protected_paths` holds `from` and `to` until the journal is gone.
  - `cleanup_never_follows_links`: a junction inside the old copy points at a sentinel folder outside it; cleanup removes the junction, and the sentinel survives.
  - `cleanup_only_after_switched`: cleanup is refused in `copying`, `copied` and `switching`.
- [ ] Run them and see them fail.
- [ ] Implement them, reusing the non-following walker rule from `packaging/stage-utils.ps1`'s `Remove-Stage`, in C++.
- [ ] Run the full ctest. Commit `feat(storage): protected old copy and safe cleanup (M3)`.

### Task M4: storage routes (T1)

**Files:** `wsmd_routes.cpp`; extend `tests/wsmac_api_router_tests.cpp` or the routes test file that holds the resources tests.

- [ ] Tests first:
  - `GET /api/settings/storage` reports the shape and `not_moved` for an in-place import.
  - `move` gives 409 while a VM runs and while another serial job runs.
  - `move` with the picker cancelled gives `{ok:false}` and no journal.
  - `resume` and `rollback` give 409 when there is no journal.
  - `cleanup` gives 409 before the start check.
- [ ] Run them and see them fail.
- [ ] Implement them. The start check marks the journal `proven` on the first `ensure_running` success that reaches ssh.
- [ ] Run the full ctest. Commit `feat(api): storage move routes (M4)`.

### Task D1: disk grow on the host (T1)

**Files:** `runtime_host.{hpp,cpp}` (`grow_disk`); `wsmd_routes.cpp` (`GET/POST /api/settings/disk`); new `tests/fake_qemu_img.cpp` (it records its arguments, can fail on demand, and writes a new virtual size into a fake qcow2 header); new `tests/wsmac_disk_resize_tests.cpp`.

- [ ] Tests first:
  - `refuses_shrink_and_equal`: no qemu-img call.
  - `refuses_non_gib_and_over_max`: the cap is `resources.maxDiskSize` (default 2T); `parse_wsmac_config` accepts `64G` to `64T` and warns on anything else.
  - `nearly_full_at_80_percent`: guest numbers when connected, else the qcow2 file size.
  - `refuses_during_setup`.
  - `grow_refused_while_running`: the pid becomes live between the route check and the job, and the check under `mu_` refuses it.
  - `runs_check_resize_check`: the exact argument lists, in order.
  - `failed_check_stops_before_resize`.
  - `writes_grow_pending`.
  - `warns_overcommit`.
  - `restart_true_stops_and_starts`: through the fake reims-ctl.
  - `restart_false_while_running_is_409`.
- [ ] Run them and see them fail.
- [ ] Implement them. Find the qemu-img path the way `compact` does, with the same process helper and a 10 min timeout.
- [ ] Run the full ctest. Commit `feat(disk): offline disk grow (D1)`.

### Task D2: disk grow in the guest (T1)

**Files:** new `src/wsm-guest/provision/wsm-grow-disk.sh`; the post-login hook in `window_streamer.cpp` (next to the trim push); new `tests/wsmac-grow-disk-tests.sh` (a fake `diskutil`, `plutil` and `sudo` on PATH, as `wsmac-pick-disk-tests.sh` does).

- [ ] Tests first:
  - `grows_container_of_root`: it calls `repairDisk` on the parent disk, then `resizeContainer <store> 0`.
  - `never_touches_other_disks`: the OpenCore and installer disks in the fake list are never named.
  - `fails_cleanly`: when `resizeContainer` fails, the exit is non-zero and its output is kept.
  - On the host side: success removes `disk-grow-pending`; three failures stop the retries.
- [ ] Run them and see them fail.
- [ ] Implement them. The plist keys are `APFSContainerReference`, `Containers.0.DesignatedPhysicalStore` and `ParentWholeDisk`. **They are confirmed only in V1.**
- [ ] Run the full ctest. Commit `feat(guest): grow the APFS container after a disk grow (D2)`.

### Task R1: memory and CPU with restart (T1)

**Files:** `runtime_host.cpp`, `wsmd_routes.cpp` (`/api/settings/resources`); extend the resources route tests.

- [ ] Tests first:
  - `restart_false_keeps_today`: `restart_needed:true`, `applies:"next-start"`.
  - `restart_true_stops_sets_starts`: the order is checked in the fake reims-ctl log.
  - `commit_check_refuses_and_restores`: injected available commit is too small, so the old values are saved back and the VM is started on them, with `ok:false` and the message.
  - `restart_rolls_back_on_start_failure`.
  - `shutdown_failure_does_not_force`: no `stop --force` in the log.
  - `get_reports_commit_free`.
- [ ] Run them and see them fail.
- [ ] Implement them. The commit check also runs in `ensure_running` when `memory_mib` changed since the last good start (record it in `<vm dir>\wsm-last-memory`).
- [ ] Run the full ctest. Commit `feat(resources): apply memory and CPU with a consented restart (R1)`.

### Task C1: `wsmac` CLI flags (T1)

**Files:** `src/wsmac-cli/include/wsmac/cli.hpp`, `src/wsmac-cli/src/cli_args.cpp`, `src/wsmac-cli/src/cli_control.cpp`; extend `tests/wsmac_cli_args_tests.cpp`.

- [ ] Tests first (parser):
  - `--move-storage <folder>`, plus `--resume`, `--rollback` and `--delete-old`.
  - `--resize-disk 160G` and `2T`, with `--restart`.
  - `--set-resources --memory 6G --cpus 4 --restart`.
  - Refusals: a bad size, no value, an unknown extra option, and combining these with other verbs.
- [ ] Run them and see them fail.
- [ ] Implement them. Each verb calls its route through `wsm::api::run_job`. Exit codes are as in spec section 8.
- [ ] Run the full ctest. Commit `feat(cli): storage, disk and resources flags (C1)`.

---

### Task V1 (T2): grow the disk of a test instance

**RISKY.** This writes a real qcow2 and partitions inside macOS. Use a throwaway instance only, never the default instance.

- [ ] Make `res-test` with a P3 clone or export/import of an installed instance. Record its `disk.qcow2` virtual and file size, and its controller (`vm.toml`).
- [ ] With the VM running, call `POST /api/settings/disk {"size_gib": <current+8>, "restart": false}`. Expect 409.
- [ ] Call it again with `restart:true`. Expect a graceful stop, the qcow2 virtual size +8 GiB (`qemu-img info`), `check` clean, and a start.
- [ ] In the guest: `diskutil list` shows GPT, EFI, then the APFS container last; this confirms the spec's layout claim.
  - After the hook, `diskutil apfs list` shows the container about 8 GiB larger.
  - `df -h /` shows the new space.
  - `disk-grow-pending` is gone.
- [ ] Record whether `repairDisk` was needed: run the hook once without it on a second grow, and compare. Update D2 and the spec.
- [ ] Repeat once on the other controller (SATA vs virtio). Reboot and check that macOS boots and the data is intact.

### Task V2 (T2): move storage to another folder on H:

**RISKY.** This copies and switches the real storage. Do it only with a test-only data root, or with the owner present. First make an export of every instance whose loss matters.

- [ ] Stop all VMs. Move to `H:\WSMac-move-test` (same volume, rename path). Expect the junctions retargeted, `reims-ctl list --json` unchanged and not `broken`, and the instance starting and reaching ssh.
- [ ] Move to a folder on another fixed drive, if one exists (copy path). Kill wsmacd in the middle of the copy, restart it, and expect the journal reported. Resume, then expect verify, switch and start.
- [ ] Cancel a second move mid-copy. Expect the destination's journal files removed, and the source and junctions unchanged.
- [ ] Try `H:\WSMac-share\x` as the destination. Expect a refusal.
- [ ] After the good start, run "Delete old copy". Expect only the old copy gone, and `H:\WSMac-share` untouched.
- [ ] Move back to the original location. Check that the share's WebDAV listing never showed the storage.

### Task V3 (T2): memory change with restart

- [ ] Running instance at 5120 MiB: save 6144 with `restart:true`. Expect a graceful stop and a start, and `sysctl hw.memsize` in the guest shows 6 GiB.
- [ ] With WSL2 and Docker running (L-05), save the maximum (10240 on 16 GB) with `restart:true`. Expect either a start, or the commit-check message and a restart on the previous value. Never expect a QEMU allocation error.
- [ ] CPU 4 to 6: `sysctl hw.ncpu` shows 6 after the restart.
- [ ] Open TextEdit with unsaved text, then save with restart. Expect macOS's save prompt to block the shutdown, WSMac to report "didn't shut down", and no force.

### Task Z1: wrap up

- [ ] Run the full ctest and record the result. `git status` must be clean.
- [ ] Update `docs/roadmap/STATUS.md` and `docs/roadmap/limitation.md`: what reached T2 and what is T1 only.
- [ ] Push `feature/dynamic-resources` and report to the owner.

## Status (2026-12-08)

- **T1 backend complete:** J1 (`5b4ba3e`), M1 to M3 (`2925a88`), the D1, D2 and R1 backend (`636f72b`), and M4 with the D1/R1 routes, the post-login hook and C1 (see the next commit). Each has its tests, and the full ctest passes.
- **Not built here:** `WsmManager` (WebView2 SDK not fetched in this worktree; `scripts/fetch-webview2.ps1`). Not caused by this branch.
- **Bash tests:** `wsmac_grow_disk_tests` is registered under `WSM_TEST_BASH`, which this build did not find; it was run by hand with Git Bash and passed.
- **Left:** the Manager UI (UI agent), then T2 (V1 to V3) and Z1.
