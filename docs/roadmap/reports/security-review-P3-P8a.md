# Security review: P3 (instances, headless install, setup robustness) and P8a (release basics)

- Worktree: `H:\Coding\WSMac-alpha`, branch `feature/alpha-integration`, tip `53233fa`.
- Scope: `git diff origin/main...origin/phase/P3-instances` (without the P8a part) and `git log origin/main..origin/phase/P8a-release-basics`.
- Out of scope (reviewed earlier): settings-fda, dynamic-resources, ui-plan (H1, M1, M2, L1, L3, L4), P1, P2.
- Method: read-only source review. Nothing was built, run or tested. reims-ctl behaviour was read from the reims-vgpu checkout at `3731afd9b13416a24f74ec27a90b3913aef2dcc0` (`H:\Coding\gpu-src\reims-vgpu`), the `REIMS_REV` that `docs/reims-ctl-contract.md` describes. The shipped reims-ctl binary comes from WSM 0.2.6 instead (see L2).
- Fixes (2026-12-09, branch `feature/alpha-integration`): one commit per finding, `03c5cfd..8dfe528`; each finding has a **Fixed in** line. Host-only: unit and script tests, no VM run.

## Summary

| ID | Severity | Topic |
| --- | --- | --- |
| H1 | High | An imported export runs its own QEMU environment, paths and disk-image references on the host |
| M1 | Medium | The import checks member names but not member types (symlinks and hard links) |
| L1 | Low | The QEMU ship gate pins one file; other shipped QEMU binaries, DLLs and firmware are not pinned |
| L2 | Low | The release ships WSM 0.2.6's reims-ctl and reims-util, not the pinned-source build |
| L3 | Low | Unpinned release tools: Inno Setup from Chocolatey, MSYS2 base update |
| L4 | Low | Unregistering an instance imported in place deletes the whole user folder |
| L5 | Low | An export carries host details and the guest's auto-login password; the help text says it does not |
| L6 | Low | Stick-copied Recovery scripts are not integrity-checked and are found on any volume |
| L7 | Low | Release assets are unsigned; SHA256SUMS sits next to them (known, L-115) |

## High

### H1. An imported export runs its own QEMU environment, paths and disk-image references on the host

- **Where:**
  - `src/wsm-runtime/src/instance_archive.cpp:125-154`: `import_instance` extracts the archive's `vm.toml` and changes only its `name` line (`:142-152`).
  - `src/wsm-runtime/src/wsmd_routes.cpp:906-935`: the import routes register that `vm.toml` with reims-ctl unchanged.
  - reims-ctl at `REIMS_REV`:
    - `crates/reims-ctl/src/qemu.rs:243-258` puts `[gpu] driver_file` into `VK_DRIVER_FILES`/`VK_ICD_FILENAMES` and every `[extra_env]` entry into QEMU's environment.
    - `vm.rs:935-941` uses absolute `disk`, `opencore` and `firmware_vars` paths as they are.
    - `extra_args` reaches QEMU's command line.
  - `src/wsm-runtime/src/runtime_host.cpp:268-274`: WSMac replaces `extra_args` only when two substrings (`.../cap.sock`, `l2-cache-size=32M`) are missing from the whole file. A comment line holding them keeps the archive's list. `[extra_env]`, `[gpu]` and the disk paths are never reset.
- **Scenario:** a user imports a `.tar` from someone else. The export format is meant to be shared: the CLI says "no keys or passwords are exported".
  - The archive's `vm.toml` holds `[extra_env] VK_DRIVER_FILES = '\\host\share\icd.json'` or a `[gpu] driver_file` with that value. At the next start, the Vulkan loader in `qemu-system-x86_64.exe` loads the DLL that this manifest names. That is arbitrary code execution as the user.
  - Alternatively, `disk = 'C:\Users\victim\...'` with `disk_format = "raw"`, or an extra `-drive file=...` in `extra_args`. Either one gives the archive author's guest OS read-write access to a host file.
  - The qcow2 members are also unchecked. A `disk.qcow2` or `opencore.qcow2` with a backing file, or a qcow2 external data-file, makes QEMU open a host path the author chose. A UNC path also leaks the user's NTLM hash. A later `--export` (`qemu-img convert`) would copy a backing host file into the new tar.
