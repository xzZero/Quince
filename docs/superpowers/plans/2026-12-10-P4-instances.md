# P4 Instances and macOS versions on Linux: Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** `quinced` manages several macOS instances on Linux, as WSMac 0.1.0-beta.1 does:

- list them, pick the default, and unregister;
- export, import, import in place, clone and snapshot;
- one `apps.json` and one SSH port per instance;
- one macOS version per instance: Tahoe 26 with reims Metal, Sequoia 15 and Sonoma 14 with the fallback display.

Every archive is treated as hostile input. WSMac's P3 instance tests pass on Linux (spec §7, P4 done-when).

**Architecture:** WSMac's instance code is already in the tree as Windows code: `vm_paths`, `instance_archive`, the `/api/instances*` routes, and the CLI verbs. The beta.1 import adds `instance_snapshot` and `clone_instance`. P1 ported the per-instance pieces that the core needs (`VmPaths`, `instance_ssh_port`, `instance_apps_file`, `macos_profile`, version-aware create). P1 also left the instance routes verbatim in the unbuilt `wsmd_routes_instances.cpp`. P3 took over the storage move, disk and compact routes (P3 D1).

P4 **ports** what is left and does not redesign it:

- `System32\tar.exe` becomes `/usr/bin/tar` (GNU tar 1.35), spawned without a shell. The export format stays WSMac's format 1, so exports move both ways between WSMac and Quince.
- The import gains three Linux checks: a member size bound, an `st_nlink` check, and checksums.
- Win32 file calls become POSIX.
- The routes are built, with Linux paths for `qemu-img` and the reims-ctl registry.
- One profile flag picks reims Metal or the fallback display per instance.

The T2 work adds two things: a lane harness that boots golden-image overlays in parallel, and a version spike that makes the Sequoia and Sonoma golden images.

