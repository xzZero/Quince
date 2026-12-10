# 02 - Setup, macOS acquisition, guest provisioning, packaging

Source: `H:/Coding/_untrusted/WSM` (git `4580bd1`, v0.2.5 per `src/wsm-runtime/include/wsm/version.hpp:5`). All paths below are relative to that root. Read-only analysis; nothing was built or run. **(inferred)** = not read in this repo's source.

## 0. TL;DR

- **macOS download, OpenCore build, VM creation are NOT in this repo.** They are done by an external Rust tool `reims-ctl.exe` / `reims-util.exe` (from `steelbrain/reims-vgpu`), shipped as a prebuilt binary at `cache\cargo\bin\` (`provisioner.cpp:78`, `packaging/build-release.ps1:53-54`). WSM only shells out to it (`Provisioner::reims`, `provisioner.cpp:179`). Apple endpoints, board IDs, catalog URLs, OpenCore/EDK2 versions and checksums are therefore **unknown from this repo**; the only knob WSM passes is `--macos tahoe --offline` (`provisioner.cpp:464`).
- **No Setup Assistant click-through in the happy path.** WSM boots macOS Recovery, types a shell script into Terminal via QMP keystrokes, and writes the account, SSH key, auto-login, sudoers and "Setup Assistant done" markers directly onto the offline Data volume (`wsm-offline-setup.sh`). Screen-template matching + mouse clicks (`setup_assistant.cpp`) is only a fallback/detection layer for the first sign-in.
- **"Return channel" from Recovery to host is the screen colour**: commands paint the Terminal window green/red; host reads a QMP `screendump` (`provisioner.cpp:44-51, 317-329`). No serial, no network, no shared disk in Recovery.
- **Setup UI is not WebView2 postMessage.** WebView2 navigates to `http://127.0.0.1:17421/setup`; `setup.js` talks to `wsmd.exe` over plain HTTP `fetch` (`/api/setup/*`). The wizard is a poller of `Provisioner::to_json()`.
- Supported guest: **macOS Tahoe 26, x86_64 only.** No Sonoma/Sequoia code path in this repo.
- Biggest risks: unauthenticated wildcard-CORS localhost API that can start setup/delete the VM/inject input; no integrity verification visible for the Apple download (delegated to reims-ctl); pixel-template and sleep-based timing; plaintext runtime password; single-VM hard-coding.

## 1. Architecture

### 1.1 Components

| Component | File | Role |
| --- | --- | --- |
| `Provisioner` | `src/wsm-runtime/src/provisioner.cpp` (1502 l), `include/wsm/provisioner.hpp` | Whole setup state machine, runs on its own `std::thread`; owns QMP/SSH/reims-ctl orchestration |
| Setup-Assistant recogniser | `src/setup_assistant.cpp` (445 l), `setup_assistant_templates.inc` (698 l, embedded 160x90-normalised pixel templates), `include/wsm/setup_assistant.hpp` | Pure function `recognize_setup_assistant(rgb,w,h)` -> step + click point; no I/O |
| Guest scripts | `src/wsm-guest/provision/wsm-offline-setup.sh`, `wsm-stage-installer.sh`; `agent/wsm-install.sh`, `wsm-trim.sh`, `wsm-shrink.sh` | Run inside Recovery (provision/) or inside installed macOS over SSH (agent/) |
| Helpers (headers) | `recovery_script.hpp` (typed-file transfer + CRC), `setup_resume.hpp`, `setup_memory.hpp`, `ssh_port.hpp`, `ssh_tools.hpp`, `ssh_private_key.hpp`, `drive_kind.hpp`, `qemu_extra_args.hpp`, `guest_app_path.hpp` (`guest_shell_quote`, `guest_command_base64`), `vm_health.hpp` (`qmp_status_name`, `unexpected_setup_stop`), `runtime_storage.cpp` (storage junctions) | Small, testable units |
| `runtime_password.cpp` | Change/reconcile guest password over SSH stdin | Used post-setup; shares kcpassword/guest-script patterns |
| QMP client | `src/wsm-core/include/wsm/qmp_unix.hpp` (`QmpUnixClient`) | AF_UNIX QMP; sibling scope, interface only |
| HTTP API + hosting | `wsmd.cpp:1111-1166` (`/api/setup/*`), `wsm_manager_launcher.cpp:235` | Daemon exposes Provisioner; WebView2 shell just loads URL |
| Wizard UI | `src/wsm-manager/setup.html`, `setup.js` (265 l), shared `styles.css` | 4-step wizard + progress ring |
| Packaging | `packaging/build-release.ps1`, `copy-licenses.ps1`, `wsm-setup.iss`, `winget/make-manifests.ps1`, `patches/*` | Stage dir -> zip -> Inno installer -> winget manifest |
| Build helper | `scripts/build-reims-vgpu.ps1`, `scripts/provision-guest.ps1` | Dev-only (hard-coded `F:\WSM`) |

Key types (`provisioner.hpp`):
- `ProvState { Idle, Preparing, Downloading, CreatingRuntime, BootingRecovery, PreparingDisk, CopyingInstaller, Installing, FirstBoot, Finishing, Ready, Failed }` (`:23-26`), string names at `provisioner.cpp:58-74` (these are the wire values the UI sees: `idle, preparing, downloading, creating, booting, disk, copying, installing, first_boot, finishing, ready, failed`).
- `ProvSnapshot {state, percent, title, detail, error}` guarded by `mu_` (`:28-32, 111-112`).
- `ProvPlan` = discovery result for the wizard "Review" page (`:34-44`).
- Members: `root_`, `vm_dir_`, `reims_ctl_`, `qemu_img_`, `vm_ = "wsm-default"`, `ssh_port_` (**write-only dead field**, `provisioner.cpp:1359,1373`), `setup_crash_restarts_`, `running_` (atomic), `worker_` (`:107-114`).

### 1.2 State machine (percent = value passed to `set()`)

```
begin() --> SetupLock (setup-running file) --> run()                           provisioner.cpp:1405-1500
  Preparing 1   checks: OpenSSH tools, reims-ctl.exe exists, WHPX probe, commit-memory, disk space   :1422-1455
  step_create_runtime
    Downloading 2 | CreatingRuntime 2   "reims-ctl create wsm-default ..."                          :446-482
  step_boot_recovery   BootingRecovery 42   start VM, wait for lit screen, open Recovery Terminal    :497-554
  step_install
    PreparingDisk 46    diskutil eraseDisk APFS 'Macintosh HD'                                      :576-587
    CopyingInstaller 50 (+ up to 7 pts by elapsed minutes) wsm-stage-installer.sh                    :594-608
    Installing 58       startosinstall --agreetolicense --volume "$V"; writes wsm-installing marker  :612-627
  step_wait_first_boot  (state stays Installing) percent = 58 + 34*(disk growth / 36 GiB), cap 92    :630-750
  step_first_boot_setup FirstBoot 93 -> 95 -> 96   Recovery offline setup, restart, wait sign-in      :1051-1132, 1134-1353
  step_finish           Finishing 94 (percent goes BACKWARDS from 96)  -> Ready 100                    :1380-1401
Any step failure -> fail(why): state Failed, error string kept, log line                             :102-108
```

Not a formal FSM: states are labels for the UI; control flow is the linear body of `run()` with early-outs for resume (see 3.3).

### 1.3 Persistent resume points (checked on every `run()`)