- **Impact:** code execution on the host, or host file read and write, from opening an untrusted export.
- **Fix:**
  1. Do not take `vm.toml` from the archive. Write a fresh one from WSMac's defaults (the shape `create` gives).
  2. Copy over only plain, range-checked values such as cpus, memory and display, and only if wanted.
  3. Fix `disk`, `opencore` and `firmware_vars` to the relative member names. Drop `extra_args`, `[extra_env]`, `[gpu]`, USB and host-disk tables.
  4. Run `qemu-img info --output=json` on both qcow2 members. Refuse any format other than qcow2, any `backing-filename`, and any `data-file`.
  5. Check that `OVMF_VARS.fd` has the expected size.
  6. Make the `apply_profile` check parse `extra_args` instead of searching the whole file for substrings.
- **Fixed in:** `03c5cfd`. `import_instance` writes a fresh `vm.toml` from WSMac's template (the shape `reims-ctl create` writes: relative `disk.qcow2`, `opencore.qcow2`, `OVMF_CODE.fd`, `OVMF_VARS.fd`; no `extra_args`, `[extra_env]` other than WSMac's `REIMS_VGPU_WINDOW = "0"`, `[gpu]`, USB or host-disk tables). Only cpus (2-16), memory (4096-65536 MiB), a well-formed MAC and an SSH port >= 1024 are taken from the export's. Both qcow2 members must have a qcow2 v2/v3 header with no backing-file offset and no external-data-file bit (checked before qemu-img opens them), and the bundled `qemu-img info --output=json` must report format qcow2 with no backing file or `data-file`. `apply_profile` compares the parsed `extra_args` list with WSMac's exact list (`extra_args_list`). Tests: `wsmac_instance_archive_tests`, `wsmac_vm_toml_tests`, `wsmac_reims_args_tests`. Not done: item 5 (`OVMF_VARS.fd` size; the expected size was not established) and `--import-in-place` still registers the folder's own `vm.toml` (L4 keeps its folder at unregister; `apply_profile` now resets its `extra_args`).

`--import-in-place` registers a folder the user already has, so the same trust question applies to it. It is a lesser risk, because the user picked a local folder rather than a received file.

## Medium

### M1. The import checks member names but not member types (symlinks and hard links)

- **Where:**
  - `src/wsm-runtime/src/instance_archive.cpp:65-74`: `archive_members_ok` compares the names from `tar -tf` only.
  - `:132-134`: `tar -xf ... -C dir <names>`.
  - `:152`: `std::ofstream(dir / "vm.toml", trunc)` writes the renamed `vm.toml`.
- **Scenario:** the archive's `vm.toml` is a symlink entry to a user file. bsdtar does not restrict symlink targets without `-P`. On Windows it creates symlinks when the account may: Developer Mode or an elevated process.
  - Import reads the link target and writes it back through the link. The first `name...` line is replaced, or a `name = ` line is prepended. This corrupts an arbitrary user file.
  - `disk.qcow2` or `OVMF_VARS.fd` as a link makes QEMU open the target read-write. OVMF vars are raw pflash.
- **Impact:** host files outside the instance folder are overwritten. Not reproduced here: it depends on the account's symlink privilege and on the bsdtar build in `System32`.
- **Fix:** list with `tar -tvf` and accept only regular-file lines (mode starting with `-`). After extraction, check each member before reading or writing anything:
  - `fs::symlink_status(...).type() == regular`,
  - no `FILE_ATTRIBUTE_REPARSE_POINT`,
  - link count 1.

  On any failure, remove only those five names.
- **Fixed in:** `ccf433b`. The listing is also read with `tar -tvf`; every line must start with `-` and hold no ` -> ` or ` link to `. After extraction, `extracted_members_ok` requires each member to be a regular file without `FILE_ATTRIBUTE_REPARSE_POINT`, else only the five names are removed. Tests: crafted ustar archives with a symlink and a hard link named `vm.toml` (refused, link target untouched), and a junction among extracted members. The link-count check was not added: hard-link members are refused by type.

