# Dynamic VM resources: storage location, disk size, memory and CPU — design

**Date:** 2026-12-08. **Branch:** `feature/dynamic-resources` (from `origin/feature/settings-fda` `efa53ca`). **Status:** owner decisions D1 to D6 taken on 2026-12-08 (section 7); T1 implementation on this branch. The UI is built separately on the API in section 8.

**Owner request (2026-12-08):** "Some VM-like software do not allow changing storage location, storage capacity or memory, I want to have that dynamically."

**Plan:** [../plans/2026-12-08-dynamic-resources.md](../plans/2026-12-08-dynamic-resources.md).

## 1. Answer in short

| Change | Live (VM running)? | WSMac's answer |
| --- | --- | --- |
| Move storage (VM folders, installers, temp) | **No.** | Needs every VM stopped. One job: copy with SHA-256 check, switch the junctions, check the first start, then delete the old copy. It can resume after a crash and can be cancelled until the switch. |
| Grow the disk | **Not for the shipped path.** On the host, a live grow may work on virtio (QMP `block_resize`), but whether macOS sees the new size is not proven. On SATA (AHCI), macOS cannot see it. | Needs the VM stopped: `qemu-img resize` offline. The APFS grow (`diskutil apfs resizeContainer … 0`) then runs over ssh at the next boot. WSMac can do "restart now" for the user. A live grow is a T2 probe only (plan Task P1). |
| Shrink the disk | No. | **Not supported.** The qcow2 is thin, so a smaller virtual size gives no host space back. The existing "Free up space" compaction (`/api/vm/compact`) does. |
| Memory, CPU | **No.** | "Dynamic" means no reinstall and no lost data. The change applies at the next start, or now through a restart the user agrees to. Nothing in this stack can add RAM or CPUs to a running macOS guest (section 4). |

In every case the user does not reinstall. The VM's data stays, and the only cost is a restart.

## 2. Facts from the source

All reims-ctl references are to reims-vgpu `3731afd9b` (`H:\Coding\gpu-src\reims-vgpu\crates\reims-ctl\src`). WSMac references are to `feature/settings-fda` `efa53ca`.

### 2.1 Where the files live

- WSMac runs reims-ctl with `XDG_DATA_HOME=<root>\runtime` (`reims_runner.cpp:26`). reims-ctl's data directory is then `<root>\runtime\reims-ctl` (`paths.rs:68-73`), and a new VM's folder is `<data>\vms\<name>` (`create.rs:138-140`, `207`). WSMac's `create_args` never passes `--dir` (`reims_args.cpp:38-46`).
- The registry (`<config>\vms.toml`) stores that `dir` path **as given, not canonicalized** (`create.rs:207`, `287`; `vm.rs:1093-1103`). So every VM that WSMac creates is registered as `<root>\runtime\reims-ctl\vms\<name>`, which passes through the junction.
- `select_runtime_storage` (`runtime_storage.cpp`) makes three junctions into `<picked>\WSMac-Runtime`: `runtime\reims-ctl\vms` to `vms`, `runtime\reims-ctl\installers` to `installers`, and `cache\tmp` to `tmp`. It writes the target to `runtime\config\storage-path.txt`. Today it refuses whenever any of the three already holds data ("Choose the storage location before downloading or creating a runtime").
- `VmPaths::vm_dir()` is fixed at `<root>\runtime\reims-ctl\vms\<name>` (`vm_paths.hpp`).
- In `vm.toml`, the disk, OpenCore and OVMF paths are relative to the VM folder: `disk = "disk.qcow2"`, `opencore.qcow2`, `OVMF_CODE.fd` and `OVMF_VARS.fd` (`create.rs:725-728`, `qemu.rs:813-831`). `Vm::path` joins a relative path to `dir` (`vm.rs:935-941`).
- The QMP socket is `<vm dir>\qmp.sock` when that path is shorter than 100 characters (`vm.rs:1027-1031`). On Windows, an AF_UNIX socket file is a reparse point. `qemu.pid` marks a running VM (`vm_paths.hpp`, `running_instance`).
- **Conclusion:** after a move, retargeting the three junctions is enough. `vms.toml` and `vm.toml` stay unchanged, because their paths go through the junction or are relative. The exception is an instance imported in place (`/api/instances/import-in-place`, `wsmd_routes.cpp:893-919`). Its registry `dir` lies outside the storage, so a storage move does not touch it, and the API reports it as "not moved".
- The storage is one location for all instances. Per-instance locations would need `VmPaths::vm_dir()` to follow the registry. That is out of scope; see owner decision D1.