| Marker | Written | Meaning / consumer |
| --- | --- | --- |
| `runtime\config\runtime-ready.json` (`{"runtime":"full","vm":"wsm-default"}`) | `step_finish` `:1396` | Setup complete. Also read by `RuntimeHost`, `WindowStreamer`, manager launcher (URL `/` vs `/setup`, `wsm_manager_launcher.cpp:235`) |
| `<vmdir>\vm.toml` exists | by reims-ctl | `step_create_runtime` skips creation (`:447`) |
| `<vmdir>\wsm-installing` | after startosinstall launched `:626`; removed on Setup Assistant seen / error / finish | Resume at `step_wait_first_boot` instead of re-partitioning (`:1465-1469, 1486-1487`) |
| `provision.log` scan | `legacy_install_needs_resume` (`setup_resume.hpp:6-18`) | Retrofit marker for builds that predate `wsm-installing` (`:1457-1464`) |
| `<vmdir>\wsm-welcome-restart` | `:1310, 1332` | One-shot forced/graceful restart already used (never reboot-loop) |
| `runtime\config\setup-running` | `SetupLock` ctor/dtor `:864-869` | Blocks `RuntimeHost::ensure_running` (`runtime_host.cpp:127,186`), idle pause, storage change |
| installer image `runtime\reims-ctl\installers\macOS-*-offline-installer.img` (> 10 GB, no `.part`) | reims-util | Reused via `--installer` (`plan()` `:128-141`, `:462-464`); partial `.part` resumed by reims-util (comment `:452`) |
| `runtime\config\installer-path.txt` | user/ops | External installer path (`:143-161`) |
| disk growth of `disk.qcow2` | - | Progress anchor, capped at 20 GiB baseline when resuming (`:636-637`) |

Heuristic retries inside `run()` (`:1470-1485`): SSH already works -> jump to `wait_for_first_sign_in`; Setup Assistant screen recognised -> jump to `step_first_boot_setup`; VM stuck at "installer on screen" -> normal path.

## 2. Dependencies and provenance

### 2.1 macOS source