## Low

### L1. The QEMU ship gate pins one file; other shipped QEMU binaries, DLLs and firmware are not pinned

- **Where:** `packaging/qemu-gate.ps1:17-22` hashes only `bin\qemu-system-x86_64.exe`. `packaging/build-release.ps1:89` ships the rest of the QEMU folder unchecked:
  - `qemu-img.exe`, which wsmacd runs for `--export`;
  - `reims-vgpu-compile.exe`;
  - the CLANG64 DLLs that `scripts/build-qemu-reims.sh:103-108,161-162` copies via `ldd`, including `libva`/`vaon12`;
  - the firmware in `share\`.
- **Impact:** "can a non-pinned QEMU ship?" No for the main executable: the stripped SHA-256 is enforced, and a placeholder fails closed. A changed DLL, `qemu-img.exe` or firmware file still ships unnoticed, for example through the unpinned build tools in L3. If any part of the Pascal fix sits outside `qemu-system-x86_64.exe`, for example in `reims-vgpu-compile.exe`, the gate does not prove that the fix shipped.
- **Fix:** pin the whole runtime set. qemu-build.yml already writes a full `SHA256SUMS` of the artifact (`qemu-build.yml:55-60`). Store it beside `qemu-manifest.json` and have the gate compare every staged file under `qemu\current` after stripping.
- **Fixed in:** `2167ab8`. `qemu-manifest.json` `files` pins all 174 other files `build-release.ps1` stages from run 48134125829's artifact (its `SHA256SUMS`, same robocopy exclusions); `qemu-gate.ps1 -QemuDir` runs on the staged folder before `llvm-strip` and refuses a changed, missing or unpinned file. `stripped_sha256` is unchanged and still checked after the strip. Verified: the gate passes on the downloaded artifact and refuses copies with a changed `qemu-img.exe`, a changed `share/kvmvapic.bin` and an extra DLL. Remaining (L-808 update): the stripped bytes of `qemu-img.exe` and `reims-vgpu-compile.exe` are not pinned.

### L2. The release ships WSM 0.2.6's reims-ctl and reims-util, not the pinned-source build

- **Where:**
  - `.github/workflows/release.yml:84-99` copies `reims-ctl.exe`/`reims-util.exe` out of `WSM-Setup-0.2.6.exe`. The installer's own SHA-256 is checked.
  - The QEMU build action runs with `parts: qemu` only (`release.yml:80`).
  - `packaging/build-release.ps1:75` copies whatever is in `cache\cargo\bin` without a hash.
  - The runtime version check compares only `"reims-ctl 0.1.0"` (`src/wsm-runtime/include/wsm/reims_contract.hpp:10`), which cannot tell revisions apart.
- **Impact:** commit b2470d9 says "reims-ctl and reims-util from pinned source with hashes", but no release uses that path. P3's safety arguments rely on reims-ctl behaviour read from `REIMS_REV` source, which the contract says was not checked against a binary. Two examples:
  - unregister trusts `delete` to remove only a folder that holds `vm.toml` and to refuse a folder that also holds another VM's files (`cli.rs:1038-1065`);
  - `extra_env` names are checked.
- **Fix:** build `ctl,util` in release.yml (`parts: qemu,ctl,util`) and pin their hashes like QEMU, or record and pin the 0.2.6 binaries' hashes and check the contract against them. Compare the full `--version`/commit, not `0.1.0`.
- **Fixed in:** `8dfe528` (recorded, not changed): limitation L-810. Moving the release to the pinned-source `ctl,util` build is a post-alpha task.

### L3. Unpinned release tools: Inno Setup from Chocolatey, MSYS2 base update

- **Where:**
  - `.github/workflows/release.yml:101-108`: `choco install innosetup` with no version and no hash. ISCC produces the shipped installer.
  - `.github/actions/build-qemu-reims/action.yml:22-26`: `setup-msys2` with `update: true` plus `git curl diffutils make` at whatever MSYS2 serves that day. Those tools run the build and copy the DLLs (L1).
- **Impact:** a compromised or changed upstream package changes shipped bytes that no gate checks. The release job has `contents: write`, but `GH_TOKEN` is exposed only to the last step, and checkout does not persist credentials.
- **Fix:** pin Inno Setup (`choco install innosetup --version x.y.z`), or better, download the Inno Setup installer from jrsoftware.org and check its SHA-256. Set `update: false` and pin the MSYS2 base packages, or rely on the full-set gate from L1.
- **Fixed in:** `f62d0d3`. `release.yml` downloads Inno Setup 6.7.1 from the jrsoftware/issrc release and checks its SHA-256 (`4d11e805...`, the same bytes as Chocolatey's innosetup 6.7.1 package) before it runs. setup-msys2 keeps `update: true`: in setup-msys2 v2.34.0, without it `install` runs `pacman -S` against the base tarball's database with no sync (a partial upgrade whose old files the mirror may have pruned), and the pinned QEMU was reproduced only with it; the L1 full-set gate covers the shipped bytes.

### L4. Unregistering an instance imported in place deletes the whole user folder

- **Where:**
  - `src/wsm-runtime/src/wsmd_routes.cpp:917-924`: in-place import needs only a `vm.toml` that contains `name = "<name>"`.
  - `:839-845`: `--unregister` runs `delete <name> --yes`.
  - reims-ctl `cli.rs:1057-1059`: `remove_dir_all(entry.dir)` when the folder holds `vm.toml`.
- **Scenario:** `wsmac --import-in-place test D:\Work` with a `vm.toml` in `D:\Work`, then `wsmac --unregister test`. Everything in `D:\Work` is deleted. reims-ctl refuses only when another registered VM's files are inside.
- **Fix:** for instances registered outside the storage, unregister with `--keep-files` and delete only the five known members. Alternatively, refuse an in-place folder that holds anything else. At minimum, make the help text and the confirmation say that the folder is deleted.
- **Fixed in:** `e9a9b81`. An in-place import is marked in WSMac's own instance folder before it is registered; its `--unregister` runs `reims-ctl delete --keep-files`, so no file in the user's folder is deleted. The help text for `--unregister` and `--import-in-place` says so. Test: `unregister_args` in `wsmac_instance_archive_tests`.

### L5. An export carries host details and the guest's auto-login password; the help text says it does not

- **Where:** `src/wsmac-cli/src/cli_control.cpp:41` says "no keys or passwords are exported", and the header comment in `src/wsm-runtime/include/wsm/instance_archive.hpp` makes the same claim. However:
  - `export_instance` copies `vm.toml` as is (`instance_archive.cpp:110-111`). It holds host paths that include the Windows user name (socket dir in `extra_args`, `[gpu] driver_file`), the GPU model and the MAC address.
  - `disk.qcow2` holds `/etc/kcpassword`, the reversibly obfuscated auto-login password (`src/wsm-guest/provision/wsm-offline-setup.sh:146-149`), plus the whole guest account and keychain.
- **Impact:** a user who shares an export, trusting the help text, discloses more than stated.
- **Fix:** reword the help text and docs: the macOS disk, with its account and auto-login password, is in the export. Write a sanitized `vm.toml` on export; the import side needs that anyway (H1).
- **Fixed in:** `f489211`. The `--export` help, the `instance_archive.hpp` header and `docs/release/alpha-notes.md` say the tar holds the whole macOS disk (account, files, the auto-login password obfuscated in `/etc/kcpassword`) and `vm.toml` with host paths and the MAC address, and tell users to keep exports private. The export still copies `vm.toml` as is (the import no longer trusts it, H1).

### L6. Stick-copied Recovery scripts are not integrity-checked and are found on any volume

- **Where:**
  - `src/wsm-runtime/include/wsm/recovery_script.hpp:115-129`: `stick_find_command` takes `ls /Volumes/*/<name> | head -1`, which is the first volume of any label holding that name.
  - `src/wsm-runtime/src/provisioner.cpp:683-689`: the stick path has no CRC or size check. The typed path verifies both (`recovery_script.hpp:49-51`).
  - `provisioner.cpp:803`: the output of `wsm-pick-disk.sh` alone chooses the `diskutil eraseDisk` target.
- **Impact:** defence in depth only. In Recovery, no other volume normally holds these names. Still, if a wrong or truncated `wsm-pick-disk.sh` were picked up, the erase target would no longer come from the reviewed script (R2's guarantee).
- **Fix:** search only the `WSMPAYLOAD` volume: `diskutil info WSMPAYLOAD`, or `/Volumes/WSMPAYLOAD` first. Then verify CRC and length with the existing `wsm_crc` before `sh /tmp/wsm-pick-disk.sh`.
- **Fixed in:** `7af374c`. `stick_copy_command` checks the copy with `wsm_crc` against the exact bytes WSMac put on the stick (removes it and fails on mismatch), and `stick_find_command` searches only `/Volumes/WSMPAYLOAD` (or the stick mounted by its label). Both this and the typed transfer are now one `{ ... }` group, so a failed earlier step in the same `&&` list stops them (the leading `wsm_crc` definition used to end the list). Tests: `wsm_recovery_script_tests` (changed and truncated stick copy, wrong volume label, `false && ...`).

### L7. Release assets are unsigned; SHA256SUMS sits next to them (known, L-115)

- **Where:** `.github/workflows/release.yml:121-145`.
- **Impact:** `SHA256SUMS-<v>.txt` is in the same release as the files it lists. It catches corruption but proves no origin. The updater refuses unsigned installers by design (`docs/roadmap/limitation.md` L-115), so updates stay off until signing exists. This is recorded, not new. It is listed here because P8a produces the first public assets.
- **Fix:** Authenticode-sign the exes and the installer before alpha distribution, or publish the checksums through a second channel.
- **Fixed in:** no action; tracked as L-115.

## Checked, no finding

- **Instance names:** `valid_instance_name` (`[a-z0-9-]`, at most 32, no leading `-`) gates every route, `vm_paths` and `reims_args` (`checked_name`), so instance names cannot traverse paths. `register_vm` refuses quotes and CR/LF in the dir, and duplicates.
- **Archive handling:** members must be exactly the five names, with no duplicates; extraction passes explicit names; `tar.exe` and `qemu-img.exe` are run by absolute path; arguments holding `"` are refused.
- **Import and export targets:** import refuses a non-empty target folder. On failure it removes only the five names. Export refuses an existing file or stage, and removes only its own members.
- **Unregister:** the running check is repeated by reims-ctl, which refuses a running VM. `remove_all` is limited to `runtime\config\instances\<name>`. The default instance cannot be removed while others exist.
- **Erase target (R2):** `wsm-pick-disk.sh` picks an internal physical disk of exactly the qcow2 virtual size, excluding OPENCORE/Installer/WSMPAYLOAD, with exactly one match. The size is numeric. The `wsm-installed` marker blocks a re-erase. The stage stick is USB with label WSMPAYLOAD, so it is neither internal nor eligible.
- **Guest command lines:** guest commands interpolate only constants and numbers.
- **GPU choice (R3):** `set_gpu_args` allows only `[a-z0-9]`, and the Settings route accepts `auto` or a listed index.
- **Headless install:** the macOS slug comes from the profile table, `via` is whitelisted, and `allow_unsupported` must be a boolean.
- **Guest access to the new routes:** the new instance and setup routes are not `guest_reachable` (router H5), and the guest cannot reach them.
- **CI workflows:**
  - every third-party action is pinned to a SHA;
  - there is no `pull_request_target`;
  - `${{ }}` values reach scripts only through `env:`;
  - the version is regex-checked;
  - `contents: write` is granted only to the release job;
  - the release is a draft only;
  - the WSM 0.2.6 installer and the WebView2 nupkg are SHA-256-checked;
  - the CLANG64 lock is SHA-256-checked, with an exact installed-set comparison.
- **Installer:**
  - `PrivilegesRequired=lowest`, a per-user folder, and no elevation;
  - `user-path.ps1` appends only to HKCU PATH (at the end, so it shadows nothing), refuses `;` and `"`, and is run with `-File`, so its arguments are not evaluated;
  - the update path kills only processes whose image path is in this installation.