### 2.2 How the disk is attached

- reims-ctl creates `disk.qcow2` with `qemu-img create -f qcow2 <size>M`: thin, with no preallocation (`create.rs:637-651`). The default size is 128 GiB (`create.rs:391`), and WSMac passes no `--disk-size`. The 40 GB+ is the file's real size, not the virtual size.
- Setup erases the disk with `diskutil eraseDisk APFS 'Macintosh HD' GPT <disk>` (`provisioner.cpp:804`). The layout is GPT: an EFI partition (s1), then **one APFS container as the last partition** (s2). Recovery is a volume inside that container, not a partition after it. So there is free partition-map space after the container for `resizeContainer` to grow into. To verify in T2: `diskutil list` on a WSMac guest.
- The controller: SATA (`ide-hd … rotation_rate=1`) at install. After install, WSMac trial-switches to virtio (`virtio-blk-pci`) and falls back to SATA if macOS does not boot (`runtime_host.cpp:248-272`, `wsm-profile`). So a given instance may be on either.
- reims-ctl adds `discard=unmap` **only on NVMe** (`qemu.rs:386-393`). WSMac adds `-set drive.disk.detect-zeroes=on -set drive.disk.l2-cache-size=32M` (`runtime_sockets.hpp:49`). On SATA and virtio, the guest's TRIM is therefore not passed to the image (QEMU's default is `discard=ignore`). `detect-zeroes=on` without `discard=unmap` stores zero writes efficiently but does not free clusters. WSMac returns host space with a zero-fill (`wsm-shrink.sh`) followed by `qemu-img convert -c … compression_type=zstd` (`RuntimeHost::compact`, `runtime_host.cpp:276-321`), scheduled by `/api/vm/compact`.
- Like `compact`, WSMac can run the bundled `<root>\runtime\reims-ctl\qemu\current\bin\qemu-img.exe` itself. reims-ctl has no resize verb (`cli.rs` `set`, `1357-1421`).

### 2.3 Memory and CPU