- WSM code never touches an Apple URL. `reims-ctl create wsm-default --macos tahoe --offline` (`provisioner.cpp:464,468`) performs the download. UI promises "downloaded directly from Apple" (`setup.js:103,117`); `provision-guest.ps1:3-4` says reims-ctl "fetch[es] macOS directly from Apple's servers". Size hard-coded **19.7 GB** (`:162-163`), `plan()` estimates `19.7 GB + 40 GB` disk (`:163`).
- Artifact shape (from `wsm-stage-installer.sh:5` and `plan()`): reims-util builds `macOS-<..>-offline-installer.img`, a disk image labelled `Installer` that contains `InstallAssistant.pkg` (Apple's full-installer package). WSM then runs `installer -pkg` in Recovery to unpack "Install macOS *.app" onto the target and runs `startosinstall`. Name parsing `macOS-<A>-<B>-...` -> display name `"macOS A B"` (`:135-139`) **(exact filename order inferred)**.
- Apple catalog, board IDs/model, SIP/`csrutil`, SMBIOS: **not in this repo** (grep for `swscan|osrecovery|board-id|macrecovery` found nothing).
- `THIRD_PARTY_NOTICES.md:20` says OpenCore (`acidanthera/OpenCorePkg`) is "acquired by runtime setup" - i.e. reims-ctl downloads it. **Version, URL, checksum and signature verification: unknown here**; no checksum/pin for any downloaded artifact exists in WSM code. Legacy `vm_manager.cpp:26,58-60` shows the VM layout expects `opencore.qcow2` + `disk.qcow2` as SATA disks (OpenCore `bootindex=1`).
- Versions supported: **only Tahoe** (`--macos tahoe` hard-coded; `macos_name` default `"macOS Tahoe"` `provisioner.hpp:37`; README badge "macOS Tahoe"; `setup_assistant.cpp` templates named `*_tahoe`; fixture `country_25g342.ppm` = build label 25G342). Older templates (1744x984: country, update, account, filevault...) may be from an earlier Tahoe build or Sequoia **(inferred, undocumented)**. `wsm-install.sh:40` rejects arm64-only apps: guest is Intel/x86_64.

### 2.2 QEMU / reims-vgpu / OpenCore / EDK2

| Item | Provenance | Source |
| --- | --- | --- |
| reims-ctl + reims-util | Built from `steelbrain/reims-vgpu` (local ref `3731afd9...`) via MSYS2 CLANG64 + Rust `x86_64-pc-windows-gnullvm`: `scripts/build-reims-vgpu.ps1:40` runs `scripts/install-ctl.sh --yes` in `F:\WSM\upstream\reims-vgpu`; rustup fetched from `https://win.rustup.rs/x86_64` (`:33`, no hash check) | `THIRD_PARTY_NOTICES.md:13` |
| QEMU | Baseline `steelbrain/qemu-reims-vgpu @ 4571bc5f...` + 3 patches ported from `Nwflower/Reims-Go` tag `runtime-3731afd-p3`, applied in listed order | `packaging/patches/QEMU-SOURCES.txt:1-8` |
| metal2vulkan, maclator, rebar | upstream checkouts under `upstream\` (only LICENSE copied) | `build-release.ps1:81-84` |
| EDK2 firmware | from QEMU's `share\edk2-*` (x86 kept, other CPUs stripped `:63-65`); notice file `edk2-licenses.txt` mandatory | `copy-licenses.ps1:23-24` |
| OpenSSH | **Not bundled**; Windows' built-in OpenSSH client (`System32\OpenSSH`, `Program Files\OpenSSH`, PATH) needs `ssh`, `scp`, `ssh-keygen` | `ssh_tools.hpp:17-49` |
| WebView2 | SDK `1.0.4370.26` static loader (build-time, `.github/workflows/ci.yml:29-34` NuGet download, no hash); runtime must be present on host (Evergreen) **(inferred)**; user data in `<root>\cache\webview2` (`wsm_manager_launcher.cpp:205`) | `THIRD_PARTY_NOTICES.md:18` |
| Inno Setup | `packaging/wsm-setup.iss`, per-user install to `{localappdata}\Programs\WSM`, `PrivilegesRequired=lowest`, x64 only | `:15-26` |

QEMU patches (all `target/i386/whpx/whpx-all.c`):

| Patch | Effect |
| --- | --- |
| `qemu-whpx-nested-virt-nonfatal.patch` | Failure to enable `WHvPartitionPropertyCodeNestedVirtualization` becomes a warning and clears `NestedVirtSupport` instead of aborting init |
| `qemu-whpx-win10-compat.patch` | (a) skip `WHvResetPartition` if the export is absent (Win10); (b) `whpx_tsc_deadline_refused()` probes TSC-deadline on a throwaway partition, because deleting vCPU 0 on the real partition breaks later vCPU creation with E_INVALIDARG on Win10 19045 |
| `qemu-whpx-win10-startup-ipis.patch` | On legacy OS with in-kernel irqchip and >1 CPU, enable `X64ApicInitSipiExitTrap` and forward INIT/SIPI via `WHvRequestInterrupt` so halted APs wake |

Packaging layout (`build-release.ps1:3-15`): `bin\ (wsm, wsmd, WsmManager, wsmlaunch) ui\ src\wsm-guest\{agent,provision} cache\cargo\bin\{reims-ctl,reims-util}.exe runtime\reims-ctl\{qemu\current, prebuilt (GPU option ROM + macOS GPU kexts)} licenses\`. Leak scan refuses keys/passwords/`*.qcow2|.img|.dmg` (`:91-97`). Note: **the setup scripts are read from `<root>\src\wsm-guest\...` at runtime** (`provisioner.cpp:595,857`), so the install tree must keep that path.

### 2.3 Licensing obligations (redistribution)

- WSM original: Apache-2.0 (`LICENSE`, `NOTICE`). `winget/make-manifests.ps1:65` declares `License: Proprietary` - **inconsistent** (low, but fix in WSMac).
- QEMU: GPL-2.0; must ship corresponding source/patches (`QEMU-SOURCES.txt` + patches copied to `licenses\qemu-patches`, `build-release.ps1:87-89`). THIRD_PARTY_NOTICES itself warns a link to "latest" is not sufficient (`:33-36`).
- reims-vgpu, metal2vulkan: `GPL-2.0-or-later OR LGPL-3.0-or-later`; EDK2 mixed (BSD-2-Clause-Patent etc.; **(inferred)** from upstream); maclator, rebar: MIT; WebView2: Microsoft license + notice; OpenCore (BSD-3/GPL parts) **(inferred, notice only)**.
- Apple: macOS EULA; wizard shows an acceptance statement + link to `https://www.apple.com/legal/sla/` (`setup.js:115-117`) and `begin()` writes `runtime\config\license-acceptance.json` (`provisioner.cpp:1411`). macOS itself is never shipped (`build-release.ps1:5`). Legal exposure of running macOS on non-Apple hardware is outside this analysis, but the Apple SLA restricts macOS to Apple-branded hardware - flag for WSMac distribution decisions.
- `copy-licenses.ps1` fails packaging if any of 14 required texts is missing (`:9-22`); CI also checks (`ci.yml:41-45`).

## 3. Execution flows

### 3.1 Wizard start -> install (UI side, `setup.js`)

1. `WsmManager.exe` picks URL: `runtime-ready.json` exists ? `/` : `/setup` (`wsm_manager_launcher.cpp:235`). `http://127.0.0.1:17421` served by `wsmd`.
2. Steps `welcome -> runtime -> review -> install` (`setup.js:7`). Runtime choice: "full" only; "light" disabled (`:83-84`).
3. `review()`: `GET /api/setup/plan` -> `{reuse_installer, whpx_ready, macos_name, download_bytes, disk_needed_bytes, free_bytes, drive, drive_kind, fast_drive, fast_drive_kind, fast_drive_free, storage_path, minutes}` (`wsmd.cpp:1111-1128`). Install button disabled if low space or WHPX not ready (`setup.js:96-97,152`). HDD/USB warning with faster-drive suggestion (`:119-128`).
4. Optional storage move: `POST /api/setup/storage` -> `wsmd` opens a native folder picker, then `select_runtime_storage(root, <folder>\WSM-Runtime)` (`wsmd.cpp:1129-1141`): checks local drive, empty target, >= 59.7 GB free, then replaces `runtime\reims-ctl\{vms,installers}` and `cache\tmp` with **directory junctions** and records `runtime\config\storage-path.txt` (`runtime_storage.cpp:56-97`). Refused once any runtime/download exists.
5. Install click: `POST /api/setup/begin {"runtime":"full","license_accepted":true}` (`setup.js:202`). Server **substring-matches** `"license_accepted":true` (`wsmd.cpp:1146`); `runtime` and `retry` fields are ignored.
6. `poll()` every 2 s `GET /api/setup/progress` -> `Provisioner::to_json()` `{"state","percent","title","detail","error","busy"}` (`provisioner.cpp:112-119`). Downloading/copying render an indeterminate ring (`setup.js:234`). On `failed`: "Try again" re-POSTs begin, "Save diagnostic report" -> `POST /api/diagnostics/export`. On `ready`: `done` view, "Open WSM" -> `/`.
7. Window can be closed; daemon continues (`setup.js:160`). Reopen: if progress state is non-idle/non-terminal, jump straight to install view (`:261-264`).

### 3.2 Host checks (`run()` `:1420-1455`)

OpenSSH tools present -> `reims-ctl.exe` present -> `probe_whpx(true)` (hypervisor present + `partition_create_verified`) -> commit memory `ullAvailPageFile >= guest_mib + 256` (`setup_memory.hpp:25-27`) -> free space vs `(download remaining) + (40 GB - current disk size)`. Storage speed advice: `drive_kind()` uses `IOCTL_STORAGE_QUERY_PROPERTY` bus type then seek penalty (`drive_kind.hpp:21-48`); HDD/USB -> `minutes` 100/130 vs 45/75 (`provisioner.cpp:168-173`).

### 3.3 Create runtime (`step_create_runtime` `:446-482`)

Command: `reims-ctl create wsm-default {--installer "<img>" | --macos tahoe --offline} --memory <N>M --cpus <4|6|8> --ssh-port <free> --network false --audio false`.
- Memory: 8192M if host >= 24 GiB, else `setup_memory_mib` (4096 if host <= 10 GiB, else 5120; an existing `memory_mib` in vm.toml wins) (`:456-459`, `setup_memory.hpp:14-25`). CPUs by logical processors (>=16: 8, >=12: 6, else 4) (`:465-466`).
- SSH forward port: preferred 2222, then 52222-52321, then OS-assigned (`ssh_port.hpp:55-77`); also re-checked before every `reims start` (`provisioner.cpp:182-189`).
- Then `reims set --env REIMS_VGPU_WINDOW=1` (visible QEMU window during install, parked off-screen per header comment `provisioner.hpp:3-5`) and `apply_install_io_profile`: `--extra-args "-set drive.disk.l2-cache-size=32M -set drive.disk.cache.no-flush=on"` (data disposable; replaced at first boot) (`:489-495`).
- Output of reims-ctl is scraped for `NN%` and shown as "Current download step" (`:215-232`); stdin is NUL (a hang bug noted `:197-198`).
- Fails with a specific message on "a VM named wsm-default already exists" else generic (`:470-475`).

### 3.4 Boot installer and take control (`step_boot_recovery` `:497-554`)

`reims start wsm-default`; poll up to 600 s for a lit screen (>2% pixels > 60 sum) or SSH already working (resume case). Before touching input it checks "is macOS already installed?" (SSH ok, or Setup Assistant template matched twice 2 s apart) to avoid pressing Esc into VoiceOver (`:516-545`). Then `open_recovery_terminal()` (`:417-442`): up to 4 attempts of Esc, `Shift+Cmd+T` (QMP key combo), 6 s, verify Terminal's slate background (38,44,56 +-9, >5% of pixels, `:402-412`); fallback menu clicks at fixed fractions of an 872x492 layout (`:426-428`); then Ctrl-C, run `true` and require green verdict. The auto-boot into the installer image comes from OpenCore boot order **(inferred)**.

### 3.5 Disk prep, stage, install (`step_install` `:556-628`)

All commands are typed into Recovery Terminal by `guest_shell()` (`:331-356`): paints neutral, waits (<= 60 s) until no verdict colour is visible, then types `<colour fns>; ( cmd ) && G || R`. `G`/`R` = `printf '\033[42m'/'\033[41m'` + clear + 40 filler lines (`:49-51`).
1. Disk selection (verdict <= 180 s): reuse `/Volumes/Macintosh HD` if writable & mounted (checked with `diskutil info -plist` + `plutil`), else erase the last internal physical disk that lacks `OPENCORE|Installer|RECOVERY` with `diskutil eraseDisk APFS 'Macintosh HD' GPT $T` (`:570-584`).
2. Re-verify mount (<= 60 s).
3. Stage installer (<= 7200 s): host reads `<root>\src\wsm-guest\provision\wsm-stage-installer.sh`, strips CR, and **types** it into `/tmp/wsm-stage-installer.sh` through `recovery_script_transfer()`: 320-char `printf %s '<chunk>' &&` lines, then verifies a POSIX CRC + length with a pure-Bash CRC function; mismatch -> prints error and executes nothing (`recovery_script.hpp:20-40`; test `wsm_recovery_script_tests.cpp`). Stage script (`wsm-stage-installer.sh`): (a) reuse a verified existing app (size of `SharedSupport.dmg` == pkg size); (b) "fast stage": `installer -pkg` onto the installer disk itself + hard-link `SharedSupport.dmg`, only if the installer disk is nearly full (<1 GiB free) and the image is attached `snapshot=on`; (c) fallback: `cp` pkg to target APFS, `installer -pkg ... -target`, verify, remove marker. Writes `/tmp/wsm-installer-app`. Elapsed minutes drive `percent` 50 -> 57 (`:603-606`).
4. `startosinstall --agreetolicense --volume "$V"` (`:615-625`), with retry via `WSM_STAGE_COPY=1` if the no-copy app is refused. Success restarts the VM; marker `wsm-installing` written (`:626`). Screens saved to `logs\installer-error-screen.ppm` on failure.

### 3.6 Wait for first boot (`step_wait_first_boot` `:630-750`)

Loop (5 s then 10 s ticks, 4 h cap): restart VM if QEMU gone; `recover_paused_setup_vm` (QMP `query-status` -> restart on `paused|internal-error|io-error|guest-panicked`, <= 6 restarts, `io-error` -> out-of-space message `:248-267`); abort if < 2 GB free. Exit success when a Setup Assistant template is recognised twice (`:693-703`), or (fallback) a white Setup Assistant card is visible >= 90 s while disk has been quiet >= 120 s after at least one dark/boot screen and t >= 8 min (`:682-691`). Exit failure on red verdict (`:713-721`). Wakes display with an abs-pointer move + Shift every 60 s when screen nearly black (`:736-746`).

### 3.7 Setup Assistant handling - how it is "automated"

Three layers:
1. **Pre-empt (primary).** `wsm-offline-setup.sh` runs from Recovery against the offline Data volume (see 3.8) and writes: `.AppleSetupDone`, `.AppleDiagnosticsSetupDone`, per-user `com.apple.SetupAssistant` `DidSee*` keys (29 listed `:69-73`), `LastSeen*ProductVersion` = installed version, MDM-style `Managed Preferences/com.apple.SetupAssistant.managed.plist` with `SkipSetupItems` (all panes) system-wide and for user, `.cloudConfigProfileInstalled/.cloudConfigRecordNotFound`, `.skipbuddy`, removes `.AppleSetupTermsOfService`/`.AppleSetupResume` (license acceptance is the Install button) (`wsm-offline-setup.sh:59-144`).
2. **Recover over SSH.** If SSH + sudo work but Setup Assistant/MiniBuddy still owns the console for >= 45 s (up to 3 times, >= 120 s apart): `skip_setup_assistant_via_ssh()` re-writes markers, `defaults write loginwindow autoLoginUser wsm`, `pkill 'Setup Assistant'`, kickstarts loginwindow (`provisioner.cpp:974-994, 1284-1291`). Also `UserAccountUpdater` stuck > 90 s -> stamp loginwindow build keys and kill it (`:1159-1178, 1268-1273`). One graceful `shutdown -r now` after 180 s SSH-ok-no-Finder or 120 s on Welcome animation (marker-limited) (`:1322-1347`, `setup_assistant.hpp:392-403`). One forced restart after 360 s on the same unrecognised screen without SSH (`:1308-1321`).
3. **Pixel recognise + click (fallback, no SSH).** `click_blue_button()` every 10 s after t >= 30 s: screendump -> `recognize_setup_assistant` twice 500 ms apart; only if both give same step with click point within 128 units -> `send_mouse_click` (`:1037-1049, 1242-1257`). `setup_action_clickable` excludes `Unknown`, `Country`, `WelcomePending` (`setup_assistant.hpp:389-391`).

How recognition works (`setup_assistant.cpp`): 4 passes; error metric = mean absolute channel difference <= 1.5 (`kMaxError`, `:140`):
 - Pass 1: whole frame area-averaged to 160x90, compare each of 22 template regions (`samples[]` `:27-58`; Country gets +-4 cell shift).
 - Pass 2: detect the centred white 800x600 card (`detect_white_card` `:68-131`, aspect 1.15-1.65, corrects Tahoe's grey reduce-transparency footer) and align templates to it for any resolution/DPI.
 - Pass 3: centred native-resolution projection for dimmed modals/dark Welcome; 2x HiDPI when >= 2400x1400.
 - Pass 4: Lake-Tahoe-wallpaper + "Get Started" pill detector at 1x/2x (`:316-437`; pill template error <= 2.5).
 - Priority: popup steps (`AccountMenu`, `AccountConfirm`, `FileVaultConfirm`) beat parent screens (`:141-147`).
 Click targets: `Update` -> "Download only", `AccountMenu`/`AccountConfirm` (skip create-account dance), `AgeRange` -> Adult, `AppleAccount` -> "Other Sign-In Options", `Analytics` -> Continue, `FileVault` -> not now, `Welcome` -> Get Started (`:33-57`). Coordinates are in the 960x540 reference space scaled to QMP 0..32767 (`:190, 259-260`). It never enters credentials.

Not used for the clicks: OCR, QMP-driven typing of account details (no human-like wizard), screenshots of text. The only keyboard injection is into Recovery Terminal and Cmd+R/Esc/Shift hotkeys.

### 3.8 First-boot provisioning (`step_first_boot_setup` `:1051-1132`)

1. Short-circuits: `ssh_ok(30 s)` -> done; `ssh_ok(no desktop)` -> `wait_for_first_sign_in`.
2. `make_payload()` (`:828-861`): ensures OpenSSH tools; creates `runtime\config\guest\id_ed25519` with `ssh-keygen -q -t ed25519 -N "" -C wsm-runtime` (once per PC, never shipped); `ssh_private_key_path()` tightens the ACL to the current account (single ACE, FILE_ALL_ACCESS) or falls back to `%LOCALAPPDATA%\WSM\ssh\<fnv1a64(root)>\id_ed25519` (`ssh_private_key.hpp:63-139`); password: reads `runtime\config\guest\password` or generates **20 chars from a 54-char alphabet via `std::random_device`** and writes it plaintext. Payload dir `cache\tmp\wsm-payload\` = `authorized_keys`, `password`, `kcpassword` (`/etc/kcpassword` XOR-obfuscation, key `7D 89 52 23 D2 BC DD EA A3 B9 1F`, padded to 12 bytes `:818-824`), `wsm-offline-setup.sh`.
3. `reims stop --force`; `reims set --extra-args "-drive if=none,id=wsmpayload,driver=vvfat,dir=<payload>,fat-type=16,label=WSMPAYLOAD,read-only=on -device usb-storage,bus=xhci.0,drive=wsmpayload,removable=on"` (`qemu_extra_args.hpp:21-25`). This **replaces** any earlier extra args (install I/O profile).
4. `boot_into_recovery()` (`:886-968`, up to 4 attempts): `restart_vm()` (stop, wait QEMU gone, start with retries), then for 25 s taps `meta_l+r` (key down/up every 40 ms) through OpenCore's picker hotkey; waits until the screen signature (FNV hash of 8-px grid, >=24 colours, >5% lit) is unchanged for 15 s (Recovery UI settled), then Esc + Shift+Cmd+T and requires screen change **and** Terminal colour seen; confirms by `ls /Volumes/*/wsm-offline-setup.sh` -> green (payload stick present = real Recovery).
5. Typed command: `P=$(dirname "$(ls /Volumes/*/wsm-offline-setup.sh|head -1)") && { sh "$P/wsm-offline-setup.sh" "$P" > /tmp/wsm-offline.log 2>&1 || { tail -n 16 ...; sleep 15; false; }; }`; waits <= 300 s for green (`:1082-1086`).
6. What `wsm-offline-setup.sh` does (all offline on Data volume, `set -eu`):
   - Locate Data volume (APFS role Data, or `<vol> - Data`, or mount via `diskutil apfs list`) (`:12-29`).
   - Account `wsm` (uid 501, gid 20, `/bin/zsh`, RealName "WSM") via `dscl -f <DS> localonly -create`; admin + `com.apple.access_ssh` group; password via `dscl -passwd` (`:32-48`).
   - `~wsm/.ssh/authorized_keys`, `/etc/sudoers.d/wsm` = `wsm ALL=(ALL) NOPASSWD: ALL` (`:49-57`).
   - Setup-Assistant skip (3.7), auto-login (`/etc/kcpassword`, `autoLoginUser wsm`, `DisableScreenLock`) (`:146-151`).
   - Enable sshd by editing `/private/var/db/com.apple.xpc.launchd/disabled.plist` (`com.openssh.sshd=false`, i.e. not disabled) (`:153-158`).
   - Runtime profile: disable ~20 user daemons for uid 501 and 8 system jobs via launchd override DB; Spotlight off; sleep off; Dock autohide; reduceMotion/Transparency; SoftwareUpdate checks off (`:160-209`). Deliberately keeps `mds` on (deadlock, `:170-171`).
   - Keyboard type for QEMU USB keyboard (`1-1575-0` = ANSI) (`:211-213`).
   - Installs `/Library/WSM/first-login-watchdog.sh` + LaunchDaemon `com.wsm.firstlogin` that kills a stuck `IndexSettings` (>2 min) until Finder is up (`:215-246`).
   - Fixes ownership/permissions, writes `.wsm-setup-done`, `sync; sync` (`:248-255`).
7. Shut down properly (`:1090-1104`): typed `sync; sync`, 10 s, QMP `stop` then `quit` (timeouts 30 s), wait <= 60 s; then `reims stop --force` as a backstop. Comment: killing QEMU loses qcow2 index entries and everything the script wrote.
8. Switch to runtime QEMU options (`:1109-1115`): `-vnc 127.0.0.1:15,display=gfx -set drive.disk.detect-zeroes=on -set drive.disk.l2-cache-size=32M -qmp unix:<vmdir>/wsm-in.sock,server=on,wait=off -qmp unix:<vmdir>/wsm-cap.sock,...`. Delete payload dir (clear-text password) `:1117`.
9. `reims set --network true`, `--audio true`, `restart_vm()`, then `wait_for_first_sign_in()` (`:1120-1131`). Success predicate `ssh_ok(8 s)` = `ssh -i key wsm@127.0.0.1 -p <vm.toml ssh_port> "sudo -n true && [ $(stat -f %Su /dev/console) = wsm ] && pgrep -x Finder && ! pgrep 'Setup Assistant' && ! pgrep SetupAssistantSpringboard"` (`:1006-1020`). 20 min cap (`:1189`); on failure saves `logs\last-signin-screen.ppm`.

### 3.9 Handoff to normal runtime

`step_finish` (`:1380-1401`): `reims eject wsm-default` (detach installer), `--network true`, `--env REIMS_VGPU_WINDOW=0` (no QEMU window), restore everyday memory if boosted, write `runtime-ready.json`, delete `wsm-installing`. Then `SetupLock` released. On next `RuntimeHost` start it re-asserts QEMU options (`runtime_host.cpp:215-235`) and trial-switches the disk controller to `virtio` with SATA fallback (`wsm-profile`, `:242-246`). First SSH watcher connection pushes `wsm-trim.sh` (versioned `VERSION=10`, stamp `/Library/WSM/trim-version`, disables ~110 launchd jobs, sets Dock/WindowManager prefs, `pmset`) via `guest_exec` (`window_streamer.cpp:748-750`); 25 s later `post_setup_cleanup()` runs `wsm-shrink.sh --leftovers-only`, deletes installer images from `installers\` (only if no `.lock` holder / `reims-util.exe` running), writes `setup-cleaned` and `compact-pending` (`:858-897`). Later, when idle, `wsmd` runs full `wsm-shrink.sh` (zero-fill; `detect-zeroes` QEMU option) then `qemu-img convert -c -O qcow2 -o compression_type=zstd` (`wsmd.cpp:780-805`, `runtime_host.cpp:270-310`). Apps install via `wsm-install.sh` (`app_installer.cpp:244-296`); Xcode special-case: `xcode-select -s`, `xcodebuild -license accept`, `-runFirstLaunch`, `DevToolsSecurity -enable`, add `wsm` to `_developer` (`wsm-install.sh:54-62`), `.xip` via `xip --expand` (`:125-132`).

**Not present in WSM setup**: any installation of the `src/wsm-guest-agent` Obj-C agent (`scripts/provision-guest.ps1 -DeployAgent` is a legacy manual path using user `user`, `scp`/`ssh` with `StrictHostKeyChecking=no`; `build-release.ps1` does not package it). Runtime control is SSH + QMP + VNC from `wsmd` (sibling scope).

### 3.10 Resume / copy-based fallbacks

- Reuse of finished installer image; `.part` resume by reims-util; external image via `installer-path.txt` (`:143-161`).
- Installer copy fallbacks: no-copy hard-link stage -> local APFS clone copy -> `WSM_STAGE_COPY=1` after `startosinstall` refusal; waits up to 2 h for a leftover Apple `cp` to finish (`wsm-stage-installer.sh:25-35`); `.wsm-install-assistant-incomplete` marker prevents reuse of partial copies (`:9,36,69,119`).
- Retry matrix in `run()` (3.3 last paragraph) and `begin()` being idempotent; "Try again" in UI = same `begin`.
- `repair_first_boot(vm, ssh_port)` (`:1355-1378`; `POST /api/setup/repair "<vm> <port>"`, `wsmd.cpp:1150-1166`): runs only 3.8 against an installed VM (or a copy); if main VM and not yet ready, then `step_finish`. The `ssh_port` argument is stored but never used (SSH port is re-read from vm.toml).
- Crash/stop recovery: <= 6 restarts in install/wait/sign-in phases; 4 retries on Recovery Terminal; 4 retries on `reims start`.

## 4. IPC

### 4.1 UI <-> host (HTTP, not WebView2 messages)

`wsmd.exe` single-threaded `select()`/`accept()` loop on `127.0.0.1:17421`, `SO_EXCLUSIVEADDRUSE` (`wsmd.cpp:945-962`). Every response sets `Access-Control-Allow-Origin: *` (`:176`); no token, no `Origin`/`Host` check seen.

| Method + path | Request | Response | Handler |
| --- | --- | --- | --- |
| GET `/setup`, `/setup.html`, `/ui/<file>` | - | HTML/JS/CSS from `ui_dir` (`..` and `\` rejected) | `wsmd.cpp:1047,1167-1175` |
| GET `/api/setup/plan` | - | see 3.1 | `:1111` |
| POST `/api/setup/storage` | - | `{"ok":true}` / `{"ok":false,"cancelled":true}` / 409 `{error}` | `:1129` |
| GET `/api/setup/progress` | - | `{"state","percent","title","detail","error","busy"}` | `:1142` |
| POST `/api/setup/begin` | `{"runtime":..,"license_accepted":true[,"retry":true]}` | `{"ok":true}` / 400 `{error}` | `:1144` |
| POST `/api/setup/repair` | body `"<vm> <port>"` (`[A-Za-z0-9_-]{1,39}`) | `{"ok":true}` | `:1150` |
| GET `/api/setup/frame` | - | BMP of guest screen (QMP screendump of **default** runtime socket) | `:1431` |
| POST `/api/setup/click` | `"x,y"` (QMP 0..32767) | `{"ok"}` | `:1442` |
| POST `/api/setup/key` | qcode string | `{"ok"}` | `:1453` |
| GET `/api/setup/telemetry` | - | `{disk_mb, host_free_ram_mb, has_template}` | `:1458` |
| GET `/api/provision/status`, POST `/start` (410 Gone), `/delete`, `/stop`, `/deploy-agent`, `/api/template/save` | legacy `ProvisionState` (a child-process runner scraping reims-ctl output, `wsmd.cpp:310-380,413-450`) | - | `:1413-1480` |

WebView2 **native** messages (`add_WebMessageReceived`, source must equal `http://127.0.0.1:17421/[#..]`) exist only for runtime-password get/set/capabilities and drag-and-drop install (`wsm_manager_launcher.cpp:240-300`), not for setup.

### 4.2 Host <-> QEMU (QMP over AF_UNIX `qmp.sock`, per-command connect; `QmpUnixClient`)

Commands issued by setup: `query-status` (liveness, run state), `screendump {filename,device:"gfx",head:0,format:"ppm"}` to `cache\tmp\prov_screen.ppm`, `input-send-event` with `key/qcode`, `abs x/y` (0..32767), `btn left` (clicks have 30/80 ms sleeps, `qmp_unix.cpp:211-240`), `stop`, `quit`. Keystroke typing: `type_ascii_text(hold 12 ms, gap 12 ms)` (`qmp_unix.hpp:33`) with high-res timers -> ~40 chars/s. QEMU serves **one client per QMP socket**; setup uses the vm's `qmp.sock` created by reims-ctl; after first boot WSM adds `wsm-in.sock` and `wsm-cap.sock` for the long-lived `QmpSession`s (`qmp_unix.hpp:44-58`).
Host <-> reims-ctl: process spawn with `XDG_DATA_HOME=<root>\runtime`, `XDG_CACHE_HOME=<root>\cache` set **in the daemon's own process environment** (`SetEnvironmentVariableA`, `provisioner.cpp:204-205`; process-global, shared by all threads), stdout/stderr piped, stdin NUL, `CREATE_NO_WINDOW`, assigned to a Job Object so children can be killed on Quit (`child_processes.hpp:19-33`). Sub-commands used: `create`, `start`, `stop [--force]`, `set <vm> --extra-args|--env K=V|--network|--audio|--memory|--ssh-port|--disk-controller`, `eject`, `delete --yes` (`wsmd.cpp:1425`).

### 4.3 Host <-> guest

| Phase | Channel | Format/auth |
| --- | --- | --- |
| Recovery install | Keystrokes in (QMP), screen colour out (screendump) | Pure-Bash CRC32 (poly 0x04C11DB7, length appended, init 0, final NOT) verified before running typed scripts (`recovery_script.hpp`) |
| Offline setup | Read-only FAT USB `WSMPAYLOAD` backed by QEMU `vvfat` of a host dir | Files: `authorized_keys`, `password`, `kcpassword`, script. No auth; trust = local disk. Host dir removed after |
| After first boot | `ssh` (Windows OpenSSH) to `127.0.0.1:<vm.toml ssh_port>` as `wsm` with ed25519 key; options `-o IdentitiesOnly=yes BatchMode=yes StrictHostKeyChecking=no UserKnownHostsFile=NUL ConnectTimeout=8` | Scripts passed as `printf %s <base64> \| base64 -D \| sudo -n /bin/sh` (`:989-992`) or via stdin `/bin/sh -s` (`runtime_password.cpp:34-42`; secret not on command line) |
| Password | `runtime\config\guest\password` plaintext; guest: `dscl . -passwd`, `/etc/kcpassword`, `security set-keychain-password` | `runtime_password.cpp:150-175`; pending file `password.pending` for atomic change/reconcile |

SSH port forward is `127.0.0.1:<port> -> :22` and exists only when networking is on (`ssh_port.hpp:2-3`, `provisioner.cpp:1121`).

## 5. Threading model

- `wsmd` HTTP loop = one thread; each request holds `apps_mu` and `api_mutex` for its duration (`wsmd.cpp:1035,1039`). **`/api/setup/storage` calls `pick_storage_folder()` which `join()`s a modal dialog thread inside the request** (`:136-163,1134`), blocking all other API requests (including `/api/setup/progress`, tray actions are separate) until the user closes the dialog. Also `plan()` (WHPX probe, disk property IOCTLs, directory scan) runs inline.
- Provisioner worker: one `std::thread` per run (`begin` `:1416`, `repair_first_boot` `:1364`). `running_` atomic guards re-entry. `begin()` sets `running_` before `join()`ing the previous worker (safe because the old worker sets `running_=false` last).
- Shared state: `snap_` only through `mu_` (`set/fail/snapshot`, and `snap_.percent/detail` direct writes inside lambdas `:603-606, 653-658, 729-731, 1213-1215`); `log()` writes the file **while `mu_` is held** in `set()` (`:96-100`) so a slow disk stalls `/api/setup/progress`.
- Non-atomic: `vm_`, `vm_dir_`, `ssh_port_`, `setup_crash_restarts_` mutated by `repair_first_boot` (`:1358-1360,1372-1374`) while HTTP threads call `plan()` (reads `root_` only) - benign today, fragile.
- `reims()` blocks with `WaitForSingleObject(INFINITE)` (`:235`) - no timeout, **no cancellation of setup at all** (no cancel method on `Provisioner`; Quit does `stop_child_processes` + `ExitProcess`, `wsmd.cpp:987-1017`). `~Provisioner` detaches the worker whose lambda captures `this` (`:86`) - UAF if the object were destroyed before exit (mitigated by ExitProcess).
- `SetEnvironmentVariableA("XDG_*")` is process-global (`:204-205`); the legacy `ProvisionState::start_command` sets the same variables (`wsmd.cpp:367-368`) - concurrent setup + legacy provision could interleave **(inferred low)**.
- Progress is polled by the UI every 2 s; there is no push/event stream.
- UI-thread blocking: Provisioner never runs on the UI thread. The wizard JS has no blocking calls except the storage dialog described above.

## 6. Persistent state (under `<WSM root>`, normally `%LOCALAPPDATA%\Programs\WSM`)

| Path | Created by | Content |
| --- | --- | --- |
| `runtime\reims-ctl\vms\wsm-default\vm.toml` | reims-ctl | VM definition: `memory_mib`, `ssh_port`, env, extra args, disk controller (parsed by `ssh_port.hpp`, `setup_memory.hpp`) |
| `...\vms\wsm-default\disk.qcow2` | reims-ctl | macOS system disk, qcow2, 128 GiB virtual (comments `provisioner.cpp:478`, `runtime_host.hpp:41`); grows to ~40 GB during install, ~20 GB after, compacted to ~18.7 GB (`docs/PERFORMANCE.md:9`) |
| `...\vms\wsm-default\opencore.qcow2` | reims-ctl **(inferred from `vm_manager.cpp:26`)** | OpenCore EFI disk |
| `...\vms\wsm-default\qmp.sock, wsm-in.sock, wsm-cap.sock, qemu.log` | reims/WSM | QMP sockets, QEMU log |
| `...\vms\wsm-default\wsm-installing, wsm-welcome-restart, wsm-profile` | WSM | Resume/one-shot/disk-profile markers |
| `runtime\reims-ctl\installers\macOS-*-offline-installer.img` (+ `.part`, `.lock`) | reims-util | 13-20 GB installer disk (plan accepts > 10 GB, `:131-133`); deleted by `post_setup_cleanup` |
| `runtime\reims-ctl\{vms,installers}`, `cache\tmp` | junctions when storage relocated | -> `<chosen>\WSM-Runtime\{vms,installers,tmp}` (`runtime_storage.cpp`) |
| `runtime\config\runtime-ready.json`, `license-acceptance.json` (timestamp, text, "accepted_via"), `setup-running`, `setup-cleaned`, `compact-pending`, `storage-path.txt`, `installer-path.txt` | WSM | flags |
| `runtime\config\guest\id_ed25519`, `.pub`, `password`, `password.pending` | WSM | **Credentials**. Key ACL-locked to current user (or copy under `%LOCALAPPDATA%\WSM\ssh\<hash>\`); password has no explicit ACL (inherits install dir ACL) |
| `runtime\config\share-token` | wsmd | WebDAV share token (not setup) |
| `runtime\templates\macos-base.qcow2` | legacy `/api/template/save` | optional snapshot |
| `cache\tmp\wsm-payload\` | setup | transient clear-text payload (removed `:1117`; **left behind if the process dies mid-setup**) |
| `cache\tmp\prov_screen.ppm` | setup | latest screendump (full-res PPM overwritten each capture) |
| `cache\webview2\` | launcher | WebView2 profile |
| `logs\provision.log` (append-only, never rotated), `installer-error-screen.ppm`, `last-installer-screen.ppm`, `last-account-screen.ppm`, `last-signin-screen.ppm` | setup | diagnostics; log tail is included in the exported report (`wsmd.cpp:234`) |
| `cache\cargo\bin\reims-ctl.exe`, `reims-util.exe`; `runtime\reims-ctl\qemu\current\`, `...\prebuilt\` | packaging | tool + QEMU payload |

Guest-side state (on the macOS disk): user `wsm` uid 501, `/etc/sudoers.d/wsm`, `/etc/kcpassword`, `~wsm/.ssh/authorized_keys`, `/Library/WSM/{first-login-watchdog.sh,trim-version}`, launchd override DBs, Managed Preferences, `.wsm-setup-done`.

## 7. Tests

| Test | What it covers | Run in CI (`.github/workflows/ci.yml:40`)? |
| --- | --- | --- |
| `tests/wsm_app_sync_tests.cpp` (+ `runtime_password.cpp`) | `recognize_setup_assistant` against 21 160x90 PPM fixtures re-projected to 1920x1080, 1818x1033, 1920x1200, 3440x1440, 1744x984, 2560x1440, retina 3488x1968/3616x2040, 1280x720/800 (`:255-340`); false-positive guard (blank pill, `normal_app.ppm`); `setup_action_clickable`, restart-due predicates (`:151-162`); `setup_memory_mib`; `qemu_extra_arg`; `legacy_install_needs_resume`; `recovery_script_cksum` known vectors; `unexpected_setup_stop`; ssh key ACL path logic; password change/reconcile with a fake runner (`:464-501`); `pick_free_ssh_port`; app registry etc. | yes |
| `tests/wsm_runtime_storage_tests.cpp` | junction/storage selection rules | yes |
| `tests/wsm_recovery_script_tests.cpp` | Runs the generated typed-transfer script in real Bash: exact transfer, corrupted/truncated input never executes | **no** (needs MSYS bash found at `toolchains/msys64`; registered only if found, `tests/CMakeLists.txt:35-43`) |
| `tests/wsm-stage-installer-tests.sh` | `wsm-stage-installer.sh` against mocked `stat/df/installer/...` (reuse, partial copy, PackageKit timeout, fast stage) | **no** (same condition) |
| `tests/wsm_qmp_input_tests.cpp`, `wsm_qmp_inheritance_tests.cpp`, `wsm_child_process_tests.cpp` | QMP key mapping, handle inheritance, job object | yes |

Not covered: `Provisioner` itself (no test links it behind a fake `reims`/QMP/SSH; the pure helpers are covered but the 1400-line orchestration is not), `wsm-offline-setup.sh` (not run against any macOS fixture), `wsm-trim.sh`/`wsm-shrink.sh`/`wsm-install.sh`, `setup.js`, HTTP handlers, `drive_kind`, `make_payload`, packaging scripts. CI states it does not boot macOS (`ci.yml:46-47`). Fixtures contain no real user data (templates "blank macOS setup screens", `setup_assistant_templates.inc:1`).

## 8. Technical debt and risks

Severity: H high, M medium, L low.

| # | Sev | Item | Location |
| --- | --- | --- | --- |
| 1 | H | Wildcard CORS + no auth/Origin/Host check on a loopback API that can start setup (`/api/setup/begin` with a forged license acceptance), inject mouse/keys (`/api/setup/click|key`), run PowerShell that kills QEMU and deletes the VM (`/api/provision/delete`), trigger repair. Any web page the user visits (and DNS rebinding) can call it | `wsmd.cpp:176, 1144-1166, 1419-1429, 1442-1457` |
| 2 | H | Download integrity: no checksum/signature/pinning visible in WSM for the macOS image, OpenCore, EDK2 or reims binaries; everything delegated to unseen reims-ctl. Build script fetches rustup with `Invoke-WebRequest` and no hash; CI fetches WebView2 nupkg without hash | `provisioner.cpp:464`, `build-reims-vgpu.ps1:33`, `ci.yml:29-34` |
| 3 | H | Core logic is external and opaque: prebuilt `reims-ctl` is copied from the dev's `cache\cargo\bin` (`build-release.ps1:54`); not reproducible from this repo; its CLI surface (`create/start/stop/set/eject/delete`, `--macos`, `--offline`, `--installer`, `--extra-args`) is a hard API contract with no version check. `REIMS_INSTALL_SKIP_HOST_CHECKS=1` set in dev build (`build-reims-vgpu.ps1:15`) | multiple |
| 4 | H | Screen-scraping fragility: success/failure of every Recovery command = Terminal background colour; Terminal identified by a ~(38,44,56) colour; menu fallback clicks at fixed 872x492 fractions; 21 pixel templates keyed to specific macOS builds/themes; any Apple UI change or non-English UI => `Unknown` (by design never clicks), but then setup stalls into 20-minute/4-hour timeouts | `provisioner.cpp:317-329, 402-412, 426-428`; `setup_assistant.cpp:27-58` |
| 5 | M | Timing/sleep heuristics are everywhere (33 `Sleep` calls): Cmd+R tapped for 25 s ("misses about half the time"), 15 s settle, 6 s after shortcut, 10 s sync wait before `stop`; fixed caps 600 s boot, 180 s/60 s disk, 7200 s copy, 4 h install, 20 min sign-in, 300 s offline script (the script itself sleeps 15 s only on failure). Slow hosts/HDDs hit caps | `provisioner.cpp:505, 897-959, 1098, 646, 1189` |
| 6 | M | Single-instance hard-coding: VM `wsm-default` (`:108,1396`, `wsmd.cpp:1425`), user `wsm` uid 501, port 17421, VNC `127.0.0.1:15` (TCP 5915) shared by all VMs, global `runtime-ready.json` and `setup-running`, one `guest\` key/password dir, `ssh_port` default 2222 | multiple |
| 7 | M | `plan()` loops over all installer images without `break`, last directory entry wins; multiple cached versions pick arbitrarily (also drives `--installer` path) | `provisioner.cpp:129-141` |
| 8 | M | Credentials: runtime password plaintext on disk, no ACL set explicitly (key gets ACL, password does not); also shown/returned to UI (`runtime-password:get`). `NOPASSWD: ALL` sudo for `wsm`; kcpassword is reversible by design; password also in `cache\tmp\wsm-payload\` until removed (survives hard crash) and exposed to the guest on a USB stick | `provisioner.cpp:842-856, 1117`; `wsm-offline-setup.sh:35,55` |
| 9 | M | `StrictHostKeyChecking=no`, `UserKnownHostsFile=NUL` on every SSH call - OK on loopback but any local process listening on the SSH port (QEMU forward is the only protection; `pick_free_ssh_port` bind-checks only at start) can impersonate the guest and receive the base64'd scripts/secrets (e.g. `runtime_password.cpp` ships the new password) | `provisioner.cpp:990,1000,1010,1026,1163`; `runtime_password.cpp:35-37` |
| 10 | M | Destructive disk command driven by text heuristics: `diskutil eraseDisk` on "the last internal physical disk without OPENCORE|Installer|RECOVERY"; scoped to the VM, but a wrong disk match inside Recovery is unrecoverable without wipe | `provisioner.cpp:582-584` |
| 11 | M | `Failed` is terminal for UI: no cancel; user cannot abort a 2-hour setup except by quitting WSM; `reims()` waits INFINITE | `:235` |
| 12 | M | HTTP API single-thread + blocking folder dialog inside request (progress polling and everything else stall); `begin` parses JSON by `find` | `wsmd.cpp:136-163,1146` |
| 13 | M | `logs\provision.log` unbounded append, opened per line, with typed guest commands logged; `set()` logs under `mu_` | `:88-100` |
| 14 | M | macOS version coupling: `--macos tahoe`, Tahoe-specific workarounds (UserAccountUpdater/IndexSettings deadlock, MiniBuddy keys, `DidSee*` list generated by grepping Tahoe's Setup Assistant, reduceTransparency footer geometry). Version-specific plist keys and `startosinstall` flags may differ on Sonoma/Sequoia | `wsm-offline-setup.sh:65-73,170-171,215-246`; `setup_assistant.cpp:122-129` |
| 15 | M | Setup scripts located by `<root>\src\wsm-guest\...` path at runtime; missing file -> user message "Repair the WSM installation" | `provisioner.cpp:595-597,857-859` |
| 16 | L | Percent regress: `FirstBoot` 96 then `Finishing` 94 | `:1120,1381` |
| 17 | L | Dead code: `wait_for_marker` stub, `ssh_port_`, `qemu_img_`, `share_dir_`, `repair_first_boot` port arg; `wsm-guest-agent` deploy script; `wsm_cli qmp-reset-hold` | `:394, 1359`; `provision-guest.ps1` |
| 18 | L | `.iss` and `build-release.ps1` version defaults disagree (`0.2.5` vs `0.2.0`); `version.hpp:2` comment refers to `WSM-Setup.iss` (file is `wsm-setup.iss`); scripts hard-code `F:\WSM` | `wsm-setup.iss:2-3`, `build-release.ps1:16` |
| 19 | L | `esc()` JSON escaping drops control chars < 0x20 silently and does not escape `\t`/`\r`; UTF-8 passes through (fine) | `provisioner.cpp:34-42` |
| 20 | L | Install-time RAM boost to 8 GiB for hosts >= 24 GiB, 4 GiB minimum for 8 GiB hosts; WHPX commit check uses `ullAvailPageFile` (commit charge) not physical | `:456-459, 1431-1439` |
| 21 | L | Wizard runtime "Lightweight" disabled placeholder; `S.runtime` posted but ignored | `setup.js:84,202` |
| 22 | L | Winget manifest says `License: Proprietary` while repo is Apache-2.0 | `make-manifests.ps1:65` |

## 9. WSMac extension points

### 9.1 Reuse directly for a headless `wsmac --install --version <name>`

- Link the static lib `wsm-appman` (contains `provisioner.cpp`, `setup_assistant.cpp`, `runtime_storage.cpp`, `src/wsm_cli.cpp` shows a CLI already exists as `wsm.exe`; `src/wsm-runtime/CMakeLists.txt:1-47`). `Provisioner` has **no GUI dependency**: constructor takes the root, `begin(true, err)` starts the worker, poll `snapshot()` / `busy()` and print `state/percent/title/detail` (that is exactly what the wizard polls). CLI must `join`/wait until `busy()==false` (destructor detaches). License acceptance = an explicit `--accept-license` flag mapped to `begin(license_accepted=true)`; it writes `license-acceptance.json` with a hard-coded "accepted_via: ... setup wizard" string (`:1411-1413`) that should be made truthful for CLI use.
- `plan()` for pre-flight (WHPX, disk space, drive kind), `select_runtime_storage()` for `--storage <dir>` (pure function; the folder picker is the only GUI part, `wsmd.cpp:136`).
- Everything in `wsm-guest/provision/*.sh` is version-agnostic enough to reuse; `wsm-guest/agent/*` runs post-boot over SSH.
- `reims()` argument surface is the true installer API; a CLI could bypass `Provisioner` entirely and call `reims-ctl create <name> --macos <ver>` (if reims-ctl supports other values: **unknown**).

### 9.2 Tied to GUI / single-instance (must change)

- HTTP+wizard flow (`setup.js`, `/api/setup/*`), WebView2 launcher choosing `/setup`.
- Hard-coded: `--macos tahoe` (`:464`), `vm_ = "wsm-default"` (`provisioner.hpp:108`), `runtime-ready.json` global flag, `setup-running` global lock, `runtime\config\guest\*` single key/password, 'wsm' account, VNC `-vnc 127.0.0.1:15`, `runtime_ssh_port(root)` default VM in `runtime_password.cpp`/`ssh_port.hpp`, QMP `QmpUnixClient()` default path in `/api/setup/click|key|frame`, Tahoe-only templates.
- Output/IO: provisioner reports to `logs\provision.log` + snapshot only; no stdout, no exit code mapping; no cancel.

### 9.3 Multiple instances / versions

- Per-VM paths already derive from `vm_dir_ = root\runtime\reims-ctl\vms\<vm>` and `repair_first_boot(vm, ...)` proves the pipeline works with another VM name (`:1355-1378`, comment "tests the step on a copy" `provisioner.hpp:56-58`). Plan: (1) make `vm_` a constructor/begin parameter and `macos` a parameter replacing the literal at `:464`; (2) per-VM `runtime-ready-<vm>.json`/`setup-running-<vm>`, `guest\<vm>\{id_ed25519,password}` (touch `ssh_private_key.hpp:68`, `make_payload`, `runtime_password.cpp:15-17`), per-VM VNC port and `ssh_port`; (3) installer discovery keyed by version name (fix 8.7: pick by name instead of last-wins); (4) plan and size estimates per version (`19.7 GB`, `40 GB` constants `:162-163`); (5) extend/replace `samples[]` per macOS version (or rely on 3.7 layer 1+2 which need no templates; detection-only use of templates then degrades gracefully to `Unknown`). OpenCore/board-ID per version is inside reims-ctl; older macOS may need a different OpenCore config **(unknown)**.
- Each version should have its own installer image file name (already `macOS-<..>-offline-installer.img`) so multiple can coexist.

### 9.4 Slot-in points for Homebrew / Xcode / keychain provisioning

- **Post-first-sign-in hook** between `wait_for_first_sign_in()` success and `step_finish()` (call sites: `run()` `:1497-1499`, `:1472`, `repair_first_boot` `:1366-1369`). At that point network is on (`:1122`), SSH + passwordless sudo work, user `wsm` owns the console and Finder is up. Run extra scripts using the safer stdin pattern from `runtime_password.cpp:run_guest_script` (`ssh ... /bin/sh -s`) instead of base64 on the command line.
- Homebrew: needs network + Xcode Command Line Tools -> run after 96% (not in Recovery, where network is off); non-interactive `NONINTERACTIVE=1` install as `wsm` (admin, NOPASSWD sudo already present). Persist `PATH` in `~wsm/.zprofile` (extend `wsm-offline-setup.sh` section 5 or a new `agent/wsm-brew.sh` copied with `copy_to_guest` like `wsm-trim.sh`).
- Xcode: `wsm-install.sh` already handles `.xip/.dmg/.app` plus `xcode-select -s`, license accept, `-runFirstLaunch`, `DevToolsSecurity`, `_developer` group (`:54-62`); a CLI `wsmac xcode install <xip>` can call it directly (`app_installer.cpp:244-296` shows the transport: copy script, run `zsh ~/Library/Caches/WSM/wsm-install.sh <file> <icondir>`, parse `APP`/`STAGE`/`ERROR` lines).
- Keychain: login keychain is created at first login with the account password (auto-login uses `kcpassword`; auto-login does not unlock the keychain). For CLI sessions add `security unlock-keychain -p "$(cat password)"` over SSH, and note `runtime_password.cpp:165` already syncs the keychain password on password change. Per-VM password handling will be needed first (9.3).
- Offline (Recovery) additions belong in `wsm-offline-setup.sh` (writes to the Data volume only, no network); anything needing network or user-session context belongs in the post-sign-in hook or the already-running `wsm-trim.sh` flow (`window_streamer.cpp:748`).

### 9.5 Suggested cleanups before forking

Remove/replace the unauthenticated wildcard-CORS API (add per-install bearer token injected into WebView2 and CLI), add a cancellable `Provisioner` (timeouts around `reims()`), abstract `reims`/QMP/SSH behind interfaces so the 1400-line orchestration can be unit-tested with fakes, pin and verify downloaded artifacts (or at minimum record reims-ctl's version/hashes in `licenses\`), and record the real upstream revisions per `THIRD_PARTY_NOTICES.md:22-24`.