**Tech Stack:** C++20, GCC 13.3, CMake 3.28 with Ninja, POSIX and Linux APIs (`statvfs`, `lstat`, `flock`), nlohmann/json 3.12.0 (vendored). Host tools: GNU tar 1.35 (`/usr/bin/tar`), coreutils `sha256sum` (`/usr/bin/sha256sum`), QEMU's `qemu-img` found by P1 K1's `tool_path("qemu-img", root)` (the AppImage's bundled copy, else `<root>/runtime/reims-ctl/qemu/current/bin/`; round 6 I7), reims-ctl and reims-util at P1's pins, and bash for the T2 scripts.

**Spec:** [docs/superpowers/specs/2026-12-10-quince-design.md](../specs/2026-12-10-quince-design.md):

- §5.1 (XDG dirs, names);
- §5.2 (Instances row: `instance_archive`, `storage_move`, `resource_change`);
- §7 (P4 row: "Instances: several VMs, export and import (WSMac P3 code)"; done when "WSMac's P3 instance tests pass on Linux");
- §9 (one share by default, never `/`).

**Source plans:**

- WSMac [2026-12-07-P3-instances.md](2026-12-07-P3-instances.md) (upstream, same path). It is Quince's P4: I1 to I3, H1, H2, V1, V2, L1 and L2.
- WSMac `2026-12-08-P4-devtools.md` M4.3 (V1 snapshots, V2 clones), both shipped in beta.1.
- WSMac [2026-12-08-dynamic-resources.md](2026-12-08-dynamic-resources.md), only where it touches instances: the `move_wait` guard on instance routes, and the T2 harness `storage_move_t2`.

Task IDs match WSMac's where the work matches. Shipped code: WSMac `origin/release/0.1.0-beta.1`, imported on `phase/beta1-import`. This plan assumes the import has landed, and marks files that exist only in beta.1 **(beta.1 import)**.

**Controller rulings applied (2026-12-11):**

- `.superpowers/sdd/plans-p1-p2/rulings-round5.md`: C++ throughout, no Python; P4 owns `instance_snapshot` and the instances routes (P1 A5a puts the snapshot routes in the P4 file); **P1 provides a dev/test-only override of the API port and daemon lock, scoped to `QUINCE_ROOT` and never in the installed unit**, so lanes `b` and `c` run their own `quinced` (T0, T2); the product keeps one running macOS per `quinced`. The kernel-7.0 patches ship (P8 B1); the T2 env sets `QUINCE_REIMS_KERNEL_70=1`.
- `.superpowers/sdd/plans-p1-p2/ruling-parallel-vms.md`: golden-image overlays; at most 3 VMs, each 8 GB and 2-4 vCPU; at least 12 GB free on the host; SSH ports from 54222-54321; no parallel full-disk writes, because the host disk is an HDD.
- `.superpowers/sdd/plans-p1-p2/ruling-macos-versions.md`: Tahoe with reims Metal; Sequoia and Sonoma with the fallback display. P4 owns the per-instance version, the version spike, one golden image per version, and the T2 matrix. P3 B1 shows the version and GPU label from the `graphics` key (round 6 C3: one key, reims-ctl's values `reims-vgpu` or `vmware-svga`; P1 K5 puts it on `/api/versions` and `/api/vm/status`, P4 V2 on `/api/instances` items).
- `.superpowers/sdd/plans-p1-p2/rulings-round6.md`: `MacosProfile::reims_metal` and `graphics_for` are P1's (K5), and P1 C1's start path applies them before every start, so P4 V2 passes the value straight to `reims-ctl set --graphics` and adds no second field (C3); golden images carry a `.fw/` firmware dir (I2); lane VMs are `quince-b` and `quince-c` (I1); lane `a` keeps P1's I20 dirs (I10); K5 installs from the downloaded online installers (C2); `quince --integrate` and other real-home changes are owner steps (I8); `qemu-img` comes from `tool_path` (I7).

## Linux decisions (asked by the controller; each one is final in this plan unless listed under "Decisions for the owner")

| Topic | Decision | Where |
|---|---|---|
| Instance data | Unchanged `VmPaths` under the data root `resolve_wsm_root()` (P1 K1: `$QUINCE_ROOT`, else `root.txt`, else `$XDG_DATA_HOME/quince`). VM files: `<root>/runtime/reims-ctl/vms/<name>/` (behind P1 K2's storage symlink). Per-instance config, which holds the guest key: `<root>/runtime/config/instances/<name>/` (`0700`). `quince-default` keeps `<root>/runtime/config/`. reims-ctl registry: `$REIMS_CTL_CONFIG_DIR/vms.toml`, which `quinced` sets to `<root>/runtime/config/reims-ctl` when unset (WSMac `wsmd.cpp`). | R1 |
| Archive format | WSMac format 1, unchanged: a tar with exactly `disk.qcow2`, `opencore.qcow2`, `OVMF_CODE.fd`, `OVMF_VARS.fd`, `vm.toml`, `wsmac-instance.json`. Written as POSIX pax (`--format=posix`, which bsdtar on Windows reads), with `--numeric-owner --owner=0 --group=0 --mode=0600`, so no Linux user name is in the archive. Quince adds an optional `"sha256":{member:hex}` key to `wsmac-instance.json`. WSMac reads only `format` and `macos`, so Quince exports import into WSMac, and WSMac exports import into Quince (not checksummed: logged). | A1 |
| Archive integrity | WSMac's checks are kept. The tar's member names and types are checked before extraction: exactly the six names, regular files only (no `l`, `h`, `d`, device or FIFO). After extraction each member is checked again: `lstat` regular, `st_nlink == 1`, owned by this uid. qcow2 headers and `qemu-img info` must show no backing file and no external data file. A fresh `vm.toml` is written from Quince's template. Linux adds: every listed size must be at most the archive's own size (this catches GNU sparse members, the tar size bomb), at most a per-member cap, and the sum must fit the destination's free space. `virtual-size` must be at most `resources.maxDiskSize`. Checksums are verified when present. Checksums show damage, not tampering: an archive from someone else is only as safe as these checks (L-402). | A1 |
| Storage move | **P3 D1** owns it (rows moved from P4 by P3 ruling 3). It copies, verifies with SHA-256, then switches the three storage **symlinks** atomically (`<link>.quince-new` + `rename`); there are no NTFS junctions. P4 uses only its `move_block_reason` guard on instance routes. P4 keeps the row `tests/t2/storage_move_t2.cpp` (the crash-injection T2 harness) and runs it in T2. | T0, T2 |
| Per-instance SSH port | P1 E3's `instance_ssh_port(root, vm)`. `quince-default` gets 2422 first. Every other instance gets the first port in 54222-54321 that is free, that no other `vm.toml` in the root names, and that is not a `[ports]` TCP rule. Imports and clones always get a new port and a new MAC (L-320). T2 lane VMs use the SSH port of P1's lane recipe (I24, J17). | R1, T0 |
| Per-instance shares | **None.** WSMac's owner decision (2026-12-07) is kept: one global share list (`~/Quince-share` plus the user's opt-ins) applies to whichever instance runs. Export, import, clone and new instances never add a share, and no share travels in an archive. | A1 (test), R1 |
| Per-instance apps | P1 A6's `instance_apps_file(vm)`. `follow_instance_apps(ctx)` runs after every change of the selected instance: `/api/instances/default`, an unregister of the current instance, and setup of a new one. | R1 |
| Concurrency | **The product keeps WSMac's one-running-VM rule**: 409 `Stop <name> first: only one macOS runs at a time.` It is ported, not redesigned (see owner decision 1). T2 uses up to 3 VMs at once through the lane harness (T0, on P2's `quince-t2-env.sh`): lane `a` is the T2 `quinced` on 17621; lanes `b` and `c` each run their own `quinced` on their own root, API port and lock through P1's test-only override (J16), so whole suites run in parallel lanes. That override is never in the installed unit, so the product rule is unchanged. | R1, T0 |
| macOS versions | `MacosProfile::reims_metal` and `graphics_for(profile, configured)` are P1 K5's; P1 C1's start path runs `reims-ctl set <vm> --graphics <graphics_for(...)>` before every start, so an imported or cloned non-Tahoe instance starts with `vmware-svga` whatever `[runtime] graphics` says. P4 adds `"graphics"` (`"reims-vgpu"` or `"vmware-svga"`) to each `/api/instances` item; `/api/versions` already carries it (P1 K5). The spike (V1) records how non-Tahoe VMs are created (P1 K5's online-installer path expected). | V2, V1 |
| CLI | P2 A2 ports the instance verbs (`-l -v`, `--set-default`, `--unregister`, `--export`, `--import`, `--import-in-place`, `--repair`, `--install --version --name`). P4 C1 completes the four beta.1 verbs (`--snapshot`, `--restore`, `--snapshot-delete`, `--clone`) and the GPU column, and runs the T2. **No `-d <name>`**: WSMac P3 Z1 decided against a per-command instance flag (owner decision 2). | C1 |
| Settings pages | P3 owns the UI: the Instances page (M3, hidden while `/api/instances` is 404), and the Storage and Resources pages (D1, G1). P4 builds the API that makes the Instances page appear, plus `graphics` on each `/api/instances` item, which P3 B1's version and GPU badge reads with P1's `/api/versions` and `/api/vm/status` `graphics` (beta.1 keys `macos`, `macos_name`, `macos_version` kept). | R1, V2 |

## Global Constraints

- **Branch and worktree:** `phase/P4-instances` in `~/Working_2/Quince-P4`, with ledger lines for the worktree (`clone`, remove: `git -C ~/Working_2/Quince worktree remove ~/Working_2/Quince-P4`) and its `build/` dir (`build`, remove: `rm -rf ~/Working_2/Quince-P4/build`).
  - Agents push only `phase/*` and `feature/*`. They never push `main`, tags or `upstream`, never force-push, never merge. The owner merges.
- **Build and test** (worktree root, CLAUDE.md §13): `cmake -S . -B build -G Ninja && cmake --build build && ctest --test-dir build --output-on-failure`. Focused runs: `ctest --test-dir build -R '<regex>' --output-on-failure`. Every task ends with the full suite green.
- **Commits** end with the repository's attribution trailer from the session instructions.
- **Everything stays in `~/Working_2`** (owner, 2026-12-10). Scratch goes in `~/Working_2/.quince-dev/tmp`, never `/tmp`, `~/.local`, `~/.config` or `~/.cache`.
  - Every new CTest test is registered before the single `set_tests_properties(...)` call in `tests/CMakeLists.txt` (P1 S0 sandbox), and is removed from `QUINCE_TESTS_NOT_PORTED` in the same commit.
  - No T1 test reads or writes the real data root, `~/Quince-share`, `~/.ssh`, a golden image or `.quince-dev/t2`.
- **Ledger:** every download, VM, overlay, golden image, export tar and worktree made for P4 is one `~/Working_2/.quince-dev/LEDGER.tsv` line, written in the same step. Every macOS download needs the owner's approval first (HUMAN-QUEUE; S0). The Sequoia 15 and Sonoma 14 downloads were approved on 2026-12-11 and their recovery installers are already downloaded (S0 Step 4).
- **No history, no keys:** no WSMac commits on the branch (upstream fixes by `git cherry-pick` only). No key, password, `known_hosts` or golden-image guest secret in any commit, fixture or log excerpt. No WSM-Linux (WSML) code (no licence).
- **No new dependencies, no Python.** Only tools Ubuntu 24.04 ships in its base system: GNU tar and coreutils; the T2 scripts are bash (owner: no Python anywhere).
- **Port, don't redesign:** Windows-only code is deleted, not hidden behind `#ifdef`. Every WSMac `CHECK` is kept with Linux values (`C:\x.tar` → `$TMPDIR/x.tar`, `wsmac-default` → `quince-default`, `53222` → `54222`, "WSMac" → "Quince" in user-facing text). A deleted check needs a line in the commit body saying why.
  - Every spawned tool gets an absolute `argv[0]`, goes through `spawn_owned` (P1 C0) or `run_reims` (P1 C1), never a shell, and runs with `LC_ALL=C`.
- **Gate for built files:** P1's grep (`windows\.h|winsock|DWORD|HANDLE|...`) over the built sources is empty after every task.
- **Names** (P1 K1): VM `quince-default`, SSH 2422 / 54222-54321, API `127.0.0.1:17621`, instance names `^[a-z0-9][a-z0-9-]{0,31}$` (unchanged; 32 chars keeps WSMac's export and registry names valid).
- **Porting map and STATUS:**
  - The commit that finishes a task appends `P4 done <ID>` to each row it ports, and adds rows for new files (verdict `builds`, phase P4, note `new in P4 <ID>`).
  - `scripts/porting-map-check.sh docs/quince-analysis/porting-map.md` exits 0.
  - The task's `STATUS.md` row is then set to `done` with the hash, in a `docs(p4): STATUS <ID> done` commit.
- **Test tiers:**
  - **T1** is CTest here and on CI: fakes (`fake_reims_ctl`, `fake_qemu_img`), temp roots, in-process `ApiRouter`.
  - **[T2]** steps run on the owner's host with P2's `tests/t2/quince-t2-env.sh`. A result that reached only T1 is reported as "not verified on a real VM".
- **T2 VM rules** (ruling-parallel-vms):
  - every T2 VM boots from a qcow2 overlay of a golden image, never a fresh install, except V1's spike installs;
  - at most 3 VMs at once, each 8 GB and 2-4 vCPU (2 when 3 run), with at least 12 GB `MemAvailable` left;
  - overlays are deleted after the run (ledger `remove` line).

  - **[par]**: may run in lane `b` or `c` while other lanes run. Lanes are P2 B4's (`tests/t2/quince-t2-env.sh <lane>`, J17): lane `a` is the T2 `quinced` on 17621; lane `a` uses the default ports with no override; lanes `b` and `c` each have their own `quinced` (unit `quinced-<x>`), root `~/Working_2/.quince-dev/t2/lane-<x>/data/quince`, API port 17631 or 17641 and WebDAV on the next port, through P1's test-only override (J16). A lane runs `quince` and API suites exactly as lane `a` does, against its own instance, with the fallback display (`vmware-svga`) and no `WAYLAND_DISPLAY`;
  - **[lane0]**: runs on lane `a`, the T2 `quinced` on the default API port (17621), the one connected to the owner's session. It may share the host with [par] lanes. [gpu] steps need it;
  - **[disk]**: a full-disk write (install, export, import, clone, storage-move copy). Nothing else that writes a disk may run at the same time; the step holds `flock ~/Working_2/.quince-dev/t2/disk.lock`;
  - **[solo]**: typed keystrokes into Recovery or setup (WSMac L-18). No other VM and no build may run; the lanes are down;
  - **[gpu]**: needs the single reims-display VM. That is always lane `a` ("lane 0"), and only a Tahoe instance.
- **Kernel:** 7.0 series only (7.0.0-44 with NVIDIA 580.196.07). The kernel-7.0 patches ship as `packaging/patches/` files (P8 B1); the T2 env sets `QUINCE_REIMS_KERNEL_70=1`. P4 code never sets or reads it.
- **beta.1 files:** files that exist only on WSMac `origin/release/0.1.0-beta.1` are marked **(beta.1 import)**; the import (PR #3) has landed (S0).
- **Limitations** go in `docs/roadmap/limitation.md` under `### P4`, numbered from L-401:
  - L-401: one macOS runs at a time per `quinced` (R1);
  - L-402: archive checksums show damage, not tampering; import only exports you trust (A1);
  - L-403: Sequoia and Sonoma run without reims Metal, on the fallback display (V2);
  - L-404: a clone keeps its source's macOS host name and serial (WSMac D-5, A1);
  - L-406 onwards: T2 findings (L-405 is WSMac's devtools limit).

## Review Focus

1. **A hostile export.**
   - The tar may hold a symlink or hard link named `vm.toml`, a `../evil` or `/etc/passwd` member, or a duplicate `vm.toml`. A GNU sparse `disk.qcow2` may claim 2 TB in a 10 MB file. A qcow2 may name a backing file such as `/home/u/.ssh/id_ed25519`.
   - Expected: refused before extraction, or right after it with only its own files removed, and no file outside the new folder is read or written.
   - Pinned in A1: `members_exact`, `link_members_refused`, `sparse_bomb_refused`, `size_over_free_refused`, `backing_file_refused`, `hardlink_after_extract_refused`.
2. **A changed byte in an export** (a bad disk sector, or a truncated download).
   - Expected: a Quince export fails import with "The export is damaged: <member> doesn't match its checksum." and leaves nothing behind. A WSMac export (no checksums) imports with a log line.
   - Pinned in A1 (`checksum_mismatch_refused`, `wsmac_export_accepted`).
3. **Work on an instance that runs, is being set up, or is held by a storage move.**
   - Covers export, import into a taken name, clone, snapshot, restore, unregister and set-default.
   - Expected: 409 (a move gives `kMoveUnfinished`), and no file or registry byte changes.
   - Pinned in R1 (`instance_routes_refuse_running`, `instance_routes_refuse_move`).
4. **Unregister deletes the wrong thing.**
   - An instance imported in place lives in the user's folder: unregister keeps its files (`--keep-files`).
   - The default instance with others present gives 409 `Set another default first.`
   - Unregistering the current instance switches `apps.json` to the default's.
   - Pinned in A1 (`unregister_args_in_place`) and R1 (`unregister_default_refused`, `apps_follow_instance`).
5. **A Sequoia or Sonoma instance started with the reims display.** reims-vgpu's guest drivers load on 26.4+ only.
   - Expected: it starts with `--graphics vmware-svga`, even when `[runtime] graphics = reims-vgpu`; `/api/instances` says `"graphics":"vmware-svga"`, and `quince -l -v` shows `fallback`.
   - Pinned in V2 (`non_tahoe_starts_fallback`) and C1.

---

## Inputs

### From P1, P2 and P3 (S0 fills in "Real name")

| # | From | Name (expected) | If missing at S0 | Used by |
|---|---|---|---|---|
| J1 | P1 K1 | `product.hpp` (`kVmName = "quince-default"`, `kSshDefaultPort = 2422`, `kSshRangeFirst/Last = 54222/54321`), `resolve_wsm_root()`, `VmPaths`, `vm_paths`, `valid_instance_name`, `default_instance`, `set_default_instance`, `running_instance`, `one_vm_message`, `active_vm`, `set_active_instance` (Linux `vm_paths.cpp`) | stop | all |
| J2 | P1 K1, C1, K5 (review r6 P4-M1) | K1: `reims_args` port, `delete_args(vm, keep_files)`, `macos_profile(slug)`, `macos_profiles()`, `instance_macos(vm)`, `instance_macos_name(vm)`, `read_vm_toml`, `qmp_socket_path`, `tool_path(name, root)`; C1: `set_graphics_args(vm, graphics)` (value passed straight to reims-ctl, `reims-vgpu` or `vmware-svga`) and the start path that applies `graphics_for`; K5: `MacosProfile::reims_metal`, `graphics_for(profile, configured)`, `create_args(vm, slug, installer, mib, cpus, ssh_port, graphics, network)`, the online-installer discovery (`macOS-<Name>-online-installer.dmg` + `.sha256`) | stop | A1, V2 |
| J3 | P1 K2 | `host_avail_ram_bytes()`, `drive_kind`, `make_storage_link` | stop | X1, T0 |
| J4 | P1 C0, C1 | `spawn_owned`, `SpawnOptions{stdout_read, stdin_write, env, unset_env}`, `wait_owned`; `run_reims(exe, root, args, timeout, cancel, on_output)` with `split_reims_args`; `RuntimeHost::{select, current, list_vms, reims_command, grow_disk}`; `[runtime] graphics` | stop | A1, A2, R1, V2 |
| J5 | P1 C2 | `Provisioner::select`, `/api/setup/begin` with `instance`, `macos`, `via`; version-aware create (ruling-macos-versions: "P1 gets ... version-aware VM create"); `tests/fake_qemu_img.cpp` (`info`, `convert`, `create`, `resize`) | V2 adds `snapshot -l/-c/-a/-d` to the fake; version-aware create missing → HUMAN-QUEUE, V1 blocked | A2, V1, V2 |
| J6 | P1 E3 | `instance_ssh_port`, `pick_free_ssh_port`, `tcp_port_free` (Linux, range 54222-54321) | stop | R1 |
| J7 | P1 A3 | `write_secret_file`, `ensure_private_dir`, `read_secret_file` | stop | A1 (clone keys) |
| J8 | P1 A5a, A5b | `WsmdContext`, `serial_job`, `fixed_kind`, `busy_response`, `MaintenanceMark`, `start_instance_job`, `setup_busy`; unbuilt `src/wsm-runtime/src/wsmd_routes_instances.cpp` with `/api/instances*` and the header list of context members; unbuilt `tests/wsmac_wsmd_routes_instances_tests.cpp`; `quinced` main calls `set_active_instance(default_instance(root))` and sets `REIMS_CTL_CONFIG_DIR` | R1 adds the env step to `quinced` main | R1 |
| J9 | P1 A6 | `instance_apps_file(vm)`, `AppRegistry`, `follow_instance_apps(ctx)` (beta.1 import) | R1 ports `follow_instance_apps` from beta.1 `wsmd_routes.cpp` | R1 |
| J10 | P2 A2 | `wsmac::Verb::{List, SetDefault, Unregister, Export, Import, ImportInPlace, Repair, Install}` parse and control code on Linux; `run_control` | stop | C1 |
| J11 | P2 F2 | `quince --integrate` writes `Host quince-guest` plus one `Host quince-<name>` per instance (WSMac L-317) | C1's T2 records it as a P2 bug | C1 |
| J12 | P2 B4, Z1 | `tests/t2/quince-t2-env.sh`; `tests/t2/quince-conformance.sh` (the CLI suite) | stop | T0, T2 |
| J13 | P3 D1 | built `storage_move.cpp` with `move_block_reason`, `kMoveUnfinished`, `remove_tree_no_follow`; `register_storage_routes`; `move_wait` restored in `wsmd_routes.cpp` | stop (P4 routes need the guard) | A1, R1, X1 |
| J14 | P3 M3, B1 | Instances nav item shown when `/api/instances` is 200 (`tests/js/instances_test.js` ported); P3 B1's `versionBadge(name, version, graphics)` reads each item's `macos_name`, `macos_version` and `graphics` (`"reims-vgpu"` → "reims Metal", `"vmware-svga"` → "fallback display"; round 6 C3), and each `/api/versions` entry's `graphics` (P1 K5); items without `graphics` show no GPU part | V2 adds exactly that key; nothing else for P3 | R1, V2 |
| J15 | P1 V1 Step 4b (I24) | Tahoe golden image `~/Working_2/.quince-dev/vms/golden/tahoe-<date>.qcow2` (one file, mode `0444`) plus `tahoe-<date>.guest/` (key, password, `known_hosts`, `macos`, `runtime-ready.json`) plus `tahoe-<date>.fw/` (`opencore.qcow2`, `OVMF_CODE.fd`, `OVMF_VARS.fd` of the VM that made the disk; round 6 I2, amending ruling 5b item 6), made from Quince's own install (the G3 gate disk lacks the `wsm` user and Quince's key) | stop: T2 blocked (P1 V1) | T0, T2 |
| J16 | P1 K1, C4, A5b (I23; rulings round 5, 3) | The dev/test-only override, scoped to `QUINCE_ROOT`, never in the installed unit: `wsm::core::api_port()`, `webdav_port()` (= `api_port() + 1` under the override) and `daemon_lock_name()` (`quinced-<root hash>.lock` whenever `QUINCE_ROOT` is set) in `paths.hpp`; env `QUINCE_DEV_API_PORT` honoured only with `QUINCE_ROOT` (P1 K1). The runtime socket dir is per root, `$XDG_RUNTIME_DIR/quince/<8 hex of root>/`, so two `quinced` never share `wsm-in.sock`: **provided by P1 (tasks K1, E4)** | without it, lanes `b` and `c` cannot run; Steps 1-10 of T2 run version by version on lane `a` | T0, T2 |
| J17 | P2 B4, P1 V1 Step 4b (I24) | `tests/t2/quince-t2-env.sh <lane>` (lanes `a`, `b`, `c`: the exports, the lane's port override, `mkdir` of `~/Working_2/.quince-dev/t2/lane-<x>/{config,data,cache,tmp}` for `b` and `c`, lane `a` = P1's I20 dirs `t2/{config,data,cache}` (round 6 I10), and the daemon start with unit `quinced-<x>`; lane `a` alone without the two `UnsetEnvironment` properties after P3 W0; it refuses a fourth lane, and a lane not yet seeded); P1's Tahoe golden (J15) and its lane recipe (instance `quince-<x>`, overlay disk, the `.fw/` files copied, registered in the lane's reims-ctl registry, SSH port from 54222-54321 (first free), `[runtime] graphics = vmware-svga`; round 6 I1, I9) | stop for lanes; lane `a` alone still works | T0, T2 |

### Real names at S0 (2026-12-11, tree 47a9243 = P3 head; P3 not merged into main, owner waiver)

All J1 to J12 and J15 to J17 names exist as written (`git grep -w` over `src tests`). Exceptions:

| # | Real state | Action |
|---|---|---|
| J8 | `src/wsm-runtime/src/wsmd_routes_instances.cpp` exists (`MaintenanceMark`, `start_instance_job`, `setup_busy`, `move_wait`); its test `tests/wsmac_wsmd_routes_instances_tests.cpp` is still in `QUINCE_TESTS_NOT_PORTED`; `quinced` (`wsmd.cpp`) sets `REIMS_CTL_CONFIG_DIR` (isolated registry) | R1 registers the test |
| J9 | `instance_apps_file`, `AppRegistry`, `follow_instance_apps` present | none |
| J11 | `cli.hpp` and `cli_control.cpp` document `Host quince-guest` and `quince-guest-<name>`, not `quince-<name>` | C1's T2 records it as a P2 bug if still so |
| J13 | MISSING on this tree: `storage_move.cpp` is not in any CMake target (beta.1 Windows code), no `register_storage_routes`; `move_block_reason` and `kMoveUnfinished` are present but the P3 D1 work is on `feature/p3-d1` (90e8aec, worktree `Quince-P3-D1`), not in HEAD; the porting-map `storage_move.*` rows are not marked `P3 done D1` | A1, R1, X1 need P3 D1 merged into `phase/P4-instances` first (see S0 report) |
| J14 | `versionBadge` absent (P3 B1 is todo); `app.js` already reads `macos_name`/`macos_version` | V2 adds `graphics`; P3 B1 adds the badge |
| J15 | `tahoe-2026-12-11.{qcow2,guest,fw}` present in `.quince-dev/vms/golden`; a Sequoia golden candidate also exists | none |

### P4 rows (porting-map coverage)

| Task | Rows |
|---|---|
| A1 | `src/wsm-runtime/include/wsm/instance_archive.hpp`, `src/wsm-runtime/src/instance_archive.cpp`, `tests/wsmac_instance_archive_tests.cpp` |
| A2 | (beta.1 import; existing `port`/P4 rows) `src/wsm-runtime/include/wsm/instance_snapshot.hpp`, `src/wsm-runtime/src/instance_snapshot.cpp`, `tests/wsmac_instance_snapshot_tests.cpp`, `tests/fixtures/qemu-img-snapshot-l.txt` |
| X1 | `tests/wsmac_resource_change_tests.cpp` |
| R1 | `src/wsm-runtime/src/wsmd_routes_instances.cpp`, `tests/wsmac_wsmd_routes_instances_tests.cpp` (P1 A5a rows) |
| T0 | `tests/t2/storage_move_t2.cpp`; new `builds`/P4 rows `tests/t2/quince-t2-lane.sh` and `tests/quince-t2-lane-tests.sh` (review r6 O-M3) |
| (P3) | `storage_move.hpp`, `storage_move.cpp`, `tests/wsmac_storage_move_tests.cpp`: moved to P3 by P3 D1. S0 checks that they carry `P3 done D1` |

`vm_manager.*` is a P1 row (K2; its only user is P2 F3), and `tests/js/instances_test.js` is P3 M3's. Neither is P4's.

## Order

S0 → A1 → A2 → X1 → R1 → V2 → C1 → T0 → V1 → T2 → Z1.

- A1, A2, R1, V2 and C1 are T1-only and need no VM.
- V1's installs can start as soon as S0 confirms the downloaded installers. They are [disk] [solo], so no other T2 work runs while they install.
- R1 and V2 both edit `wsmd_routes_instances.cpp`, so they run one after the other.

---

### Task S0: Phase start, inputs, owner queue

**Files:** `docs/roadmap/STATUS.md`, `docs/roadmap/HUMAN-QUEUE.md`, `docs/quince-analysis/porting-map.md`

- [ ] **Step 1: Check merges.** `git fetch origin`. Then `git merge-base --is-ancestor origin/<b> origin/main && echo merged`, for `phase/P1-core`, `phase/P2-cli`, `phase/P3-desktop` and the beta.1 import commit. If any is missing, add the HUMAN-QUEUE entry "P4 waits for <b>" and stop.
  - After `git worktree add ~/Working_2/Quince-P4 -b phase/P4-instances origin/main` (two ledger lines): `git merge-base HEAD upstream/main` fails (no WSMac history; review r6 X-M3).
- [ ] **Step 2: Fill in the Inputs table.** For each of J1 to J17, run `git grep -n "<symbol>" -- src tests` and write the real name in the table. Apply the "If missing" column.
- [ ] **Step 3: Porting map.**
  - Check (do not add) the A2 rows: `instance_snapshot.{hpp,cpp}`, `tests/wsmac_instance_snapshot_tests.cpp` and `tests/fixtures/qemu-img-snapshot-l.txt` already exist as `port | P4` on the import branch (review r6 O-M4).
  - Check that the P3 D1 rows carry `P3 done D1`.
  - Check that every remaining `| port | P4 |` row is named in the coverage table above: `grep -E '\| (port|replace) \| P4 \|' docs/quince-analysis/porting-map.md`. Expected: only rows listed there.
- [ ] **Step 4: HUMAN-QUEUE entries.**
  - (a) **Sequoia 15 and Sonoma 14 downloads: approved, no entry.** The owner approved both on 2026-12-11, and the recovery installers are already downloaded and ledgered: `~/Working_2/.quince-dev/data/installers/sequoia/macOS-*-online-installer.dmg` and `~/Working_2/.quince-dev/data/installers/sonoma/macOS-*-online-installer.dmg`. S0 checks that both files exist and that their `sha256sum` starts and ends as the ledger records (`7314eb40…8e20` Sequoia, `591f07a9…839b` Sonoma). They are online (recovery) images, 884 317 790 B and 789 568 598 B, each ending in a UDIF `koly` trailer (checked 2026-12-11); P1 K5 accepts them through `reims-ctl create --installer` (round 6 C2), and macOS itself downloads from Apple during the install. V1 links each into the T2 root's installers dir with its `.sha256` sidecar. The VM disks need about 37 GB (Sequoia) and 33 GB (Sonoma) more.
  - (b) The owner decisions at the end of this plan.

  Tahoe is already approved too. Free space is checked before each install (`df -B1 ~/Working_2`: 318 GB free on 2026-12-11).
- [ ] **Step 5: Build and test** the merged tree: the full suite is green. Record the count.
- [ ] **Step 6: Commit** `chore(P4): phase start, inputs, porting-map rows, owner queue`.

### Task A1: Export, import, clone and registry on Linux (P3 L2, P4 V2, security review H1, M1, L4, L-320)

**Files:**
- Modify: `src/wsm-runtime/include/wsm/instance_archive.hpp`, `src/wsm-runtime/src/instance_archive.cpp`, `src/wsm-runtime/CMakeLists.txt` (add `instance_archive.cpp` to `quince-core`)
- Test: `tests/wsmac_instance_archive_tests.cpp`, `tests/CMakeLists.txt`

**Interfaces** (namespace `wsm::runtime`; existing signatures kept):
- Kept as they are: `register_vm`, `mark_in_place`, `in_place_mark`, `unregister_args`, `archive_members_ok`, `export_instance(vm, macos, file, compact, err)`, `import_instance(file, name, dir, info, ssh_port, err)`, `clone_instance(src, dst, copy_disk, ssh_port, err)`, `exported_macos`, and the `Compact` and `ImageInfo` types.
- `bool run_tar(const std::vector<std::string>& args, std::string& err, std::string* output = nullptr);`
  - It runs `/usr/bin/tar` through `run_reims` with a 10 h timeout and env `LC_ALL=C`.
  - The rule "an argument must not hold `"`" stays, because `split_reims_args` quotes with `"`.
  - The `tar_exe()` helper and `GetSystemDirectoryW` are deleted.
- New: `struct ArchiveMember { std::string name; char type; uint64_t size; };` and `bool list_archive_verbose(const std::filesystem::path& tar, std::vector<ArchiveMember>& out, std::string& err);`
  - It parses `tar --list --verbose --numeric-owner -f <tar>`. `type` is the mode's first character; `size` is the third field.
  - `archive_types_ok` becomes a check over this list: every `type == '-'`, and no ` -> ` or ` link to ` in the line.
- New: `std::string archive_size_error(const std::vector<ArchiveMember>& m, uint64_t archive_bytes, uint64_t free_bytes, uint64_t max_disk_bytes);` returns `""` or the reason. Its rules:
  - each `size` ≤ `archive_bytes`. Otherwise: "The export's <name> claims more data than the file holds." (the sparse bomb);
  - caps: `disk.qcow2` ≤ `max_disk_bytes` (`resources.maxDiskSize`, default 2 TiB); `opencore.qcow2` ≤ 1 GiB; `OVMF_CODE.fd` and `OVMF_VARS.fd` ≤ 64 MiB; `vm.toml` and `wsmac-instance.json` ≤ 1 MiB. Otherwise: "The export's <name> is too large.";
  - the sum + 1 GiB ≤ `free_bytes`. Otherwise: "Not enough free space in <dir>: <need> GB needed, <have> GB free."
- `import_instance` order:
  1. names (`archive_members_ok`);
  2. types and sizes (with `statvfs` of the existing ancestor of `dir`);
  3. extract with `-xf <tar> -C <dir> --no-same-owner --no-same-permissions <six names>`;
  4. `extracted_members_ok`: `lstat` regular, `st_nlink == 1`, `st_uid == getuid()`. This replaces `GetFileAttributesW` / `FILE_ATTRIBUTE_REPARSE_POINT`;
  5. `chmod 0600` on every member;
  6. the format check;
  7. checksums;
  8. the qcow2 checks, plus `virtual-size` ≤ `max_disk_bytes` from the same `info` JSON;
  9. the fresh `vm.toml`.

  On any failure only the six members (and `dir` if now empty) are removed. `max_disk_bytes` comes from `load_wsmac_config(wsmac_config_path()).max_disk_bytes`. **Signature change:** `import_instance` gains a trailing `uint64_t max_disk_bytes` parameter, and R1 passes it.
- Checksums:
  - `export_instance` runs `/usr/bin/sha256sum <the five staged files>` (spawn, `-C`-free absolute paths) and writes `{"format":1,"macos":...,"exported_from":...,"sha256":{"disk.qcow2":"<64 hex>",...}}`.
  - `import_instance` verifies them the same way when `sha256` is an object with exactly those five keys. A mismatch gives "The export is damaged: <member> doesn't match its checksum." A missing `sha256` key is accepted (a WSMac export). Present but malformed gives "This isn't a Quince or WSMac export."
- `export_instance`:
  - stage dir `<parent>/.quince-export-<getpid()>-<name>`;
  - tar argv `-cf <file>.part --format=posix --numeric-owner --owner=0 --group=0 --mode=0600 -C <stage> <six names>`;
  - `rename` onto `file`.

  User-facing texts say "Quince" (`"This export needs a newer Quince."`).
- `clone_instance`:
  - `CopyFileW(..., TRUE)` becomes `fs::copy_file(..., fs::copy_options::none)`, which fails if the target exists;
  - `restrict_to_current_account` becomes `ensure_private_dir(dst.guest_dir())` plus `chmod 0600` on every file in it;
  - the failure cleanup uses `remove_tree_no_follow` (J13) on `dst.vm_dir()` and the non-default `dst.config_dir()`.

- [ ] **Step 1: Port the test.**
  - Keep every beta.1 check, with `$TMPDIR` paths (`Y:\vms\copy-1` → `$TMPDIR/vms/copy-1`; `C:\x` stays as a refused member name). Review Focus names map onto them: the six-name checks are `members_exact`, and the qcow2 backing and data-file checks are `backing_file_refused`.
  - The crafted ustar helper `tar_entry` stays: GNU tar reads ustar.
  - The junction case becomes a symlink: `fs::create_symlink(victim, ext / "vm.toml")` → `extracted_members_ok` false.
  - Add:

```cpp
// link_members_refused: kept from beta.1 (symlink '2', hard link '1'); victim untouched.
// hardlink_after_extract_refused
fs::create_hard_link(ext / "disk.qcow2", root / "outside");
CHECK(!extracted_members_ok(ext, err));                                    // st_nlink == 2
// sparse_bomb_refused: GNU sparse member made with the real tool
std::filesystem::resize_file(big, 3ull << 40);                             // 3 TiB hole, 0 blocks
CHECK(run_tar({"-cSf", sparse_tar.string(), "-C", stage.string(), /* six names, disk.qcow2 = big */}, err));
CHECK(!import_instance(sparse_tar, "bomb-1", root / "vms/bomb-1", fake_info, 54300, err, 2ull << 40));
CHECK(err.find("claims more data than the file holds") != std::string::npos && !fs::exists(root / "vms/bomb-1"));
// size_over_free_refused
std::vector<ArchiveMember> m = {{"disk.qcow2", '-', 10ull << 30}, /* five small */};
CHECK(archive_size_error(m, 11ull << 30, 5ull << 30, 2ull << 40).find("Not enough free space") == 0);
CHECK(archive_size_error(m, 11ull << 30, 20ull << 30, 2ull << 40).empty());
CHECK(archive_size_error({{"vm.toml", '-', 2u << 20}, /* ... */}, 3u << 20, 1ull << 40, 2ull << 40).find("too large") != std::string::npos);
// checksum_mismatch_refused: export, flip one byte of vm.toml inside the tar's data block, import
CHECK(!import_instance(tampered, "sum-1", d, fake_info, 54300, err, 2ull << 40));
CHECK(err == "The export is damaged: vm.toml doesn't match its checksum." && !fs::exists(d));
// wsmac_export_accepted: a format-1 json without "sha256" imports
CHECK(import_instance(wsmac_style, "w-1", root / "vms/w-1", fake_info, 54300, err, 2ull << 40));
// export_tar_portable: listing is pax, owner 0/0, mode -rw-------
CHECK(tv_line("disk.qcow2").rfind("-rw------- 0/0 ", 0) == 0);
// no_share_in_export: a shares file in the root and an instance guest/ dir never appear in the tar
// clone_keys_private: after clone, guest dir mode 0700, id_ed25519 0600
```

  Register it with `$<TARGET_FILE:fake_qemu_img>`.
- [ ] **Step 2: Run.** Expected: compile FAIL (`windows.h`).
- [ ] **Step 3: Implement** per Interfaces.
- [ ] **Step 4: Verify.** `ctest -R '^wsmac_instance_archive_tests$'`, then the full suite and the gate grep. Expected: green, and the grep is empty.
- [ ] **Step 5: Commit** `feat(instances): export, import and clone on Linux with size and checksum checks`. Add L-402 and L-404 to `limitation.md`.

### Task A2: Offline snapshots (P4 M4.3 V1, beta.1 import)

**Files:**
- Modify: `src/wsm-runtime/CMakeLists.txt` (add `instance_snapshot.cpp`), `tests/fake_qemu_img.cpp` (`snapshot -l|-c|-a|-d <tag> <file>`, state kept in `<file>.snaps`, `-l` output in the fixture's format)
- Test: `tests/wsmac_instance_snapshot_tests.cpp`, `tests/fixtures/qemu-img-snapshot-l.txt`

**Interfaces:** `instance_snapshot.hpp` unchanged: `parse_snapshot_list`, `snapshot_vars_file`, `snapshot_list`, `snapshot_create`, `snapshot_restore`, `snapshot_delete`, `RunTool`. The vars copies live in `<vm_dir>/snapshots/<snap>.OVMF_VARS.fd`, mode `0600`.

- [ ] **Step 1: Port the test.**
  - Keep its 22 checks, with `$TMPDIR` paths: `{"clean","xcode"}` parsed from the fixture; create records `snapshot -c clean "<vm_dir>/disk.qcow2"` and writes the vars copy; restore without a vars file is an error and runs no `-a`; delete removes the vars copy.
  - Add one round trip against `fake_qemu_img` through a `RunTool` that spawns it.
- [ ] **Step 2: Run.** Expected: FAIL (target not built or fake verbs missing).
- [ ] **Step 3: Implement.** The `.cpp` already compiles on Linux. Fix only what the compiler or the test finds.
- [ ] **Step 4: Verify.** The full suite is green.
- [ ] **Step 5: Commit** `feat(instances): offline snapshots build and pass on Linux`.

### Task X1: Resource-change tests on Linux (dynamic resources D1, D2, R1)

**Files:**
- Modify: `tests/wsmac_resource_change_tests.cpp`, `tests/CMakeLists.txt`; `src/wsm-runtime/src/runtime_host.cpp` only if its `memory_start_error` call still reads Windows commit (S0 finds out)
- Test: `tests/wsmac_resource_change_tests.cpp`

**Interfaces:** `resource_change.hpp` is unchanged (P0 `builds`). One fact changes: `memory_start_error(want_mib, available_mib)`'s second argument is `host_avail_ram_bytes() >> 20` (`MemAvailable`, P1 K2), not Windows' available commit. The header comment says so.

- [ ] **Step 1: Port the test.** Drop `<windows.h>`. Keep every check: `disk_grow_error`, `disk_nearly_full`, `parse_df_used`, `run_pending_guest_grow` (3rd failure renames the marker), `apply_change` restart order and rollback, `RuntimeHost::grow_disk` against `fake_qemu_img`. Add `CHECK(memory_start_error(8192, 9000).empty() && !memory_start_error(8192, 9000 - 2048).empty());`.
- [ ] **Step 2: Run.** Expected: compile FAIL.
- [ ] **Step 3: Implement** the comment, and the call-site change if S0 Step 2 found it.
- [ ] **Step 4: Verify.** The full suite is green.
- [ ] **Step 5: Commit** `test(resources): resource-change checks on Linux`.

### Task R1: Instance routes on Linux (P3 I3, L1, L2; P4 V1, V2 routes)

**Files:**
- Modify: `src/wsm-runtime/src/wsmd_routes_instances.cpp` (P1's verbatim move), `src/wsm-runtime/include/wsm/wsmd_routes.hpp` (`register_instance_routes`; `WsmdContext::qemu_img` (a `RunTool`) back, if P1 removed it), `src/wsm-runtime/src/wsmd_routes.cpp` (call `register_instance_routes` after the core group), `src/wsm-runtime/src/wsmd.cpp` (the `REIMS_CTL_CONFIG_DIR` step, if J8 is missing), `src/wsm-runtime/include/wsm/ssh_port.hpp` (`instance_ssh_port` also scans the registry's dirs), `src/wsm-runtime/CMakeLists.txt`
- Test: `tests/wsmac_wsmd_routes_instances_tests.cpp`, `tests/CMakeLists.txt`

**Interfaces:**
- `void register_instance_routes(wsm::http::ApiRouter& r, WsmdContext& ctx);` It serves `GET /api/instances`, `POST /api/instances/{default,unregister,export,import,import-in-place,snapshot,clone}` and `GET /api/instances/snapshots`, with beta.1's bodies, status codes and texts. "WSMac" becomes "Quince" in texts, and the repair hint is `Run "quince --repair <name>" ...`.
- Windows sites and their replacements:

| beta.1 site | Linux |
|---|---|
| `registry_file()` (`GetEnvironmentVariableA` ×3, `USERPROFILE`) | `getenv("REIMS_CTL_CONFIG_DIR")` if absolute, else `xdg_dir("XDG_CONFIG_HOME", ".config") / "reims-ctl"`; then `/ "vms.toml"` |
| `ctx.root + "\\runtime\\reims-ctl\\qemu\\current\\bin\\qemu-img.exe"` (export, import, snapshot, clone) | `wsm::core::tool_path("qemu-img", ctx.root)` (P1 K1: the AppImage's bundled `qemu-img`, else the root's; round 6 I7) through `run_reims`; `ctx.qemu_img` overrides in tests |
| `"convert -c -O qcow2 \"" + src + "\" ..."` | unchanged text (`split_reims_args` quotes) |
| `std::filesystem::u8path(...)` | `std::filesystem::path(...)` (Linux paths are bytes) |
| `import_instance(..., ssh_port, err)` | adds `load_wsmac_config(wsmac_config_path()).max_disk_bytes` (A1) |

- New free-space pre-check, before the job starts, for export (target dir) and clone (`vm_dir` parent): `actual-size` of `disk.qcow2` from `qemu-img info` + 1 GiB ≤ `statvfs` free. Otherwise 409 "Not enough free space in <dir>: <need> GB needed, <have> GB free." (the same text as A1).
- **In-place SSH ports (a WSMac gap, fixed here).** `instance_ssh_port` scans only `<root>/runtime/reims-ctl/vms/*`, so it misses the port of an instance imported in place, whose `vm.toml` lives in the user's folder. The two could then share a port. `instance_ssh_port(root, vm)` (P1 E3, `ssh_port.hpp`) also reads the `vm.toml` in every `dir` of the registry's `[[vm]]` tables. This is a cross-phase edit to a P1 file, noted in the commit body, and the report suggests it upstream.
- Every mutating route calls `move_wait()` (J13) first: unregister, import, import-in-place, snapshot, clone, default. Export calls it too, as a Linux addition: an export reads the disk while a move may switch the links.
- After `ctx.runtime.select` succeeds in `/api/instances/default`, and after an unregister of the current instance: `follow_instance_apps(ctx)`.
- `quinced` main: if `REIMS_CTL_CONFIG_DIR` is unset, set it to `<root>/runtime/config/reims-ctl` (`ensure_private_dir`) before the first reims-ctl call (WSMac `wsmd.cpp:196`). The env is inherited by reims-ctl.

- [ ] **Step 1: Port the test.** It holds the blocks P1 A5a moved from `wsmac_wsmd_routes_tests.cpp`: beta.1 lines 507-570, the busy table at 886-888, and 1037-1060. Values: `quince-default`, `sonoma`, `$TMPDIR` paths. Add:

```cpp
// instance_routes_refuse_running (qemu.pid = getpid() in quince-default's vm dir)
for (auto [path, body] : {{"/api/instances/export", R"({"name":"quince-default","file":"<tmp>/e.tar"})"},
                          {"/api/instances/clone", R"({"name":"quince-default","new_name":"c-1"})"},
                          {"/api/instances/snapshot", R"({"name":"quince-default","snapshot":"s","action":"create"})"}})
    CHECK(post(path, body).status == 409);
CHECK(fake_reims_log_unchanged() && !fs::exists(tmp / "e.tar") && slurp(registry) == registry_before);
// instance_routes_refuse_move: a journal in state "copying" -> 409 with kMoveUnfinished on every mutating route
// unregister_default_refused: two instances, default quince-default -> 409 "Set another default first."
// apps_follow_instance: apps.json of sonoma holds {"id":"com.a"}; POST default sonoma -> GET /api/apps lists com.a;
//   back to quince-default -> it does not
// registry_from_env: REIMS_CTL_CONFIG_DIR=<tmp>/rc -> an import-in-place appends to <tmp>/rc/vms.toml only
// export_free_space: fake qemu-img info actual-size 2 TiB -> 409 "Not enough free space in"
// ssh_port_range: an import into a root whose instances name 54222 and 54223 writes ssh_port = 54224
// ssh_port_skips_in_place: a registered in-place dir whose vm.toml names 54224 -> the next import gets 54225
```

  Register it with `$<TARGET_FILE:fake_reims_ctl>` and `$<TARGET_FILE:fake_qemu_img>`.
- [ ] **Step 2: Run.** Expected: compile FAIL (Windows calls in the moved file).
- [ ] **Step 3: Implement** per Interfaces. Add the file to `quince-core`.
- [ ] **Step 4: Verify.**
  - `ctest -R 'wsmac_wsmd_routes(_instances)?_tests'`, then the full suite. Expected: green.
  - The gate grep is empty.
  - `git grep -n 'GetEnvironmentVariable\|u8path\|\.exe"' src/wsm-runtime/src/wsmd_routes_instances.cpp` is empty.
- [ ] **Step 5: Commit** `feat(api): instance routes on Linux`. Add L-401 to `limitation.md`.

### Task V2: Per-instance macOS version and GPU mode (ruling-macos-versions; WSMac M3.4 V1, V2)

P1 K5 owns the GPU decision (round 6 C3): `MacosProfile::reims_metal`, `graphics_for(profile, configured)`, the `graphics` key on `/api/versions`, `/api/setup/plan` and `/api/vm/status`, and P1 C1's start path, which runs `reims-ctl set <vm> --graphics <graphics_for(...)>` before every start whose saved value differs. P4 adds no profile field and no second switch: it puts the same value on `/api/instances` and proves that imported and cloned instances take P1's path.

**Files:**
- Modify: `src/wsm-runtime/src/wsmd_routes_instances.cpp` (`/api/instances` items)
- Test: `tests/wsmac_wsmd_routes_instances_tests.cpp`, `tests/wsmac_reims_runner_tests.cpp` (fake reims-ctl start of an imported instance)

**Interfaces:**
- `/api/instances` items gain `"graphics": graphics_for(macos_profile(instance_macos(vm)), configured)`, i.e. `"reims-vgpu"` or `"vmware-svga"`, reims-ctl's own values, passed straight to `reims-ctl set --graphics` by P1's start path. Keys stay as beta.1 otherwise.
- The start of an imported, cloned or seeded instance goes through P1 C1's start path unchanged; the start logs `macOS <name> has no reims GPU driver; using the fallback display.` once (P1's log line; P4 checks it).
- Version spike hook: P1 K5 already creates non-catalog versions from an installer it finds (`--installer`, offline image or online DMG). If V1 shows that path fails, V1 decides the fix (its Step 7).

- [ ] **Step 1: Write the tests.**

```cpp
// non_tahoe_starts_fallback: instance "seq-1" imported in place, config_dir()/macos = "sequoia",
// conf [runtime] graphics = reims-vgpu
// fake reims-ctl log after ensure_running(seq): "set seq-1 --graphics vmware-svga" before "start seq-1"
// a cloned "tahoe-c" (macos = "tahoe") with conf reims-vgpu: no "--graphics vmware-svga" in the log
// routes: /api/instances lists seq-1 with "graphics":"vmware-svga", quince-default (tahoe) with "reims-vgpu";
//         each item's keys are beta.1's plus graphics, nothing else
```

- [ ] **Step 2: Run.** Expected: FAIL (no `graphics` in the items).
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Verify.** The full suite is green.
- [ ] **Step 5: Commit** `feat(versions): instances report their graphics mode`. Add L-403 to `limitation.md`, and record the `graphics` key on `/api/instances` in STATUS as an output for P3 (J14).

### Task C1: CLI instance verbs (WSMac P3 L1, L2, H2; P4 V1, V2 verbs)

**Files:**
- Modify: `src/wsmac-cli/include/wsmac/cli.hpp`, `src/wsmac-cli/src/cli_args.cpp`, `src/wsmac-cli/src/cli_control.cpp`
- Test: `tests/wsmac_cli_args_tests.cpp`, `tests/wsmac_cli_control_tests.cpp`

**Interfaces:**
- Unchanged from beta.1: `Verb::{Snapshot, Restore, SnapshotDelete, Clone}`; `wsmac --snapshot <i> [<snap>]`, `--restore <i> <snap>`, `--snapshot-delete <i> <snap>`, `--clone <src> <new>`.
- On Linux, every file or dir argument (`--export`, `--import`, `--import-in-place`) is made absolute with `std::filesystem::absolute` before it is sent, because the routes refuse relative paths.
- `-l -v` prints `  NAME            STATE      MACOS      GPU`. `*` marks the default. The GPU cell is derived from the item's `graphics` (round 6 C3): `reims-vgpu` → `reims Metal`, `vmware-svga` → `fallback`; it is empty when the daemon gives none.
- Exit codes as WSMac: 0 ok, 1 failed, 2 usage, 4 unknown version, 5 busy (409), 255 daemon unreachable.

- [ ] **Step 1: Write the failing tests** (P2's vectors stay):
  - `{"--clone","a"}` gives a usage error; `{"--clone","a","b"}` gives `Clone`;
  - `{"--snapshot","a"}` lists and `{"--snapshot","a","s"}` creates;
  - `{"--restore","a"}` gives a usage error;
  - control with the fake server: `--export a rel.tar` from cwd `$TMPDIR/w` posts `"file":"<tmp>/w/rel.tar"`;
  - the fake's instances JSON (`"graphics":"reims-vgpu"` and `"vmware-svga"`) prints `* quince-default  Running    tahoe      reims Metal` and `  seq-1           Stopped    sequoia    fallback`;
  - a 409 on clone returns 5.
- [ ] **Step 2: Run.** Expected: FAIL.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Verify.** The full suite is green.
- [ ] **Step 5: Commit** `feat(cli): snapshot, restore and clone verbs; GPU column; absolute archive paths`.

### Task T0: T2 harness: golden images, lanes, storage-move crash runner

**Files:**
- Create: `tests/t2/quince-t2-lane.sh` (on top of P2's `tests/t2/quince-t2-env.sh`, J17)
- Modify: `tests/t2/storage_move_t2.cpp` (port), `tests/CMakeLists.txt` (`add_executable(storage_move_t2 ...)` with `EXCLUDE_FROM_ALL`, so it is not a CTest test), `docs/roadmap/reports/P4.md` (the harness section)
- Test: `tests/quince-t2-lane-tests.sh` (registered as CTest `quince_t2_lane_tests`; it runs the script's pure functions with stub `reims-ctl`, `qemu-img` and `ssh` on `$TMPDIR`)

**Interfaces:**
- `quince-t2-lane.sh` subcommands (bash, `set -euo pipefail`). Every created file gets a ledger line with its remove command.
  - `freeze <instance> <slug>` (after a V1 install): the T2 `quinced` must be idle and the instance stopped. It makes the golden layout of ruling 5b item 6 as amended by round 6 I2: `<slug>-<date>.qcow2` + `.guest/` + `.fw/`.
    1. `reims-ctl delete <instance> --keep-files --yes` with the T2 env.
    2. `mv` its `disk.qcow2` to `~/Working_2/.quince-dev/vms/golden/<slug>-<YYYYMMDD>.qcow2`, the same layout as P1's `tahoe-<date>.qcow2`. This is a rename; the script refuses when `stat -c %d` differs between the two paths.
    3. Copy its `opencore.qcow2`, `OVMF_CODE.fd` and `OVMF_VARS.fd` to `golden/<slug>-<date>.fw/` (mode `0444`): reims-ctl builds the OpenCore image per VM (its kexts follow the graphics; it carries the Mac identity) and `OVMF_VARS.fd` holds that VM's NVRAM, so a Sequoia or Sonoma disk never boots with Tahoe's set (review r6 P4-I1). Then remove the rest of its VM dir.
    4. Copy `<config_dir>/guest/` to `golden/<slug>-<date>.guest/` (`0700`/`0600`), with `macos` and `runtime-ready.json` beside it, as P1 does for Tahoe. Remove the instance's config dir.
    5. `chmod 0444` the image file. One ledger line covers the three (remove: `rm -rf` of each).
  - `seed <name> <slug> [<dir>]`: makes `<dir>/<name>/` (default dir `~/Working_2/.quince-dev/t2/inst`; a lane passes `~/Working_2/.quince-dev/t2/lane-<x>/inst`, so names may repeat across lanes without sharing a folder):
    - `disk.qcow2` = `$Q create -f qcow2 -F qcow2 -b <golden>`, where `$Q` is `~/Working_2/.quince-dev/toolchains/reims/bin/qemu-img` (absolute; never `/usr/bin/qemu-img`; the test sets `QUINCE_T2_QEMU_IMG` to its stub) and `<golden>` is the single `golden/<slug>-<date>.qcow2` file (P1's layout for Tahoe, J15, and `freeze`'s for Sequoia and Sonoma);
    - copies of `opencore.qcow2`, `OVMF_CODE.fd` and `OVMF_VARS.fd` from the **matching** `golden/<slug>-<date>.fw/` (`OVMF_VARS.fd` writable `0600`: NVRAM is per instance; round 6 I2);
    - `vm.toml` from A1's template shape with `name = "<name>"`, `memory_mib = 8192`, `cpus = 2`, and `ssh_port` = the first port from 54222 that is free (`ss -ltnH`) and named by no `vm.toml` under `<root>/runtime/reims-ctl/vms/*/` or any `inst/*/`. An in-place `vm.toml` is the user's, so the route keeps its port.

    Then `quince --import-in-place <name> <dir>/<name>`, which registers it in the root's reims-ctl registry (`REIMS_CTL_CONFIG_DIR`, round 6 I9). Then copy the golden `.guest/` into `<root>/runtime/config/instances/<name>/` (`guest/`, `macos`, `runtime-ready.json`). No repair is needed.
  - `lane up <x> <slug>` (`x` = `b` or `c`): seeds lane `x` (with `seed`'s golden layout) and starts its `quinced` through P2's env (J17, J16).
    - `eval "$(tests/t2/quince-t2-env.sh <x>)"`-style: the script sources P2's env for lane `x` (its `QUINCE_ROOT`, XDG dirs, port override and unit name `quinced-<x>`), plus the T2 env's `QUINCE_REIMS_KERNEL_70=1`.
    - `seed quince-<x> <slug> ~/Working_2/.quince-dev/t2/lane-<x>/inst` into that root: the instance is named `quince-<x>` (round 6 I1: reims-ctl's QMP fallback path is `$XDG_RUNTIME_DIR/reims-ctl/<name>.qmp`, so lanes never share a VM name), 8192 MiB, 2 vCPU, the SSH port of P1's lane recipe (I24); `quince --set-default quince-<x>`; `[runtime] graphics = vmware-svga` in the lane's `quince.conf`. Lanes never own the reims display. The `macos` file carries the version, so `quince-b` may hold Sequoia.
    - The daemon start is P2's (unit `quinced-<x>`, P1 V1's properties including both `UnsetEnvironment` lines, which P3 W0 removes for lane `a` only). Then `quince true`, up to 15 min.
    - It refuses when 3 `qemu-system-x86_64` processes already run, when `MemAvailable` − 8 GiB < 12 GiB, or while `.quince-dev/t2/disk.lock` is held by another process (`flock -n`). When the lane's `quinced` exits or does not answer `/api/health` on the lane port within 60 s (J16 missing: it takes 17621, which lane `a` holds), it prints "lanes need P1's test-only port override", removes the overlay and exits 3.
  - `lane env <x>`: prints P2's `export` lines for lane `x`, so `eval "$(quince-t2-lane.sh lane env c)"` makes `quince`, `curl` and `tests/t2/quince-conformance.sh` talk to lane `c`.
  - `lane run <x> <cmd...>`: `quince <cmd...>` with lane `x`'s env.
  - `lane down <x>`: `quince --shutdown` with the lane env, `systemctl --user stop quinced-<x>`, then delete the overlay and `~/Working_2/.quince-dev/t2/lane-<x>` (ledger remove).
  - `disk <cmd...>`: runs `<cmd>` under `flock ~/Working_2/.quince-dev/t2/disk.lock`. Every [disk] step goes through it.
- `quince-t2-lane.sh` builds on P2's `quince-t2-env.sh` and never duplicates it: the env, port and unit name come from P2's script.
- `storage_move_t2` on Linux: the same subcommands as beta.1. `crash=<step>:<n>` becomes `kill(getpid(), SIGKILL)`. `<windows.h>` and the `TerminateProcess` include go. It only ever runs on an isolated root `~/Working_2/.quince-dev/t2/move-root`.

- [ ] **Step 1: Write the failing test.** `quince-t2-lane-tests.sh` with stubs:
  - `lane up a tahoe` and `lane up d tahoe` → exit 2 (only `b` and `c`; lane `a` is the T2 `quinced`);
  - with a stub `/proc/meminfo` showing `MemAvailable: 18000000 kB`, `lane up b tahoe` → refused ("12 GB");
  - with 3 stub QEMU pids → refused;
  - `freeze` across two stub devices → refused;
  - `freeze` of a stub instance → `golden/sequoia-<date>.qcow2` (mode `0444`) plus `golden/sequoia-<date>.guest/` (with `macos`) plus `golden/sequoia-<date>.fw/` holding the stub VM's three firmware files byte for byte (mode `0444`), and no `golden/sequoia-<date>/` dir;
  - `seed x sequoia` copies its firmware from `golden/sequoia-<date>.fw/`, never from a `tahoe-*.fw/` or a VM dir (stub files with distinct contents tell them apart);
  - `seed x tahoe` writes `vm.toml` with `memory_mib = 8192` and a `-b` overlay command in the stub `qemu-img` log;
  - `lane env c` prints P2's lane-`c` exports (a stub `quince-t2-env.sh` that echoes `QUINCE_ROOT=.../t2/lane-c/data/quince` and `QUINCE_DEV_API_PORT=17641`) and no `WAYLAND_DISPLAY`;
  - `lane up b tahoe` with a stub `quinced` that exits at once (an override it does not know) → exit 3 with "lanes need P1's test-only port override", and the overlay is removed;
  - `lane up b tahoe` with stubs that work → the stub `systemd-run` log has `--unit=quinced-b` and both `UnsetEnvironment` properties, the stub `quince` log has `--import-in-place quince-b` and `--set-default quince-b`, and the overlay lies under `t2/lane-b/inst/quince-b/`.
- [ ] **Step 2: Run.** Expected: FAIL (no script).
- [ ] **Step 3: Implement** the script and the `storage_move_t2` port. `cmake --build build --target storage_move_t2` succeeds.
- [ ] **Step 4: [T2] Tahoe golden check.** J15's golden exists, is mode `0444` and is in the ledger, with its `.guest/` and `.fw/` (round 6 I2); `qemu-img info -U` (the toolchain `qemu-img`) shows no backing file. If it is missing, record "T2 blocked (P1 V1 Step 4b)" in STATUS; do not freeze the G3 gate disk (it lacks the `wsm` user and Quince's key).
- [ ] **Step 5: Verify.** The full suite is green.
- [ ] **Step 6: Commit** `test(t2): golden-image lanes and the storage-move crash runner on Linux`.

### Task V1: [T2] Version spike: Sequoia 15 and Sonoma 14 (WSMac V2; ruling-macos-versions)

**Blocked until** S0 Step 4 (a) confirms that both downloaded installers exist. Each install is **[disk] [solo]**: one at a time, no lanes up, no builds, host idle (L-18).

**Files:** `docs/roadmap/reports/P4.md` (spike section), `src/wsm-runtime/src/macos_profile.cpp` (measured sizes), `docs/roadmap/limitation.md`. If the spike picks the catalog patch: `packaging/patches/reims-ctl-macos-catalog.patch` and P1 Q1's build script (it gets the patch in its list).

- [ ] **Step 1: Space and installer check.** `df -B1 ~/Working_2` must show at least 60 GB free per version, and `~/Working_2/.quince-dev/data/installers/{sequoia,sonoma}/macOS-*-online-installer.dmg` must exist (approved and downloaded 2026-12-11). Otherwise stop.
- [ ] **Step 2: Try the catalog path.** Run `reims-ctl create spike-seq --macos sequoia --offline ...` with the T2 env (no download yet: it fails fast if the catalog lacks it). Record the exit and the message.
- [ ] **Step 3: Install Sequoia** through the product (P1 K5's online-installer path, round 6 C2). First the agent links `~/Working_2/.quince-dev/data/installers/sequoia/macOS-Sequoia-online-installer.dmg` into the T2 root's `runtime/reims-ctl/installers/` and writes its `macOS-Sequoia-online-installer.dmg.sha256` sidecar with `sha256sum` (checked against the ledger's prefix and suffix; ledger line, remove: `rm -f` of the link and sidecar). Then the **owner** runs `quince --install --version sequoia --name sequoia-g --allow-unsupported --accept-license` (agents never accept Apple's licence; HUMAN-QUEUE). The VM network is on (K5 passes `--network true` for an online installer): macOS downloads from Apple during the install. reims-ctl first writes the DMG's raw copy `installer.img` into the VM dir (create.rs:771, about 2.7 GB for Tahoe's), part of this step's [disk] write. Record:
  - which create path the provisioner used (`runtime.log`: `create sequoia-g --installer "<link>" … --graphics vmware-svga --network true` expected; `--macos` only if the catalog had it);
  - the macOS download size and time during the install, and the total time;
  - `provision.log` on any failure, using WSMac's run-book capture list (WSMac P3 V2 run book, step 5, with Linux paths).
- [ ] **Step 4: Checks on success** ([lane0]):
  - `quince -l -v` shows `sequoia-g  ...  sequoia  fallback`;
  - `quince sw_vers` prints 15.x;
  - QEMU's argv has the `vmware-svga` device and no reims device;
  - `quince open -a Calculator` and `-a TextEdit` each stream as a GNOME window (P3), and draw and take input. Record the `presented` rate from `/api/stream/windows` (P3 W2; the bench tool `quince-bench` is P5's and not required).
- [ ] **Step 5: Freeze** `quince-t2-lane.sh freeze sequoia-g sequoia` ([disk]).
- [ ] **Step 6: Sonoma**, Steps 2 to 5 again with `sonoma` / `sonoma-g`. `sw_vers` prints 14.x.
- [ ] **Step 7: Decide and record** in the report, with evidence:
  - (i) **P1 K5's `--installer` path with the online installer works for both**: no reims-ctl patch. `supported = true` stays for both. This is the expected result: WSMac shipped the `--installer` path, and G3 created `quince-gate` from the Tahoe online DMG the same way.
  - (ii) **Only a catalog entry works**: write `reims-ctl-macos-catalog.patch` (the `reims_util.rs` catalog plus its test), add it to Q1's patch list with its SHA-256, and HUMAN-QUEUE the rebuild.
  - (iii) **Neither works**: `supported = false` with the exact reason in L-405.

  Update the measured sizes in `macos_profile.cpp` and run the full suite.
- [ ] **Step 8: Commit** `feat(versions): Sequoia and Sonoma on Linux from T2 evidence; golden images`.

### Task T2: [T2] Instance and CLI suites, version matrix

The P2 env (`quince-t2-env.sh`) applies, with the T2 `quinced` running from the P4 worktree. The matrix:

| Suite | Tahoe (lane `a`) | Sequoia (lane `b`) | Sonoma (lane `c`) |
|---|---|---|---|
| Instance suite (Steps 1-9) | yes, with [gpu] in Step 2 | yes | yes |
| CLI suite (P2 `quince-conformance.sh`, Step 10) | yes | yes | yes |

**Lanes (J16, J17).** Tahoe runs on lane `a` (the T2 `quinced`, reims display; "lane0" in the tags). Sequoia runs on lane `b` and Sonoma on lane `c`, each through `eval "$(quince-t2-lane.sh lane env <x>)"` against its own `quinced`, at the same time as lane `a`, with 2 vCPU each (lane `a` drops to 2 vCPU while three run). Inside a lane, "[lane0]" in the step text below means "this lane's `quinced`", `quince-default` means that lane's default instance (`quince-<x>`, round 6 I1), and `seed` puts its in-place folders under the lane's own `t2/lane-<x>/inst/` (lane `a`: `t2/inst/`), so the same `<v>-a` name in two lanes never shares a folder. Every [disk] step still takes the disk lock, so exports, imports and clones of different lanes queue one after the other while the other lanes run their non-disk steps. [solo] steps (Tahoe Step 6) need lanes `b` and `c` down. Without J16, Steps 1-10 run one version at a time on lane `a` (Step 11).

Each version's run starts from `seed <v>-a <v>` (in its lane's root).

- [ ] **Step 1 [lane0]: list and default.**
  - `seed <v>-a <v>`; `quince -l -v` shows it with the right MACOS and GPU columns;
  - `quince --set-default <v>-a`; `quince sw_vers` shows the version;
  - `quince --set-default quince-default`.
- [ ] **Step 2 [lane0] (Tahoe also [gpu]): one VM at a time.**
  - Start `<v>-a` (`quince true`). `quince --set-default quince-default` and `--clone <v>-a x` each give exit 5 with the one-VM or "Stop" text.
  - On Tahoe: QEMU uses the reims device and System Information shows Metal. On the others: the fallback display.
- [ ] **Step 3 [lane0]: snapshots.** `quince --shutdown`; `--snapshot <v>-a clean`; boot; `quince touch ~/after`; `--shutdown`; `--restore <v>-a clean`; boot; `quince ls ~/after` fails; `--snapshot-delete <v>-a clean`. These write the overlay only, so they are not [disk].
- [ ] **Step 4 [lane0] [disk]: export.**
  - `quince --export <v>-a ~/Working_2/.quince-dev/t2/exp/<v>.tar` (ledger).
  - `tar -tvf` shows six `-rw------- 0/0` members.
  - Record the size and time. Tahoe on this HDD is expected to take tens of minutes.
- [ ] **Step 5 [lane0] [disk]: import and checksum.**
  - `quince --import <v>-b <tar>` gives exit 0. `quince -l -v` lists `<v>-b`, not ready, with the repair hint.
  - Damage a copy of the tar (`printf x | dd of=<copy> bs=1 seek=<offset of vm.toml data> conv=notrunc`), then `quince --import <v>-c <copy>` gives exit 1 with "The export is damaged" and no `<v>-c` folder.
- [ ] **Step 6 [lane0] [solo]: repair** (Tahoe only). `quince --repair tahoe-b`, with the host idle and the lanes down. `--set-default tahoe-b`; `quince uname -a` works; set the default back.
  - Sequoia and Sonoma skip the repair: its Recovery path is covered by V1's installs. They check `<v>-b` boots to the login window with a QMP screendump that is not black ([lane0]).
- [ ] **Step 7 [lane0] [disk]: clone.**
  - `quince --clone <v>-a <v>-c2`. `quince -l -v` lists it, with a different SSH port from `<v>-a`.
  - Set it as default: `quince uname -a` gives no host-key prompt. `quince scutil --get LocalHostName` equals the source's (record it, L-404). Set the default back.
- [ ] **Step 8 [lane0]: per-instance apps.**
  - On `<v>-a` as default: `POST /api/apps/add-builtin {"path":"/System/Applications/Chess.app"}` with `curl` and the API token, as P1 V1 calls the API. Then `--set-default quince-default`: the library (`GET /api/apps`) does not list Chess.
  - Back on `<v>-a`, it lists it.
  - The share is the same global `~/Quince-share` in both (`quince ls /Volumes/Quince-share`).
- [ ] **Step 9 [lane0]: unregister.**
  - `quince --unregister <v>-c2`, then `<v>-b`, then `<v>-a`. The in-place folder `.quince-dev/t2/inst/<v>-a` still exists afterwards (L4). Then delete it with `seed`'s ledger remove line.
  - `quince --unregister quince-default` with others present gives 409 `Set another default first.`
- [ ] **Step 10 [lane0]: CLI suite.**
  - Run `tests/t2/quince-conformance.sh` (P2) against a fresh `seed <v>-cli <v>` set as default. Record pass and fail per case.
  - **[owner]** Lane 0 only (review r6 X-I8: it edits the owner's real `~/.ssh/config`): a HUMAN-QUEUE entry asks the owner to run `quince --integrate` once, with a ledger line (remove: `quince --integrate --remove`), as P2 F2 does; then the agent checks `ssh quince-<v>-cli true` gives 0 (J11). The owner runs the undo after Step 13. Agents test only P2 F2's sandboxed `--integrate` (T1, `$TMPDIR` home).
  - Set the default back and unregister.
- [ ] **Step 11 [par]: lane checks while lane `a` works.**
  - With J16: `lane up b sequoia` and `lane up c sonoma` before Step 1 (once P4 V1 froze their golden images; until then P2's rule applies and they run as extra Tahoe lanes for the instance suite only), then Steps 1-10 in each lane as above. On each lane: `lane run <x> sw_vers`, `lane run <x> 'system_profiler SPDisplaysDataType | head -20'` (fallback adapter), and `curl` of that lane's `/api/instances` shows `"graphics":"vmware-svga"`. Then `lane down b`, `lane down c`.
  - Without J16: no lanes (`lane up` exits 3); the versions run one after the other on lane `a`, and the report says "lanes not used: P1 override missing".
  - Record that the host stayed at ≥ 12 GB `MemAvailable` (`free -g` every minute into the report), the wall time of the whole matrix against the one-lane estimate, and that lane `a`'s Step 2 still passed.
- [ ] **Step 12 [disk] [solo]: storage-move crash runner.** Run on its own root, with no VM running anywhere:
  - `storage_move_t2 setup ~/Working_2/.quince-dev/t2/move-root <storage> 2048`;
  - `move ... crash=file:3`, then `resume`;
  - `move ... cancel=40`;
  - `rollback`, `prove`, `cleanup`.

  Each state matches the dynamic-resources V2 expectations. A symlink planted inside the old copy that points to `$HOME` leaves `$HOME` untouched after cleanup. Delete the root (ledger).
- [ ] **Step 13: Report.** Write the matrix results, times and sizes into `docs/roadmap/reports/P4.md`. Every failure becomes an L-4xx row or a STATUS follow-up. Commit `docs(p4): T2 instance and CLI suites, version matrix`.

### Task Z1: Phase verification, report, PR

**Files:** `docs/roadmap/reports/P4.md`, `docs/roadmap/STATUS.md`, `docs/roadmap/limitation.md`, `CHANGELOG.md`, `docs/roadmap/HUMAN-QUEUE.md`, `docs/quince-analysis/porting-map.md`

- [ ] **Step 1: Clean build and full T1.** `rm -rf build`, configure, build, full ctest. Record the counts.
- [ ] **Step 2: Done-when** (spec §7 P4): WSMac's P3 instance tests pass on Linux:

  ```bash
  ctest --test-dir build --output-on-failure -R '^wsmac_(vm_paths|vm_toml|reims_args|gpu_choice|macos_profile|recovery_robust|instance_archive|instance_snapshot|resource_change|wsmd_routes_instances|cli_args|cli_control)_tests$'
  ```

  Then run the CTest name P1 gave `tests/wsmac-pick-disk-tests.sh` (WSMac R2). Expected: all pass, with none missing from the list (`ctest -N` names each one).
- [ ] **Step 3: Porting map.** `grep -E '\| (port|replace) \| P4 \|'`: every row carries `P4 done`. `scripts/porting-map-check.sh` exits 0.
- [ ] **Step 4: Review.** One review of the whole branch (`superpowers:requesting-code-review`). The Review Focus list is the reviewer's checklist. Fix the findings, each with its own commit.
- [ ] **Step 5: Report** `docs/roadmap/reports/P4.md`:
  - the changes per task;
  - the tests by tier, with commands;
  - the T2 matrix (from T2);
  - the V1 decision;
  - the decisions: format 1 kept plus the optional checksums, the GNU-tar checks, the one-VM rule kept, global shares, no `-d`, the storage move in P3, the lanes with their own `quinced` through P1's test-only override.

  Update `limitation.md` (L-401 to L-40x), STATUS and the `CHANGELOG.md` Unreleased section.
- [ ] **Step 6: Commit and PR.** Commit `docs: P4 report`. Push. Build the PR body in `~/Working_2/.quince-dev/tmp/p4-pr-body.md`: the report, then a blank line and the PR attribution line from the session instructions (so the attribution line is never committed; review r6 P4-M3). Then run `gh pr create --base main --head phase/P4-instances --title "P4: instances and macOS versions" --body-file ~/Working_2/.quince-dev/tmp/p4-pr-body.md`. Do not merge.

## Decisions for the owner (my calls; S0 records each in HUMAN-QUEUE, and the P4 report repeats them)

1. **One running macOS per `quinced`, as in WSMac.** The 46 GB, 8-thread host could hold 3 × 8 GB guests, but running several at once in the product would need, per instance:
   - a socket dir and `GuestLink`;
   - a WebDAV mount and a port forwarder;
   - a per-command instance choice.

   That is a redesign, not a port. Parallel VMs are used for testing only (T0 lanes). If you want concurrent instances in the product, that is a new spec item after P4.
2. **No `quince -d <name>`.** WSMac P3 decided against it; `--set-default` switches the instance. Adding it later means a per-request instance in every route.
3. **Optional SHA-256 checksums inside `wsmac-instance.json`**, verified on import. Exports stay WSMac format 1 and stay interchangeable both ways. Checksums show damage only (L-402); signing exports is not planned.
4. **Lanes run their own `quinced`** (ruling round 5, 3). P1 provides a dev/test-only override of the API port and daemon lock, scoped to `QUINCE_ROOT` and never in the installed unit (J16), and P2's `quince-t2-env.sh <lane>` sets lanes `b` (API 17631) and `c` (API 17641) up with units `quinced-b` and `quinced-c` (J17). P4's `quince-t2-lane.sh` seeds golden overlays into those lanes, so the instance and CLI suites run for Sequoia and Sonoma in parallel with Tahoe on lane `a`. The product is unchanged: one running macOS per `quinced`, and the installed unit never sets the override.
5. **Version spike outcome (V1).** The expected result is that WSMac's `--installer` path works with no reims-ctl patch. If a catalog patch is needed, it becomes a local patch in P1 Q1's build, like L-001's.
6. **Golden images keep guest secrets** (a key, a password and `known_hosts`) in `.quince-dev/vms/golden/*.guest/` (`0700`, gitignored area, ledgered). This lets seeded instances skip repair. They are test accounts only.
7. **Downloads** (review r6 P4-M2). The approved files are reims-util online (recovery) installers, 0.84 GB (Sequoia) and 0.75 GB (Sonoma), already downloaded (S0 Step 4 (a)); the owner approved both on 2026-12-11. The install itself downloads macOS from Apple (about 14.6 GiB for Sequoia, 12.7 GiB for Sonoma: the profiles' sizes), so V1 runs with the VM network on.
8. **Ownership changes.** `storage_move_t2` and `wsmac_resource_change_tests` stay P4 rows, although their code moved to P3 (D1, G1). `instance_snapshot` (beta.1) is claimed by P4. (`scripts/p4-acceptance.ps1` is already `delete | P0` in the map: nothing to assign; review r6 O-M5.)

## Self-review (plan round 6, 2026-12-11; re-run after the round 6 fixes)

1. **Rulings.** Round 5: P1's test-only port and lock override (J16) with P1's names and the per-root socket dir; T0's `lane up` seeds P2's lanes `b`/`c` (J17); T2 runs Sequoia and Sonoma beside Tahoe; the product's one-VM rule stays (R1, L-401); no Python; kernel wording follows P8; `instance_snapshot` and the snapshot routes are P4's. Round 6: one GPU contract, P1 owns `reims_metal` and `graphics_for`, V2 only adds `graphics` to `/api/instances` and checks the start path (C3); seeded and frozen images carry `.fw/`, `seed` copies the matching one (T0; I2, P4-I1); lane instances are `quince-b`/`quince-c` and register through `--import-in-place` (T0; I1, I9); lane `a` keeps P1's I20 dirs (J17; I10); V1 installs from the online installers through P1 K5 with the network on (V1, S0, decision 7; C2); `--integrate` is an owner step (T2 Step 10; I8); `qemu-img` comes from `tool_path` (R1, Tech Stack; I7).
2. **Coverage.** "P4 rows" lists every `port`/P4 row of the beta.1 map; the A2 rows exist and S0 only checks them; T0's two new files have `builds` rows; `storage_move.*` moved to P3 (D1); `scripts/p4-acceptance.ps1` is `delete`/P0 and not assigned.
3. **Type consistency.** `graphics` values `reims-vgpu`/`vmware-svga` match P1 K5, P3 B1 and C1's GPU column (labels "reims Metal"/"fallback" derived); `create_args` and `set_graphics_args` signatures match P1 (J2); lane ports 17631 (`b`) and 17641 (`c`) match P2's B4 and P1's I23; lane names `a`/`b`/`c`, dirs `t2/lane-<x>` for `b`/`c` and the I20 dirs for `a` match P1, P2 and P3; J16's names match P3's J23.
4. **Review Focus.** Unchanged in substance; item 5 now names `reims-vgpu` and `graphics`. The lane harness's refusals and the `.fw/` match are pinned in T0 Step 1.
5. **Resolved.** Rulings 5b and 6: lanes `a`, `b`, `c`; per-root socket dir from P1; the golden layout is `<slug>-<date>.qcow2` + `.guest/` + `.fw/` for every version. P4-M1 (J1/J2 sources), P4-M2 (decision 7), P4-M3 (PR body in `.quince-dev/tmp`), O-M4, O-M5 and X-M3 are fixed in place.