- On Windows, the q35 command line is `-machine q35,memory-backend=ram,max-ram-below-4g=1G`, `-object memory-backend-ram,id=ram,size=<mem>,share=on` (a pagefile-backed section in reims-vgpu's QEMU), `-accel whpx -m <mem>` and `-smp N,sockets=1,cores=N,threads=1` (`qemu.rs:285-330`; test `q35_on_windows_runs_on_whpx_in_shared_ram`, `qemu.rs:1281-1299`).
- `-m` has no `slots=`/`maxmem=`, and `-smp` has no `maxcpus=`. No `virtio-balloon` or `virtio-mem` device is added. `ICH9-LPC.acpi-pci-hotplug-with-bridge-support=off` is set.
- `reims-ctl set --memory/--cpus` saves `vm.toml` and prints "(at its next start)" when the VM runs (`cli.rs:1432-1437`). Validation: at least 2048 MiB and 1 to 256 CPUs (`vm.rs:675-681`).
- WSMac's `/api/settings/resources` limits: 2 to min(16, host) cores; 4096 MiB to `host − max(4096, host/3)`, capped at 64 GiB (`wsmd_routes.cpp:1258-1308`). On this 16 GB host (16384 MiB), the maximum is 10240 MiB. It answers `restart_needed` but does not restart.

### 2.4 The job lane

- `serial_job` jobs (VM start, stop, sleep, terminate, resources, storage dialog, update install, instance import and export) share one lane. A serial job of another kind gets 409. Setup refuses to begin while one runs, and a serial job refuses while setup runs (`wsmd_routes.cpp:323-352`, `job_runner.hpp`).
- `JobRunner` has no progress or cancel. Jobs report only `running`, `done` or `failed`.
- One VM runs at a time (`running_instance`, `one_vm_message`).

### 2.5 Share policy

- `share_protected_paths` covers `runtime_storage_path(root)` and the three junction paths, and compares final paths (`share_policy.cpp:353-357`). The WebDAV server checks these on every request.
- **Gap a move creates:** after the switch, `storage-path.txt` names the new target, so the **old copy (VM disks with the user's data) is no longer protected** until it is deleted. The design keeps it protected while the journal exists (M5).

## 3. Outside evidence

- **qemu-img** (<https://www.qemu.org/docs/master/tools/qemu-img.html>, read 2026-12-08):
  - "Never use qemu-img to modify images in use by a running virtual machine or any other process; this may destroy the image."
  - On grow: "you must use file system and partitioning tools inside the VM to actually begin using the new space".
  - On shrink: "you MUST use file system and partitioning tools inside the VM to reduce allocated file systems and partition sizes accordingly. Failure to do so will result in data loss!" `--shrink` is required.
  - WSMac does not rely on qemu-img's image locking on Windows. It checks that the VM is stopped itself.
- **diskutil** (`man diskutil`, mirrored at <https://ss64.com/mac/diskutil.html>, read 2026-12-08), `apfs resizeContainer`:
  - "You can specify a size of zero (0) to grow the targeted APFS Physical Store such that all remaining space is filled".
  - "Grows are constrained by the amount of partition map free space trailing the targeted or implied Physical Store".
  - "The operation is live, non-destructive, and does not mount or unmount any APFS Volumes".
  - Shrinks "are constrained by the amount of data usage by all APFS Volumes", which includes snapshots.
- **QMP `block_resize`** (QEMU QMP reference, `block-core.json`) resizes a running block device.
  - The guest learns of it only through its device model. virtio-blk raises a config-change interrupt (QEMU `hw/block/virtio-blk.c`, `virtio_blk_resize`). IDE/AHCI has no capacity-change event.
  - Whether Apple's x86 virtio-blk driver handles the config change is **not known**; plan Task P1 probes it. This is from QEMU's source layout, not re-read today; the local QEMU tree (`vendor/qemu`) is not checked out.
- **Memory hotplug** (QEMU `docs/memory-hotplug.txt`) needs `-m size,slots=n,maxmem=m` and a guest OS that supports ACPI memory hot-add (PNP0C80). CPU hot-add needs `maxcpus` and ACPI processor hot-add.
  - XNU has no ACPI memory or CPU hot-add support that we know of: no Mac model ships either feature. **Inferred, not tested.**
- **virtio-balloon:** Apple documents a balloon device for macOS guests only in Virtualization.framework (`VZVirtioTraditionalMemoryBalloonDeviceConfiguration`, Apple silicon). Whether x86 macOS has a guest driver is **not known**.
  - A balloon can only take memory away below the boot size. It never adds memory.
  - On Windows, the guest RAM is a shared pagefile-backed section. Whether QEMU can return ballooned pages to the host there (`ram_block_discard_range`) is doubtful. **Not verified.**
  - So even a working balloon would not meet "more memory without restart". It is not pursued, and plan Task P2 is an optional probe.

## 4. Decisions

- **R1 — memory and CPU: no live path.**
  - Live growth needs guest hot-add, which macOS lacks (inferred) and which reims-ctl's command line does not enable.
  - A balloon could only shrink, possibly without host benefit (section 3).
  - "Dynamic" therefore means "changed in Settings without reinstalling". The change applies at the next start, or now through a restart the user confirms.
  - The restart is graceful (`RuntimeHost::shutdown`). It is never forced without a second confirmation, because unsaved documents in Mac apps would be lost.
- **R2 — disk grow: offline only, with an automatic guest step.**
  - The VM is stopped; WSMac can stop and restart it with consent. Then WSMac runs `qemu-img check`, `qemu-img resize disk.qcow2 <bytes>`, and `qemu-img check` again.
  - It writes `<vm dir>\disk-grow-pending`. After the next successful ssh login, it runs the guest grow (section 5.2) and removes the marker.
  - A live `block_resize` is a T2 probe only (Task P1). It is adopted later only if macOS on virtio sees the new size without a reboot, and only for virtio instances.
- **R3 — no shrink.** The virtual size costs nothing on the host, because the qcow2 is thin. The real cost is the file's size, which compaction reduces. An APFS shrink can fail on snapshots, and a wrong truncate loses data (section 3). The UI offers "Free up space" instead, and the API refuses a smaller size.
- **R4 — no change to discard or TRIM now.**
  - Adding `-set drive.disk.discard=unmap` would let qcow2 reuse freed clusters, but would not shrink the file. Whether macOS TRIMs a virtio or QEMU-SATA disk without `trimforce` is unknown.
  - Compaction stays the way host space comes back. Plan Task P3 is an optional probe: `discard=unmap` plus `detect-zeroes=unmap` on a test instance, then a check of the guest's TRIM report (`system_profiler SPSerialATADataType`) and of the qcow2 allocation after a delete.
- **R5 — storage move: the whole storage, offline, copy then switch.**
  - Every VM must be stopped, because QEMU holds `disk.qcow2` open and the copy must be consistent.
  - The job copies to `<dest>\WSMac-Runtime`, verifies with SHA-256, switches the three junctions and `storage-path.txt`, and checks the first start. It deletes the old copy only after that start succeeds and the user confirms (owner decision D2).
  - On the same volume, three directory renames replace the copy: instant, with no extra space.
- **R6 — one lane.** Every new mutating job is a `serial_job`. No VM start, stop, resize, move or setup overlaps another. The restart inside a resources or disk job runs in that same job; it does not queue a second job.

## 5. Design

### 5.1 Storage move (`StorageMove`, new `storage_move.{hpp,cpp}` in wsm-runtime)

**Journal:** `<root>\runtime\config\storage-move.json`, written with tmp + rename. It holds `{state, from, to, same_volume, files:[{rel, size, sha256, done}], started}`. The states are `copying` → `copied` → `switching` → `switched` → `cleaning` → (journal removed).

**Pre-checks** (the route, before the job; each failure is a 400 or 409 with a clear message):

1. No setup running, no serial job running, and `running_instance(root)` empty. Any running VM gets 409 with `one_vm_message`.
2. The destination passes `select_runtime_storage`'s checks: absolute, local, not a drive root, not UNC, outside WSMac's root and the current storage.
   - Its volume is NTFS or ReFS (`GetVolumeInformationW`), because junction targets and AF_UNIX sockets need it; FAT32 also caps files at 4 GiB.
   - It is not a removable drive (`GetDriveTypeW == DRIVE_FIXED`); see D3.
3. **Share policy:** the destination is not equal to, under, or above any share root (`load_shares`, including the default `H:\WSMac-share`), and it is not under the user profile's protected paths. The storage folder must never be shared.
4. `<dest>\WSMac-Runtime` is missing, or empty, or holds only this journal's partial copy (on resume).
5. **Free space:** `available(dest) ≥ Σ sizes + max(5 GB, 10 %)`. This is skipped on the same volume.
6. In-place imported instances are listed in the answer as "not moved".

**Job steps:**

1. **Copy** (`copying`). Walk `from\{vms,installers}` without following reparse points.
   - Skip `*.sock`, `qemu.pid` and any other reparse point. Create `tmp` empty: it is a cache.
   - For each file, read in 8 MiB chunks, hash with SHA-256 (BCrypt, as `updater.cpp`'s `sha256_handle` does), and write to `<dest>\…\<rel>.part`. Then call `FlushFileBuffers`, rename to `<rel>`, and record `{size, sha256, done:true}` in the journal.
   - Progress is bytes done over the total. Cancel is checked between chunks.
2. **Verify** (`copied`). Re-read each destination file with `FILE_FLAG_NO_BUFFERING`, so the check reads the disk rather than the cache. Compare its size and SHA-256 with the journal. Equal bytes need no `qemu-img check` on the copy. A mismatch fails the job, leaves the source untouched, and marks that file to be copied again on resume.
3. **Switch** (`switching`). For each of the three links, when it does not already point at `to`, remove only the junction (`RemoveDirectoryW`) and create it to `to\<name>` (`junction()`, now shared from `runtime_storage.cpp`). Then write `storage-path.txt` with tmp + rename and set the state to `switched`. Each step checks the current target first, so it can be repeated.
4. **First-start check.** The user's next normal start, or "Start now", is the check. When macOS signs in over ssh from the new location (the window streamer's post-login hook), the journal gets `proven:true`.
5. **Clean up** (`cleaning`). This runs only when the user presses "Delete old copy" (D2), and only once the journal is `proven`. Delete only the files listed in the journal, with a walker that never follows reparse points (the `Remove-Stage` rule from L-13). Then delete the empty directories, then the journal.

**Same volume** (`same_volume`): steps 1 and 2 become `MoveFileExW(from\X, to\X)` for `vms` and `installers`, recorded one by one in the journal. There is no copy and no verify. Step 3 is the same.

**Crash and resume:** a journal in `copying`, `copied` or `switching` blocks VM start and setup (409: "A storage move is unfinished. Open Settings > Storage."). `GET /api/settings/storage` reports it.

| State at the crash | Resume | Roll back |
| --- | --- | --- |
| `copying` | Skip files marked `done` whose size matches; restart the others; delete `*.part`. | Delete the destination files listed in the journal, then the journal. |
| `copied` | Verify again. | Same as above. |
| `switching` | Finish the switch. | Not offered: finish first, then a move back is a new move. |
| `switched` or `cleaning` | Run the start check, then clean up. | — |

**Cancel:** allowed in `copying` and `copied`. It sets the job's cancel flag, and the job rolls back as in the table. After `switching` begins, cancel is refused (409); the switch takes milliseconds.

**Protection:** while a journal exists, `share_protected_paths` also returns `from` and `to`, so the old copy and the partial new copy stay out of WebDAV reach.

### 5.2 Disk grow (`RuntimeHost::grow_disk`)

**Validation** (route):

- The instance is installed (`ready_marker`) and not in setup.
- The new size is a whole number of GiB and greater than `qcow2_virtual_size`. A shrink is refused with "WSMac can't make the disk smaller. Use Free up space to give space back to Windows."
- The new size is at most the disk cap (D4). The cap is `resources.maxDiskSize` in `.wsmacconfig`: `<n>G` or `<n>T` (GiB, TiB), from 64G to 64T, default `2T`. Settings changes it through the existing `/api/settings/wsmacconfig`, which validates it, and it applies at once. An invalid value keeps the default and adds a warning.
- **Warning, not refusal:** when `new − file_size > free host space`, the answer sets `warn_overcommit:true`. The UI says the drive could fill up, which pauses macOS (issue #117 in `provisioner.cpp`).
- **Nearly full (D4):** `GET /api/settings/disk` sets `nearly_full:true` when the used size reaches 80 % of the virtual size.
  - While the guest is connected, the used size is the APFS container's (`df -k /System/Volumes/Data`: size − available), and `used_source` is `"guest"`.
  - Otherwise it is the qcow2 file's size, and `used_source` is `"host"`. This is a lower bound, because compaction compresses the file.

**Job** (`serial_job` kind `disk-resize`):

1. If the VM runs and `restart:true`: graceful `shutdown`, or fail with "macOS didn't shut down; save your work and try again". If it runs and `restart` is false: 409 "Stop macOS first, or let WSMac restart it."
2. Under `RuntimeHost::mu_`, recheck `pid()==0`. Run `qemu-img check -q disk.qcow2` and stop on any error.
3. Run `qemu-img resize disk.qcow2 <bytes>` (no `--shrink`, no preallocation) with a timeout of 10 min, then `qemu-img check -q` again. QEMU's qcow2 code writes any larger L1 table before it updates the header's size, so a crash should leave either the old size or the new one. This is from memory of `qcow2_truncate` and was not re-read. The second check confirms the result.
4. Write `<vm dir>\disk-grow-pending`.
5. If it was running before, or `restart:true`: start it again.

**Guest step** (window_streamer's post-login hook, beside the trim push; one try per boot; uses `guest_exec` with `sudo -n`):

```sh
C=$(diskutil info -plist / | plutil -extract APFSContainerReference raw -o - -) &&
S=$(diskutil apfs list -plist "$C" | plutil -extract Containers.0.DesignatedPhysicalStore raw -o - -) &&
D=$(diskutil info -plist "$S" | plutil -extract ParentWholeDisk raw -o - -) &&
yes | sudo -n diskutil repairDisk "$D" &&   # moves the backup GPT to the new end of the disk (T2 to confirm it is needed)
sudo -n diskutil apfs resizeContainer "$S" 0
```

- On success, delete the marker and log the container's new size.
- On failure, keep the marker, log the output, and show "macOS couldn't use the new space yet; it will try again at the next start." Unused space is harmless.
- Retry at most 3 boots, then stop and offer a diagnostics export.
- The script is a file in `src/wsm-guest/` and is tested like `wsm-pick-disk.sh` (bash tests with a fake `diskutil`).
- **The plist key paths need T2 confirmation.**

**Backup:** none by default. Copying a disk of 40 GB or more for a header change costs more than the risk. The two `qemu-img check` runs are the guard. The UI links to the P3 export for users who want a copy (D5).

### 5.3 Memory and CPU with restart

`POST /api/settings/resources` keeps its body and limits and gains `restart` (bool, default false):

- **Stopped VM:** saved; `applies:"next-start"`.
- **Running VM, `restart:false`:** saved; `applies:"next-start"`, `restart_needed:true` (today's behaviour).
- **Running VM, `restart:true`:** in the same job:
  1. Shut down gracefully.
  2. Save the new values.
  3. **Pre-start memory check:** `GlobalMemoryStatusEx.ullAvailPageFile` (available commit) must be at least the new memory + 1 GiB. QEMU's RAM is a pagefile-backed section (L-05). If it is short, restore the old values, start on them, and answer `ok:false` with "Windows has X GB free; close programs or choose less memory. macOS was restarted with its previous memory."
  4. Start. If the start fails, roll back to the old values and start again. Report both results.
  5. Answer `applies:"now"`.

The same pre-start memory check runs on every start with changed memory, so a value saved for the next start fails with the same clear message, not a QEMU allocation error.

Bounds stay as they are: 4 GiB minimum (macOS on this stack; reims-ctl allows 2 GiB), with Windows keeping max(4 GiB, a third). On the 16 GB host that is 4 to 10 GiB, and 2 to 16 cores (at most the host's count). GET answers `host_commit_free_mib` as well, so the UI can warn before saving.

### 5.4 JobRunner progress and cancel

`JobRunner::start` gains an overload whose work takes a `JobControl&`:

- `JobControl` has `progress(int percent, std::string stage)` and `bool cancelled() const`.
- `status(id)` adds `percent`, `stage` and `cancellable`. Existing jobs are unchanged.
- `POST /api/jobs/cancel {"id"}` sets the flag. It answers 409 when the job is not cancellable now. The move marks itself not cancellable from `switching` on.

### 5.5 API

The exact routes and shapes are in section 8. All values are validated at the route (trust boundary). Paths are UTF-8 JSON strings turned into `std::filesystem::path` with `u8path`. Instance scope follows `ctx.runtime.current()` (P3 `VmPaths`), as the resources and GPU routes do. A move covers every instance under the storage.

### 5.6 UX

| Setting | Label in Settings | When the VM runs |
| --- | --- | --- |
| Memory, CPU | "Applies at the next start" | Buttons "Save for next start" and "Save and restart macOS". The restart dialog says open apps will be asked to quit and unsaved work may be lost. |
| Disk size | "Needs macOS stopped. WSMac can restart it for you." | Same two buttons; the size field accepts larger values only; a link to "Free up space". |
| Storage location | "Needs macOS stopped." | Button disabled with "Stop macOS first"; shows the size to copy and the destination's free space; a progress bar and a Cancel button while copying; a "Delete old copy (N GB)" button after the first good start. |

## 6. Risks

- **Data loss on move.** It is guarded by: hashing and verifying before the switch; never touching the source until cleanup; cleanup that deletes only journal-listed files and never follows reparse points (L-13); and share protection of both copies while the journal exists.
- **Image damage on resize.** It is guarded by WSMac's own running check under the host mutex (not qemu-img's locks), `qemu-img check` before and after, and grow only.
- **A guest grow that fails** leaves unused space; it is retried and harmless.
- **Restart loses unsaved work.** Mitigated by graceful shutdown only, explicit consent, and no forced kill without a second confirmation.
- **Commit memory on a 16 GB host (L-05).** Mitigated by the pre-start commit check and the rollback.

## 7. Owner decisions (2026-12-08)

- **D1:** the whole storage moves, to fixed internal drives only. Two features are planned for later: a location per instance, and external drives. The API adds them without breaking changes, as optional fields on `POST /api/settings/storage/move`: `"instance"` and `"allow_removable"`. Until then, either field gets 400 "Not supported yet.", so an older wsmacd never ignores it silently.
- **D2:** the old copy is kept until the user presses Delete (`POST /api/settings/storage/cleanup`). Nothing is deleted automatically.
- **D3:** removable drives are refused (part of D1).
- **D4:** the disk cap defaults to 2 TiB and the user can change it with `resources.maxDiskSize` in `.wsmacconfig` (section 5.2).
  - A grow beyond the host drive's free space is allowed with a warning (`warn_overcommit`).
  - `nearly_full` warns at 80 % of the virtual size.
- **D5:** there is no backup before a grow. The UI links to export.
- **D6:** the live probes P1 to P3 are skipped. The restart-based model ships.

## 8. API for the UI

All routes need the API token, as every `/api/*` route does. Bodies are JSON (`content-type: application/json`).

- A **job** route answers `202 {"ok":true,"job":<id>}`. Poll `GET /api/jobs?id=<id>`. It answers `{"id","kind","state":"running"|"done"|"failed"}`, plus:
  - `result` when the state is `done`, and `error` when it is `failed`;
  - `percent` (0 to 100), `stage` (short text) and `cancellable` (bool), only for jobs that report progress.
- Errors found before a job starts answer `400` (bad value) or `409` (wrong state), as `{"ok":false,"error":"<user text>"}`. A failed job's `result` is `{"ok":false,"error":"<user text>"}`.
- `409 {"ok":false,"error":"Busy, try again."}` means another serial job, or setup, is running.

### Jobs

| Route | Body | Answer |
| --- | --- | --- |
| `POST /api/jobs/cancel` | `{"id":<job id>}` | `200 {"ok":true}`; `404` for an unknown id; `409` when the job is finished or not cancellable now |

### Storage

`GET /api/settings/storage`:

```json
{"ok":true,
 "path":"D:\\VMs\\WSMac-Runtime",   // current storage (where the junctions point)
 "used_bytes":45000000000,           // files under vms and installers
 "free_bytes":120000000000,          // free space on the storage's drive
 "running":null,                     // or the running instance's name
 "move":null,                        // or the move in progress, below
 "not_moved":["imported-x"]}         // instances whose folder lies outside the storage
```

The `move` object:

```json
{"state":"copying",
 "from":"H:\\WSMac-Runtime",
 "to":"D:\\VMs\\WSMac-Runtime",
 "proven":false,
 "old_copy_bytes":45000000000}
```

- `state` is `copying`, `copied`, `switching` or `switched`.
- `proven` turns true once macOS has signed in from the new location.

| Route | Body | When | Job result |
| --- | --- | --- | --- |
| `POST /api/settings/storage/move` | `{"destination":"<absolute folder>"}`; without it, the Windows folder picker opens | All VMs stopped, no move journal. `409` otherwise. `400` for a bad destination. | `{"ok":true,"path":"<dest>\\WSMac-Runtime","same_volume":bool}`. Progress; cancellable until `switching`. |
| `POST /api/settings/storage/move/resume` | `{}` | journal in `copying`, `copied` or `switching` | same as move |
| `POST /api/settings/storage/move/rollback` | `{}` | journal in `copying` or `copied` | `{"ok":true}` |
| `POST /api/settings/storage/cleanup` | `{}` | journal in `switched` and `proven` | `{"ok":true,"freed_bytes":N}` |

- **Destination rules (400):** absolute; local; not a drive root; not UNC; a fixed NTFS or ReFS drive; outside WSMac's folder and the current storage; not equal to, under, or above a shared folder; `<dest>\WSMac-Runtime` missing or empty; enough free space (used size + max(5 GB, 10 %)). On the same drive, no free space is needed.
- While a journal is in `copying`, `copied` or `switching`, `POST /api/vm/start` and `POST /api/setup/begin` answer `409 "A storage move is unfinished. Open Settings > Storage."`.

### Disk (selected instance)

`GET /api/settings/disk`:

```json
{"ok":true,"instance":"wsmac-default",
 "virtual_bytes":137438953472, "file_bytes":41000000000,
 "used_bytes":52000000000, "used_source":"guest",   // "guest" (APFS) or "host" (qcow2 file)
 "nearly_full":false,                               // used >= 80 % of virtual
 "host_free_bytes":90000000000,
 "max_bytes":2199023255552,                         // resources.maxDiskSize
 "running":true,
 "grow_pending":false,                              // macOS has not taken the new space yet
 "grow_failed":false}                               // gave up after 3 boots
```

| Route | Body | When | Job result |
| --- | --- | --- | --- |
| `POST /api/settings/disk` | `{"size_gib":160,"restart":false}` | `400` when the size is not an integer, not larger, or above the cap. `409` while setup runs, or while the VM runs with `restart:false`. | `{"ok":true,"virtual_bytes":N,"applies":"now"\|"next-start","warn_overcommit":bool}` |

`applies:"now"` means WSMac restarted macOS, and macOS takes the space at this boot. `"next-start"` means the VM was stopped, and macOS takes the space when it next starts.

### Memory and CPU (selected instance)

- `GET /api/settings/resources` keeps its shape: `{"cpus","memory_mib","host_cpus","host_mib","max_cpus","max_mib","running"}`. It adds `host_commit_free_mib`.
- `POST /api/settings/resources` takes `{"cpus":4,"memory_mib":6144,"restart":false}`. `restart` is optional and defaults to false. It is a job:
  - It answers `{"ok":true,"restart_needed":bool,"applies":"now"|"next-start"}`.
  - When a restart could not start macOS on the new values: `{"ok":false,"error":"…","restored":true}`. macOS then runs again on the old values.

### `.wsmacconfig`

`resources.maxDiskSize` (for example `2T` or `1536G`) is settable through `POST /api/settings/wsmacconfig {"key":"resources.maxDiskSize","value":"3T"}`. The existing route validates it, and it applies at once.

### `wsmac` CLI

| Command | Route |
| --- | --- |
| `wsmac --move-storage <folder>` | `/api/settings/storage/move` |
| `wsmac --move-storage --resume` | `/api/settings/storage/move/resume` |
| `wsmac --move-storage --rollback` | `/api/settings/storage/move/rollback` |
| `wsmac --move-storage --delete-old` | `/api/settings/storage/cleanup` |
| `wsmac --resize-disk <size>[G\|T] [--restart]` | `/api/settings/disk` |
| `wsmac --set-resources [--memory <n>[M\|G]] [--cpus <n>] [--restart]` | `/api/settings/resources`; an omitted value keeps the current one |

Exit codes: 0 done, 1 failed or refused (including 409), 2 usage, 5 busy ("Busy, try again."), 255 wsmacd unreachable.
