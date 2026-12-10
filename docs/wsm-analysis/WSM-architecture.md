# WSM architecture: reverse-engineering synthesis (for the WSMac fork)

Subject: WSM v0.2.5 (`src/wsm-runtime/include/wsm/version.hpp:5`), clone HEAD `4580bd15`. All `path:line` citations are relative to the WSM root (`H:/Coding/_untrusted/WSM`). Analysis is static; nothing was built or run. **(inferred)** = not read directly in source.

Detail notes (this document links instead of copying):
- [01-host-runtime.md](notes/01-host-runtime.md): wsmd, RuntimeHost, CLI, launchers, updater, build, tests
- [02-setup-provisioning.md](notes/02-setup-provisioning.md): Provisioner, Setup Assistant, guest scripts, packaging, licenses
- [03-display-input-guest.md](notes/03-display-input-guest.md): WindowStreamer, compositor, input, clipboard, WebDAV, legacy protocol

Note references below are written `N1 section`, `N2 section`, `N3 section`.

---

## 1. Summary

1. WSM ("Windows Subsystem for macOS") runs macOS Tahoe 26 (x86_64 only) in QEMU with WHPX acceleration on Windows 10 21H2+/11. macOS app windows are shown as individual native Win32 windows (rootless), with Start Menu shortcuts per Mac app.
2. Host code is C++20/CMake/MSVC, Windows-only: 4 executables that matter (`wsmd`, `WsmManager`, `wsmlaunch`, `wsm`) plus a static library `wsm-appman` that holds almost all logic. The UI is an HTML/JS page served by wsmd and shown in WebView2.
3. **Delegated to external binaries not in this repo:** `reims-ctl.exe` / `reims-util.exe` (Rust, from `steelbrain/reims-vgpu`) do QEMU command-line construction, VM creation (`vm.toml`), macOS download from Apple, OpenCore/EDK2 assembly, VM start/stop. A patched QEMU (with `reims-graphics-pci`, 3 WHPX Win10 patches) is shipped prebuilt. WSM only shells out (`runtime_host.cpp:37`, `provisioner.cpp:78`).
4. **In-repo:** daemon + HTTP API (`wsmd.cpp`), runtime lifecycle/idle policy (`runtime_host.cpp`), setup state machine incl. Recovery keystroke automation and Setup-Assistant pixel recognition (`provisioner.cpp`, `setup_assistant.cpp`), window streaming and input (`window_streamer.cpp`), DirectComposition compositor, WebDAV share, app install pipeline, updater, shell integration, Inno/winget packaging.
5. **Live guest channel is agentless:** SSH (`wsm@127.0.0.1:<ssh_port>`), one long-lived JXA `osascript` watcher over SSH (window list, clipboard), QMP over AF_UNIX (input, screendump), QEMU VNC `127.0.0.1:5915` (pixels). No code is compiled into macOS.
6. **Dead code:** `VmManager::build_qemu_command` (`vm_manager.cpp:27-105`; only reachable via `GET /api/vm/cmdline` and `wsm vm-cmd`, so it is NOT the real QEMU command line); the Obj-C guest agent `src/wsm-guest-agent/` and `GuestBridge` on TCP 4445 (constructed, `start()` never called, `wsmd.cpp:656-658,1645`); most of `protocol.hpp` (only its event structs are live, as in-process types).
7. Control plane is one unauthenticated loopback HTTP server (`127.0.0.1:17421`, `ACAO: *`, single-threaded, blocking). `wsm.exe` never talks to it.
8. Security posture is weak for a local daemon: CSRF/DNS-rebinding reachable control API, remote-crash `url_decode`, PowerShell argument injection, plaintext guest password, unauthenticated VNC, RW share of all drives. See section 9 (TD-01..).
9. The updater and winget id are hard-wired to upstream (`mxhm11cr/WSM`); a fork must retarget or it will install upstream builds over itself (TD-05).
10. Tests: 8 test executables; CI runs 5 headless ones; nothing covers wsmd HTTP, RuntimeHost, Updater, Provisioner orchestration, or any real-VM path.

---

## 2. Component map

### 2.1 CMake targets (`CMakeLists.txt:4-22`, `src/*/CMakeLists.txt`)

C++20, no extensions; MSVC `/W4 /utf-8 /EHsc /MP`; defines `NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS`; output `build/bin`. Subdir order: proto, core, compositor, services, runtime, tests. Windows/MSVC only. Project version is `0.1.0` (`CMakeLists.txt:2`), not `0.2.5` (TD-36).

| Target | Type | Sources | Links |
|---|---|---|---|
| `wsm-proto` | INTERFACE | `protocol.hpp` | none |
| `wsm-core` | STATIC | `host_probe.cpp`, `vm_manager.cpp`, `qmp_unix.cpp` | proto, `WinHvPlatform` (static import lib, `wsm-core/CMakeLists.txt:13`), dxgi, ws2_32 |
| `wsm-compositor` | STATIC | `compositor.cpp` | proto, d3d11, dxgi, dcomp, user32 |
| `wsm-services` | STATIC | `services.cpp` (clipboard, WASAPI, `SharedFolderManager`) | proto, ole32, user32 |
| `wsm-appman` | STATIC | `app_registry, guest_bridge, shell_integration, provisioner, runtime_host, window_streamer, setup_assistant, runtime_storage, app_installer, webdav_server, updater` (`wsm-runtime/CMakeLists.txt:1-13`) | core, compositor, services, ws2_32, ole32, shell32, advapi32, psapi, winhttp, bcrypt |
| `wsmd` | console exe (hidden via `CREATE_NO_WINDOW`) | `wsmd.cpp` (1651 lines; composition root + HTTP router) | core, compositor, services, appman |
| `WsmManager` | WIN32 exe | `wsm_manager_launcher.cpp`, `runtime_password.cpp` | core, static `WebView2LoaderStatic.lib`, dwmapi, ole32 |
| `wsmlaunch` | WIN32 exe | `wsm_app_launcher.cpp` | ws2_32, shell32 (TaskDialog via `LoadLibrary`) |
| `wsm` | console exe | `wsm_cli.cpp` | core, compositor, services, appman |
| `wsm_icon_res` | custom | `wsm.rc` via `${CMAKE_RC_COMPILER}` (`CMakeLists.txt:60-69`) | linked into the 4 exes |

Other source trees: `src/wsm-manager/` (HTML/JS UI: `index.html`, `setup.html`, `app.js`, `setup.js`, `styles.css`), `src/wsm-guest/{agent,provision}/` (shell scripts run in macOS), `src/wsm-guest-agent/` (dead Obj-C agent), `src/wsm-arm64/` (README only), `packaging/`, `scripts/` (dev only, hard-coded `F:\WSM`), `tests/`.

### 2.2 Module responsibilities

| Module | File | Role |
|---|---|---|
| Composition root + HTTP API | `wsmd.cpp` | Wires everything, idle/keep-warm policy, session-end handler, router (~70-branch `if/else`, `:1041-1638`) |
| `RuntimeHost` | `runtime_host.cpp` | Runtime owner: status (`qemu.pid` + QMP), pause/resume, start/stop/set via reims-ctl, QEMU extra-args profile, `qemu-img` compaction |
| `Provisioner` | `provisioner.cpp` (1502 l) | Setup state machine on its own thread |
| Setup-Assistant recogniser | `setup_assistant.cpp`, `setup_assistant_templates.inc` | Pure `recognize_setup_assistant(rgb,w,h)` |
| `WindowStreamer` | `window_streamer.cpp` (2028 l) | Window discovery, capture, input, focus, clipboard, share mount, app launch, guest exec |
| `RootlessCompositor` | `compositor.cpp` (1093 l) | One Win32 window + DXGI/DComp swapchain per Mac window |
| Services | `services.cpp` | `ClipboardBridge`, `WasapiAudioBridge` (not fed by anything live), `SharedFolderManager` (not used by WebDAV) |
| `WebDavServer` | `webdav_server.cpp` | Windows drives to macOS |
| `AppRegistry` / `AppInstaller` | `app_registry.cpp`, `app_installer.cpp`, `wsm-install.sh` | App library JSON, drag-drop install pipeline |
| `Updater` | `updater.cpp` | GitHub release check/download/silent install |
| `QmpUnixClient` / `QmpSession` | `qmp_unix.cpp` | AF_UNIX QMP: one-shot and persistent |
| `VmManager` | `vm_manager.cpp` | Legacy; effectively dead for launching |
| Host probe | `host_probe.cpp` | WHPX/DXGI/Vulkan/OS probe (`/api/system`, `wsm doctor`) |
| Shell integration | `shell_integration.cpp` | .icns to .ico, `.lnk` per app (`wsmlaunch.exe "<bundle-id>"`, AUMID `WSM.App.<id>`), HKCU file associations |
| Tray | `tray_icon.hpp` | Menu: Open WSM / Stop macOS / Quit WSM completely |
| Header-only policy helpers | `runtime_idle.hpp`, `runtime_desktop.hpp`, `vm_health.hpp`, `ssh_port.hpp`, `ssh_tools.hpp`, `ssh_private_key.hpp`, `qemu_extra_args.hpp`, `reims_registry.hpp`, `guest_app_path.hpp`, `recovery_script.hpp`, `setup_resume.hpp`, `setup_memory.hpp`, `drive_kind.hpp`, `input_batches.hpp`, `window_focus.hpp`, `window_pixels.hpp`, `child_processes.hpp`, `process_identity.hpp`, `paths.hpp` | Pure, mostly unit-tested; usable without wsmd |

Key types: `RtState {NotInstalled, Off, Starting, Running, Paused, Stopping}` (`runtime_host.hpp:21-28`; API strings `ready`/`stopped`, `runtime_host.cpp:23-33`; wsmd downgrades `ready` to `waiting_for_guest`/`setup_attention`, `wsmd.cpp:1237-1239`). `ProvState` 12 values (`provisioner.hpp:23-26`). `UpdateState` (`updater.hpp:25-38`).

### 2.3 External binaries (not in repo; N1 2.2, N2 2.2)

| Binary | Path (rel. to WSM root) | Located by |
|---|---|---|
| `reims-ctl.exe`, `reims-util.exe` | `cache\cargo\bin\` | hard-coded `runtime_host.cpp:37`, `provisioner.cpp:78` |
| Patched QEMU (`qemu-system-x86_64.exe`, `qemu-img.exe`, `reims-graphics-pci`, EDK2) | `runtime\reims-ctl\qemu\current\bin\` | hard-coded `runtime_host.cpp:75,274`, `wsmd.cpp:442` |
| GPU option ROM + macOS GPU kexts | `runtime\reims-ctl\prebuilt\` | packaging |
| Windows OpenSSH (`ssh`, `scp`, `ssh-keygen`) | System32\OpenSSH, Program Files, then PATH | `ssh_tools.hpp:17-36` |
| WebView2 Evergreen runtime | system | `wsm_manager_launcher.cpp:205` |

### 2.4 Process/channel diagram

```
 Windows host (user session)                                              macOS guest (QEMU+WHPX)
 ------------------------------------------------------------------      -------------------------
 Explorer / Start Menu .lnk
    |  wsmlaunch.exe <bundle-id> | --install <file> | --background
    |    HTTP POST/GET  (ensure_service(): spawn wsmd if port refused)
    v
 +-------------+  HTTP 127.0.0.1:17421 (no auth, ACAO *)   +----------------------------------+
 | WsmManager  |<----------------------------------------->|  wsmd.exe                         |
 | (WebView2:  |   WebView2 postMessage (password, drop)   |  main thread: HTTP router         |
 |  index.html |                                           |  + idle/appsync/updater/hide thr  |
 |  setup.html)|                                           |  + Provisioner worker             |
 +-------------+                                           |  + WindowStreamer x7 thr          |
 tray icon (in wsmd) -- atomic tray_request ------------->  |  + Compositor pump (HWNDs)        |
                                                           |  + WebDAV :17422 (thr/conn)       |
 wsm.exe (CLI, in-process only, never calls wsmd)          +--+------+------+------+-----------+
                                                              |      |      |      |
        spawn, pipes, XDG_* env: reims-ctl.exe  <-------------+      |      |      |
            (create/start/stop/set/eject/delete; builds QEMU args)   |      |      |
                 |                                                   |      |      |
                 v                                                   |      |      |
        qemu-system-x86_64.exe  (child of reims-ctl)                 |      |      |
           qmp.sock  <--- AF_UNIX one-shot QMP (status, stop, cont)--+      |      |
           wsm-in.sock  <-- QmpSession (input-send-event) ------------------+      |
           wsm-cap.sock <-- QmpSession (screendump ppm) -----------------------+   |
           VNC 127.0.0.1:5915 ---- RFB 3.8 raw (pixels) ---------------------------+
           hostfwd 127.0.0.1:<ssh_port> -> :22 <--- ssh.exe / scp.exe (per call, + persistent
                                                     JXA watcher, + persistent `zsh -s`) -------> sshd, user wsm
           user-net 10.0.2.2:17422 <------------------ mount_webdav (guest -> host) -------------- ~/Windows
                                                                                  (TCP 4445 agent: NOT started)
```

---

## 3. Dependencies

### 3.1 Build-time

| Item | Detail | Source |
|---|---|---|
| MSVC / VS 2022, CMake, C++20 | CI generator `Visual Studio 17 2022 -A x64` | `ci.yml` |
| WebView2 SDK 1.0.4370.26 (NuGet, static loader) | extracted into `third_party/webview2` (not in clone; configure fails without it); CI download has no hash | `CMakeLists.txt` (`WSM_WEBVIEW2_DIR`), `ci.yml:26-34` |
| Windows SDK libs | WinHvPlatform, dxgi, d3d11, dcomp, ole32, shell32, advapi32, psapi, winhttp, bcrypt, ws2_32, dwmapi | target links above |
| Inno Setup (ISCC) | `packaging/wsm-setup.iss`; per-user install `{localappdata}\Programs\WSM`, `PrivilegesRequired=lowest` | N2 2.2 |
| PowerShell packaging | `packaging/build-release.ps1`, `copy-licenses.ps1`, `winget/make-manifests.ps1` | N2 2.2 |
| Release-tool chain for external binaries | MSYS2 CLANG64 + rustup (`win.rustup.rs`, no hash) to build reims-ctl; QEMU baseline `steelbrain/qemu-reims-vgpu@4571bc5f...` + 3 patches (`packaging/patches/QEMU-SOURCES.txt`); hard-coded `F:\WSM` | `scripts/build-reims-vgpu.ps1:33,40` |

### 3.2 Runtime (host)

- Windows: AF_UNIX (1803+), WHPX (Windows Hypervisor Platform feature enabled), D3D11 hardware adapter, Vulkan loader (`wsm doctor` requires it, `wsm_cli.cpp:164`), WASAPI, WebView2 runtime, OpenSSH client, `tar.exe` (System32, packs `.app`), optional `C:\Program Files\7-Zip\7z.exe` (legacy import), `winget` (updater), `libusb-1.0.dll`/UsbDk (USB passthrough, shipped inside QEMU dir) (N3 2).
- README floor: Win10 21H2+. QEMU is patched for WHPX on Win10 19045 (N2 2.2). Win11 DWM attributes set unconditionally (`wsm_manager_launcher.cpp:195-200`).
- Env contract with reims-ctl: `XDG_DATA_HOME=<root>\runtime`, `XDG_CACHE_HOME=<root>\cache` (set process-wide, `runtime_host.cpp:41-42`, `provisioner.cpp:204-205`, `wsmd.cpp:367-368`), `REIMS_CTL_CONFIG_DIR` (`reims_registry.hpp:8-14`), `WSM_ROOT`, `WSM_QMP_SOCKET` (dev), `REIMS_VGPU_WINDOW`/`REIMS_VGPU_LOG`.

### 3.3 Runtime (guest) - tools WSM scripts rely on

zsh, `osascript -l JavaScript`, `pbcopy`, `base64 -D`, `open`, `launchctl asuser`, `mount_webdav`, `sfltool`, `hdiutil`, `installer`, `startosinstall`, `ditto`, `xip`, `sips`, `codesign`, `lsregister`, `diskutil`, `dscl`. Guest user `wsm` (uid 501) with `NOPASSWD: ALL` sudo and sshd key auth, created offline from Recovery (N2 3.8).

### 3.4 Third-party binaries, licenses, redistribution (N2 2.3)

| Component | License | Obligation for a WSMac release |
|---|---|---|
| WSM original | Apache-2.0 (`LICENSE`, `NOTICE`) | Keep notice; winget manifest says `Proprietary` (`make-manifests.ps1:65`), inconsistent (TD-46) |
| QEMU (patched) | GPL-2.0 | Ship corresponding source/patches (`QEMU-SOURCES.txt` + `licenses\qemu-patches`, `build-release.ps1:87-89`); a link to "latest" is not enough (`THIRD_PARTY_NOTICES.md:33-36`) |
| reims-vgpu / reims-ctl, metal2vulkan | GPL-2.0-or-later OR LGPL-3.0-or-later | Notices + source offer for any binary shipped |
| EDK2 firmware | mixed (BSD-2-Clause-Patent etc.) **(inferred)** | `edk2-licenses.txt` mandatory (`copy-licenses.ps1:23-24`) |
| maclator, rebar | MIT | Notice (only LICENSE copied; not used in live path) |
| OpenCore (acidanthera) | BSD-3 / GPL parts **(inferred)** | Notice only (`THIRD_PARTY_NOTICES.md:20`); version/hash unknown, acquired by reims-ctl |
| WebView2 | Microsoft license | Notice; SDK static, runtime Evergreen |
| macOS | Apple EULA | Never shipped (`build-release.ps1:5`); wizard shows acceptance + `https://www.apple.com/legal/sla/` (`setup.js:115-117`), `begin()` writes `license-acceptance.json` (`provisioner.cpp:1411`). **Apple SLA restricts macOS to Apple-branded hardware; legal review needed before distributing WSMac.** |

`copy-licenses.ps1:9-22` fails packaging when any of 14 required texts is missing; CI checks too (`ci.yml:41-45`).

---

## 4. Execution flows

### 4.1 Setup / install (N2 3)

UI path: `WsmManager` loads `/setup` if `runtime\config\runtime-ready.json` is absent (`wsm_manager_launcher.cpp:235`). Wizard (`setup.js`): welcome, runtime ("full" only), review, install. Steps:

1. `GET /api/setup/plan` (`wsmd.cpp:1111`): WHPX ready, installer reuse, 19.7 GB download + 40 GB disk estimate (`provisioner.cpp:162-163`), drive kind (HDD/USB warning, `drive_kind.hpp:21-48`).
2. Optional `POST /api/setup/storage`: native folder picker inside the request (blocks API), then `select_runtime_storage` replaces `runtime\reims-ctl\{vms,installers}` and `cache\tmp` with NTFS junctions; needs >= 59.7 GB free; refused once any runtime exists (`runtime_storage.cpp:56-97`).
3. `POST /api/setup/begin` with substring-matched `"license_accepted":true` (`wsmd.cpp:1146`), then UI polls `GET /api/setup/progress` every 2 s (`Provisioner::to_json`).
4. `Provisioner::run` (`provisioner.cpp:1405-1500`), guarded by `SetupLock` (`setup-running`):

| Step | State/percent | What happens |
|---|---|---|
| Preflight | Preparing 1 | OpenSSH tools, reims-ctl present, WHPX probe, commit memory, disk space (`:1422-1455`) |
| Create runtime | Downloading/Creating 2 | `reims-ctl create wsm-default --macos tahoe --offline` (or `--installer <img>`) `--memory --cpus --ssh-port --network false --audio false`; then `set --env REIMS_VGPU_WINDOW=1`, install I/O extra-args (`:446-495`) |
| Boot Recovery | BootingRecovery 42 | `reims start`, wait for lit screen, Esc + Shift+Cmd+T via QMP, verify Terminal by pixel colour (38,44,56), (`:497-554`) |
| Disk + stage + install | 46/50/58 | `diskutil eraseDisk APFS`; host types `wsm-stage-installer.sh` into Terminal with 320-char `printf` lines + CRC check (`recovery_script.hpp`); `startosinstall --agreetolicense` (`:556-628`) |
| Wait first boot | Installing 58-92 | progress = disk growth of `disk.qcow2`; restart on `paused/internal-error/io-error/guest-panicked` (<= 6); exit when Setup Assistant recognised (`:630-750`) |
| First-boot setup | FirstBoot 93-96 | generate ed25519 key + 20-char password; payload (`authorized_keys`, `password`, `kcpassword`, `wsm-offline-setup.sh`) on a read-only vvfat USB stick `WSMPAYLOAD`; boot Recovery again via OpenCore hotkey; script writes account `wsm`, sudoers, Setup-Assistant skip markers, auto-login, sshd enable, runtime trims, onto the offline Data volume; graceful QMP `stop`/`quit`; switch to runtime QEMU options; wait for SSH + Finder (`:1051-1353`) |
| Finish | Finishing 94, Ready 100 | `reims eject`, `network true`, `REIMS_VGPU_WINDOW=0`, write `runtime-ready.json`, remove `wsm-installing` (`:1380-1401`) |

"Return channel" from Recovery is the Terminal background colour (green/red) read via QMP `screendump` (`provisioner.cpp:44-51,317-329`). Setup Assistant is pre-empted by offline markers (primary), rescued over SSH (`pkill 'Setup Assistant'`), and only as a last resort pixel-recognised and clicked (4-pass template matcher, mean-abs-diff <= 1.5, `setup_assistant.cpp`). It never types credentials.
Resume points: `vm.toml`, `wsm-installing`, `wsm-welcome-restart`, installer `.img` (> 10 GB, no `.part`), `provision.log` scan (`setup_resume.hpp`). Post-setup: first SSH watcher connection pushes `wsm-trim.sh` (`window_streamer.cpp:748-750`); 25 s later `post_setup_cleanup()` runs shrink, deletes installer images, writes `compact-pending` (`:858-897`).

### 4.2 Runtime start / idle / pause / shutdown (N1 3.1-3.5)

**wsmd startup** (`wsmd.cpp:534-966`): console handler, job object (no kill-on-close), WSAStartup, resolve root (`paths.hpp:16-58`: `WSM_ROOT`, `%LOCALAPPDATA%\WSM\root.txt`, walk up from exe, `%LOCALAPPDATA%\WSM`, `C:\WSM`), reims registry isolation, construct objects, updater thread, compositor start then DPI scale, clipboard, streamer (7 threads), WebDAV, HKCU Run + file associations, idle/app-sync/WinEvent/poll-hide/session threads, audio init, bind 17421 (`return 1` on failure after threads started), tray, accept loop.

**Start** (`RuntimeHost::ensure_running`, `runtime_host.cpp:117-167`; triggered by `/api/vm/start`, app launch, `/api/fs/open`, idle thread keep-warm, WsmManager `wake_runtime`):
1. `status()`: no `vm.toml` = NotInstalled; accept `qemu.pid` only if image file-id equals shipped `qemu-system-x86_64.exe`; QMP `query-status` on `qmp.sock` (1.5 s).
2. Refuse while `setup-running` exists. Running/Starting: done. Paused: QMP `cont`, 250 ms, and if `WHPX: Unexpected VP exit code 4` in `qemu.log`, `reims-ctl stop --force` + `start`.
3. Off: rename stale `qemu.pid`; `apply_profile()` once per boot (`:206-245`): `REIMS_VGPU_WINDOW=0`, extra-args `-vnc 127.0.0.1:15,display=gfx ... -qmp unix:...wsm-in.sock ... -qmp unix:...wsm-cap.sock`, disk profile trial `virtio` with `ahci` fallback (`wsm-profile` marker, 12 min timeout `wsmd.cpp:756-765`); `ensure_free_ssh_port()`; `reims-ctl start wsm-default`.
4. "Guest ready" = SSH watcher connected and `desktop_probe_command()` returns `READY` (Dock+Finder, console user `wsm`, `runtime_desktop.hpp:33-45`).

**Idle / keep-warm thread** (`wsmd.cpp:726-818`, 5 s tick):
- Boot-at-login if `auto-start` + `runtime-ready.json`.
- Idle pause = QMP `stop` after `runtime_idle_ready(...)` held for 3 more minutes (about 3-6 min after last activity; `runtime_idle.hpp:7-10`); vetoed by `setup-running`, `no-autopause`, installer/provisioner busy.
- Optional `idle-shutdown`: Paused for > **7 min** (code `:744`; the comment at `:739-740` saying 10 min is wrong, see TD-37) then resume, `sudo shutdown -h now`, `runtime.shutdown()`.
- Compaction on `compact-pending`: guest `wsm-shrink.sh` (40 min), shutdown, `qemu-img convert -c -O qcow2 -o compression_type=zstd`, `qemu-img check`, atomic swap, restart (`runtime_host.cpp:270-315`); gives up after 3 tries.

**Shutdown:**
- `POST /api/vm/stop` or tray "Stop macOS": SSH `sudo shutdown -h now` (5 s) then QMP `cont` + `reims-ctl stop` (`runtime_host.cpp:317-324`).
- Tray Quit (`wsmd.cpp:980-1016`): graceful shutdown, `stop_child_processes()`, QMP `quit` if a verified QEMU pid is alive, `WM_CLOSE`/`TerminateProcess` WsmManager windows, `ExitProcess(0)`.
- Windows logoff (`:504-520`): `ShutdownBlockReasonCreate`, resume, SSH `sync; sudo shutdown -h now` (8 s), wait up to 45 s.
- Crash: QEMU is not auto-restarted (only the VP-exit-4 case); next start request restarts it. wsmd crash leaves QEMU running; new wsmd re-adopts via `qemu.pid`.

### 4.3 App launch (N1 3.4, N3 3.8)

1. Shortcut runs `wsmlaunch.exe <bundle-id>`: `ensure_service()` (connect to 17421, else spawn `wsmd.exe` detached, poll 100 x 100 ms), `AllowSetForegroundWindow`, `POST /api/apps/launch` (60 s timeout) (`wsm_app_launcher.cpp:39-54,177-211`).
2. wsmd (`wsmd.cpp:1520-1558`): `++foreground_requests`, registry lookup, `runtime.ensure_running()` (blocks HTTP thread through reims start), `streamer.kick()`, `streamer.launch_app(id)` = SSH `sudo -n launchctl asuser $(id -u) sudo -n -u "$(id -un)" open -b <id>` (30 s; Xcode 300 s) (`runtime_desktop.hpp:46-50`). On failure a detached thread retries every 3 s up to 60 times.
3. JXA watcher reports the window, compositor creates the Win32 window. `pending_launches_` keeps the UI in "launching" until a matching window appears.
4. App install: `POST /api/apps/install` (Windows path) -> `AppInstaller::run` (`app_installer.cpp:220-365`): ensure runtime, poll `ssh true` (120 x 2 s), `scp` `wsm-install.sh`, pack `.app` with `tar`, `scp` to `~/Library/Caches/WSM/inbox`, run `zsh wsm-install.sh <file> <icondir>` with `STAGE`/`ERROR`/`APP` line protocol, fetch icon, `AppRegistry::upsert`, shortcuts, launch. Rejects arm64-only binaries (`wsm-install.sh:39-43`).

### 4.4 Window streaming (N3 1.2, 3.1-3.3)

1. Watcher: `ssh ... "test $(stat -f %Su /dev/console) = wsm && exec osascript -l JavaScript -"`, script written to stdin (`window_streamer.cpp:701-709`). JXA polls `CGWindowListCopyWindowInfo` every 50 ms and prints `W`/`K`/`S`/`A`/`C` lines.
2. `apply_window_list` diffs against `wins_` (3-miss grace before removal), creates/updates host windows (id `1<<40 | wid`) via `compositor_.create_or_update_window` (posted to pump thread).
3. Pixels: whole-screen frame from VNC (idle) or QMP `screendump` PPM via `wsm-cap.sock` (while the user interacts; ~36 ms/round, pipelined ~28 fps, ~6 fps idle without VNC). `capture_loop` crops each window rect, masks regions covered by other windows (stale pixels or histogram fill), applies rounded-corner alpha, row-diffs, and calls `present_bgra_frame` with a dirty band (`compositor.cpp:939-986`).
4. Windows owns move/z-order/focus; macOS window geometry is replayed by synthetic guest mouse drags for resize/fit-offscreen; fullscreen is host-only; macOS menu bar is a synthetic window cut from the guest's menu bar by pixel scan (`:1329-1362,1874-1940`). Closing a window sends click + `Cmd+W`; closing the last window after a user close sends `kill -TERM` (`:935-973`).

### 4.5 Input (N3 3.4)

Win32 message (pump thread) -> `InputCallbacks` -> `WindowStreamer::on_*` -> `in_q_` (unbounded deque) -> `input_loop` -> QMP `input-send-event` on `wsm-in.sock`. Windows Ctrl maps to Command, Win key to Control, Alt to Option (`vk_to_qcode`, `window_streamer.cpp:145-190`). Moves coalesce; wheel notches merge (<= 12); press/release never share a command; pacing 10 ms (20 ms extended keys), 3 ms buttons; QMP ack 3 s, 2 retries. Stuck-key reconciliation vs `GetAsyncKeyState`. No IME/`WM_CHAR`, no horizontal wheel, no smooth scroll, US-positional punctuation.

### 4.6 Clipboard (N3 3.6)

Text only, both ways. Guest to host: JXA watches `NSPasteboard.changeCount`, emits `C <base64>` (< 1,000,000 bytes), echo-suppressed by `last_clip_`, then `ClipboardBridge::set_host_text`. Host to guest: `AddClipboardFormatListener` -> `set_guest_clipboard` -> detached thread -> `quick("printf %s '<b64>' | base64 -D | LANG=en_US.UTF-8 pbcopy")`. Requires live watcher session (a logged-in GUI console). No images/RTF/files.

### 4.7 Drive sharing / drag-drop (N3 3.7, 3.9)

- WebDAV server `127.0.0.1:17422`, token as first path segment (32 hex, `runtime\config\share-token`), disabled by `share-off`. Guest URL `http://10.0.2.2:17422/<token>/`; mounted by `mount_webdav` at `~/Windows`, layout `~/Windows/<letter>` for every FIXED/REMOVABLE drive, plus symlinks for known folders and Finder sidebar entries (`window_streamer.cpp:527-562`). Remounted on watcher rising edge and `set_share`.
- Drag Windows file onto a Mac window: if path under a shared drive open in place at `$HOME/Windows/X/...`; else `scp` to `~/Downloads/WSM/`. Mac-to-Windows drag not implemented.
- Not used: the `SharedFolderManager` "never share C:\" policy.

### 4.8 Update (N1 3.6)

`Updater` (`updater.cpp`): load `auto-update` and `update-checked`; wsmd tick (3 min then every 10 min) checks if > 24 h; `POST /api/update/check` is manual. Check = WinHTTP GET `https://api.github.com/repos/mxhm11cr/WSM/releases/latest` (4 MB cap, hand-rolled JSON scraping), first asset `WSM-Setup-*.exe` on `https://github.com/`; `available` iff tag > `kWsmVersion`. Install: winget path (`winget upgrade --id mxhm11cr.WSM`) if winget-managed, else download to `%TEMP%\WSM-Update\` (2 GB cap, SHA-256 only if GitHub publishes a digest), detached `cmd /c "<setup>" /VERYSILENT /SUPPRESSMSGBOXES /NORESTART /UPGRADE=1 & start WsmManager.exe` with `CREATE_BREAKAWAY_FROM_JOB`. Automatic mode installs when macOS is stopped. `POST /api/update/install` shuts macOS down before checking availability (TD-38).

### 4.9 USB passthrough (N3 3.10)

`/api/usb/devices` loads QEMU's `libusb-1.0.dll`, lists Apple (0x05ac) and Bluetooth-class devices; attach = QMP `device_add driver=usb-host bus=xhci.0 ...` on `qmp.sock`; detach = `device_del`. Needs WinUSB/UsbDk driver on host (`wsmd.cpp:1051-1109`).

---

## 5. IPC and protocols

### 5.1 Channel table

| # | Channel | Endpoint | Transport | Direction | Format | Auth | Status |
|---|---|---|---|---|---|---|---|
| 1 | wsmd HTTP API + static UI | `127.0.0.1:17421` | TCP, HTTP/1.1, `Connection: close` | WsmManager page, wsmlaunch, WsmManager native code -> wsmd | JSON or raw text bodies (bundle id, path, `"x,y"`, `"<cpus> <mib>"`) | None; `ACAO: *`; no Origin/Host check; `SO_EXCLUSIVEADDRUSE` | Live |
| 2 | WebDAV share | `127.0.0.1:17422` (guest sees `10.0.2.2:17422`) | TCP HTTP/WebDAV class 1+2 | macOS -> wsmd | WebDAV XML + file streams | 128-bit token in URL path | Live (can be switched off by `share-off`) |
| 3 | QMP control | `<vm_dir>\qmp.sock` | AF_UNIX, one-shot connect per command | wsmd/CLI -> QEMU | JSON lines | None (file ACL) | Live |
| 4 | QMP input | `<vm_dir>\wsm-in.sock` | AF_UNIX persistent `QmpSession`, reconnect once then fallback to `qmp.sock` | streamer -> QEMU | JSON `input-send-event` | None | Live |
| 5 | QMP capture | `<vm_dir>\wsm-cap.sock` | AF_UNIX persistent | streamer -> QEMU | JSON `screendump` (PPM file on `%TEMP%`) | None | Live |
| 6 | VNC | `127.0.0.1:5915` (`-vnc 127.0.0.1:15`) | TCP RFB 3.8, Raw + DesktopSize | QEMU -> streamer | BGRX framebuffer | None (security type None) | Live |
| 7 | SSH exec/scp | `wsm@127.0.0.1:<ssh_port>` (default 2222, from `vm.toml`) | `ssh.exe`/`scp.exe` child processes; hostfwd to guest :22 | wsmd/WsmManager -> guest | shell commands; scripts as base64 or stdin `/bin/sh -s` | ed25519 key `runtime\config\guest\id_ed25519`; `StrictHostKeyChecking=no`, `UserKnownHostsFile=NUL` | Live |
| 8 | JXA watcher | stdout of one persistent SSH session | line protocol (5.5) | guest -> host | text | SSH session | Live |
| 9 | Persistent shell | `exec /bin/zsh -s` over SSH | `cmd 2>&1; echo "__WSM_RC__ $?"` | host -> guest | text, global `sh_mu_` | SSH | Live |
| 10 | reims-ctl CLI | `<root>\cache\cargo\bin\reims-ctl.exe <verb>` | process spawn, stdout pipe, stdin NUL | wsmd -> reims-ctl | argv; progress by `NN%`/substring scraping | none | Live |
| 11 | WebView2 web messages | page <-> `WsmManager.exe` | `postMessage` | both | strings/JSON (5.6) | Source must be `http://127.0.0.1:17421/[#...]` (drop branch unchecked) | Live |
| 12 | Win32 messages | `WsmNativeManagerWindow`; `WM_APP+42`; tray `WM_APP+1` (`WSM.Runtime.Tray`); `WsmSessionWatcher` | window messages | in-user-session | ints/pointers | same user | Live |
| 13 | Recovery return channel | Terminal background colour | QMP `screendump` | guest -> host | pixels | n/a | Live (setup only) |
| 14 | Payload USB stick | QEMU `vvfat` dir `cache\tmp\wsm-payload\` as `usb-storage` `WSMPAYLOAD` | virtual FAT | host -> Recovery | files (incl. plaintext password) | none | Live (setup only) |
| 15 | Marker files | `runtime\config\*` (section 7) | file existence/content | many | flags/one-liners | FS ACL | Live |
| 16 | Registry | HKCU `Run\WSM`; `Classes\.dmg/.pkg/.app`, `WSM.MacDiskImage` etc. | REG_SZ | wsmd -> shell | strings | HKCU | Live |
| 17 | Legacy QMP TCP | `127.0.0.1:4444` | TCP | VmManager -> QEMU | JSON | none | Dead |
| 18 | WSM1 guest-agent protocol | guest listens `0.0.0.0:4445`; host `GuestBridge` connects `127.0.0.1:4445` via hostfwd | TCP, 16-byte header + payload | both | binary (`protocol.hpp`) | None | **Dead** (`start()` never called; no hostfwd in the live QEMU line) |
| 19 | SMB share `//guest@10.0.2.2/qemu` | `install-in-guest.sh:44-45` | SMB | guest -> host | n/a | n/a | Dead **(inferred)**: no `smb=` in any command line |

### 5.2 wsmd HTTP API (`wsmd.cpp`, line = branch start; N1 4.1)

Server: single thread, `select` 250 ms, `listen(16)`, 256 KB request cap, 2 s `SO_RCVTIMEO` per `recv` (`:66-74`), one request per connection, `apps_mu` then `api_mutex` held for the whole request (`:1035,1039`). Every response carries `Access-Control-Allow-Origin: *` (`:176`). Static: `/`, `/setup`, `/ui/*` from `ui_dir` (`<root>\src\wsm-manager` else `<root>\ui`; `..` and `\` rejected).

| Group | Routes |
|---|---|
| Setup/provision | `GET /api/setup/plan` 1111; `POST /api/setup/storage` 1129 (modal dialog in-request); `GET /api/setup/progress` 1142; `POST /api/setup/begin` 1144; `POST /api/setup/repair` 1150 (`"<vm> <port>"`); `GET /api/setup/frame` 1431 (BMP); `POST /api/setup/click` 1442, `/key` 1453; `GET /api/setup/telemetry` 1458 |
| Legacy provision | `GET /api/provision/status` 1413; `POST /api/provision/start` 1415 (410), `/delete` 1419, `/stop` 1475, `/deploy-agent` 1478; `POST /api/template/save` 1470 |
| Runtime | `GET /api/health` 1199 (constant, `"version":"0.1.0"`); `GET /api/vm/status` 1231; `GET /api/vm/log` 1258 (always empty); `POST /api/vm/start` 1260, `/sleep` 1270, `/stop` 1274, `/compact` 1377; `GET /api/vm/cmdline` 1381 (legacy); `GET /api/system` 1228; `GET /api/system/storage` 1213 |
| Settings | `/api/settings/auto-start` 1280/1282, `/ui-scale` 1295/1299, `/idle-shutdown` 1311/1317, `/resources` 1324/1338 (`reims-ctl set --cpus/--memory`); `GET|POST /api/share` 1201/1204 |
| Apps | `GET /api/apps` 1505; `GET /api/apps/icon?id=` 1183; `POST /api/apps/import` 1507, `/launch` 1520, `/remove` 1559, `/install` 1583, `/add-builtin` 1589; `GET /api/apps/install/status` 1597; `POST /api/fs/open` 1484; `POST /api/dialog/pick-app` 1498 |
| Update | `GET /api/update/status` 1357; `POST /api/update/check` 1359, `/auto` 1362, `/install` 1366 |
| USB | `GET|POST /api/usb/devices|attach|detach` 1051 |
| Diagnostics/dev | `POST /api/diagnostics/export` 1190; `GET /api/stream/status|latency|windows`; `POST /api/stream/key|dump` 1599-1620; `GET /api/windows` 1621 (titles unescaped, TD-20); `POST /api/compositor/test-window|close-test` 1390-1412 |

`GET /api/vm/status` (`:1231-1257`): `state`, `pid`, `working_set_mb`, `qmp_reachable`, `guest_connected`, `open_windows`, vcpus/ram parsed from `vm.toml` (defaults 4/4096 here vs 4/5120 in RuntimeHost), GPU/audio names, plus dead fields `legacy_state`, `qemu_log_tail`.

### 5.3 QMP

- Sockets: `qmp.sock` (owned by reims-ctl), `wsm-in.sock`, `wsm-cap.sock` (added by WSM via `--extra-args`, `runtime_host.cpp:230-235`). QEMU serves one client per socket (`wsm_qmp_inheritance_tests` guards that SSH children do not inherit the handle).
- Handshake: greeting, `qmp_capabilities`, command; success = a `"return"` line (`qmp_unix.cpp:20-113`). `sun_path` limit 108 bytes (TD-21).
- Commands used: `query-status`, `stop`, `cont`, `quit`, `query-block`, `screendump {device:"gfx",format:"ppm"}`, `input-send-event` (`abs` 0..32767, `btn` incl. `wheel-up/down`, `key` qcode), `send-key`, `system_reset`, `device_add usb-host`/`device_del`; legacy `system_powerdown`, `human-monitor-command savevm/loadvm` (snapshots impossible: reims-graphics-pci migration blocker, `runtime_host.hpp:8-9`).
- Typing: `type_ascii_text` hold 12 ms / gap 12 ms (~40 chars/s).

### 5.4 SSH

- Command base (`window_streamer.cpp:251-255`, `runtime_password.cpp:39-41`): `-i <key> -p <port> -o IdentitiesOnly=yes -o BatchMode=yes -o StrictHostKeyChecking=no -o UserKnownHostsFile=NUL -o ConnectTimeout=8..10 -o ServerAliveInterval=10`.
- Key: `runtime\config\guest\id_ed25519`; ACL tightened to current account or copied to `%LOCALAPPDATA%\WSM\ssh\<fnv1a64(root)>\` (`ssh_private_key.hpp:63-139`).
- `guest_exec` (`window_streamer.cpp:257-300`): one `ssh.exe` per call, **stdin closed, stdout+stderr merged**, exit code = ssh exit code, timeout kills ssh, per-line callback. `quick()` (`:338-377`): persistent zsh, marker `__WSM_RC__`, spoofable, serialises on `sh_mu_`.
- Secret hygiene pattern worth copying: `runtime_password.cpp:29-59` feeds scripts on stdin to `/bin/sh -s` (not on the command line).

### 5.5 JXA watcher line protocol (`window_streamer.cpp:76-143`, parser `:730-790`)

| Line | Meaning |
|---|---|
| `S <w> <h>` | guest screen size in points |
| `A 0|1` | Setup Assistant active |
| `W <entry>;<entry>...` | window list back-to-front; entry = `wid|pid|layer|x|y|w|h|owner|bundle`; owner `|` and `;` replaced; emitted on change or every 80th tick |
| `K` | keepalive (no change) |
| `C <base64>` | clipboard (UTF-8 plain text, < 1,000,000 bytes) |
| `\x01` (host-side sentinel) | disconnect: drop all windows |

Cadence 50 ms. Watchdog `window_watcher_timed_out` + `ServerAliveInterval` restart the session. Only guest-to-host push channel in the live design; the natural extension point for new event types.

### 5.6 WebView2 messages (`wsm_manager_launcher.cpp:240-331`)

Page to host: `runtime-password:capabilities|get|set:<pw>` (trusted source only) and `postMessageWithAdditionalObjects("install", files)` (no source check, TD-34). Host to page: `{"type":"runtimePassword","action":..,"ok":..,"password"|"message":..}` and `{"installPath":"C:\\..."}`. Password work runs on detached threads, result via `PostMessage(WM_APP+42)`. The setup wizard does not use postMessage; it uses HTTP `fetch`.

### 5.7 WebDAV (`webdav_server.cpp`)

Methods: OPTIONS, PROPFIND (Depth 0/1, quota), GET/HEAD (Range), PUT (chunked or Content-Length, truncates before body), DELETE, MKCOL, MOVE, COPY, PROPPATCH (no-op), LOCK (fake token), UNLOCK. AppleDouble/`.DS_Store`/Spotlight files are kept in an in-memory map (<= 20000 entries x 1 MiB) and never reach Windows. Windows system names hidden. `map_path` rejects `.`/`..`, control chars, `\ : * ? " < > |`; first segment must be a single letter. Thread per connection (max 32, detached).

### 5.8 Legacy wire protocol (`src/wsm-proto/include/wsm/protocol.hpp`, unused at runtime; N3 4.2)

16-byte packed little-endian header: `magic 0x57534D31` (bytes `31 4D 53 57`), `version u16 = 1` (strict equality), `channel u16` (Control 1, Window 2, Clipboard 3, Audio 4, GpuControl 5, FileSync 6), `type u16`, `flags u16 = 0`, `seq u32` (never checked), `payload_size u32` (host max 64 MiB; agent max 65536). Payload structs: `WindowRect` 16 B, `WindowDescriptor` 48 + title, `WindowFrameHeader` 56 + pixels (`pixel_format` 2 = SharedNtHandle and `iosurface_id` unimplemented), `InputKeyEvent` 24, `InputMouseMoveEvent` 20, `InputMouseButtonEvent` 24, `InputScrollEvent` 28, `WindowActionEvent` 28, `AudioPcmHeader` 20 + PCM. Message ranges: Control 0x0001-0x0017, Window 0x0100-0x0105 (guest to host) and 0x0120-0x0125 (host to guest), Clipboard 0x0200-0x0202, Audio 0x0300-0x0303, Error 0xFFFF. Agent implements only WindowUpdated/Frame/ClipboardData out and InputKey/MouseButton/LaunchApp in. No hello/auth/ping, no `static_assert` on sizes, the agent hand-copies the structs (`wsm_guest_agent.m:23-81`). The streamer still uses these structs as in-process event types (`compositor.hpp:27-47`), so the header cannot simply be deleted. Style bit 6 (menu) is used by the streamer but undocumented.

---

## 6. Threading model

### 6.1 `wsmd.exe` (N1 5, N3 5)

| # | Thread | Created | Role | Sync/shared |
|---|---|---|---|---|
| 1 | main/HTTP loop | `main` (`wsmd.cpp:969-1642`) | tray dispatch, `select`, parse, handle, reply inline | `apps_mu` (whole request), `api_mutex` (redundant) |
| 2 | Compositor pump (UI) | `compositor.cpp:866` | creates all HWNDs, WindowProc, input callbacks | recursive mutex; D3D context multithread-protected |
| 3 | Clipboard monitor | `services.cpp:86` | hidden listener window | atomics |
| 4-10 | WindowStreamer x7 | `window_streamer.cpp:591-601` | `watch` (SSH+JXA), `capture` (ABOVE_NORMAL), `dump` (ABOVE_NORMAL), `vnc`, `input` (ABOVE_NORMAL), `menubar` (40 ms), `setup_assistant_loop` | `mu_`, `frame_mu_`, `fb_mu_`, `cap_mu_`, `in_mu_`, `dump_mu_`, `sh_mu_`, `held_mu_`, `share_mu_`, `recent_mu_`, `clip_mu_`, `vnc_write_mu_` |
| 11 | Updater tick (detached) | `wsmd.cpp:583-591` | 3 min delay, then 10 min tick; may block in a 2 GB download | `Updater::mu_` |
| 12 | Updater worker | `updater.cpp:257` | `check_now` | `busy_`, `mu_` |
| 13 | Idle/keep-warm (detached) | `wsmd.cpp:726` | 5 s policy tick | atomics, `provision.mutex`, `RuntimeHost::mu_`, `sh_mu_` |
| 14 | App-sync (detached) | `:823` | 20 s SSH app scan | `apps_mu` |
| 15 | WinEvent hook + loop (detached) | `:889` | park QEMU window | none |
| 16 | Poll-hide (detached) | `:908` | 400 ms Toolhelp snapshot + `EnumWindows`, forever | none |
| 17 | Session watcher (detached) | `:912` | `WM_QUERYENDSESSION/ENDSESSION`, blocks up to ~55 s | global `g_end_hook` raw pointer |
| 18 | Tray | `tray_icon.hpp:15` | message loop; latest action in `atomic<int> tray_request` | atomic |
| 19 | `ProvisionState` pump (detached, per command) | `:390` | legacy PowerShell jobs | `ProvisionState::mutex` |
| 20 | STA dialog threads | `:104,138` | file/folder dialogs, **joined on HTTP thread** | none |
| 21 | Ad-hoc handler threads | `:1492,1541,1570` | reveal drives, launch retry (<= 180 s), `pkill; sudo rm -rf` | capture `&streamer` |
| 22 | Installer worker | `app_installer.cpp:167,184` | one job | `mu_`, `registry_mu_` (= `apps_mu`) |
| 23 | Provisioner worker | `provisioner.cpp:1364,1416` | setup/repair; dtor detaches | `mu_`, `running_` atomic, `setup-running` file |
| 24 | WebDAV acceptor + <= 32 detached client threads | `webdav_server.cpp:313,329` | | `clients_` atomic, `litter_mu` |
| 25 | Detached helpers in streamer | paste, mount, kill, drop-open, prewarm, cleanup, `set_window_identity` | fire-and-forget, capture `this` | none |

Other processes: `WsmManager` UI thread (STA COM) plus detached password threads (`g_password_busy` atomic, `PostMessage` back); `wsmlaunch` single-threaded; `wsm.exe` in-process.

### 6.2 Locking and blocking hazards

- Only one visible lock nesting: `apps_mu` then `api_mutex` on the HTTP thread. `RuntimeHost::mu_` is held across the blocking `reims-ctl start` (`runtime_host.cpp:150-165`), so pause/resume/shutdown wait for a start. `status()` takes no lock and does a QMP round trip (1.5 s) per call.
- A past deadlock is documented in code: asking the compositor for window rects while holding `mu_` (`window_streamer.cpp:1887-1892`). Any new code that calls into the compositor from the streamer must not hold `mu_`.
- **HTTP thread blocking calls freeze every other request, tray actions, and shortcut launches:** `ensure_running` (`WaitForSingleObject(INFINITE)`, `runtime_host.cpp:63`), `shutdown`, `launch_app`/`quick` (up to 30/300 s), modal dialogs, `updater.install` download, `export_diagnostics`, `Sleep(120)` in test-window, `AppInstaller` join. A hung reims-ctl hangs wsmd forever (TD-04).
- `quick()` holds `sh_mu_` for its whole timeout; clipboard paste, mount, kill, drop-open queue behind it.
- Unsynchronised cross-thread state: `watch_proc_` (void* HANDLE), `vnc_sock_`, `trim_report_`, `g_end_hook` (TD-47). `in_q_` unbounded (TD-53).
- Detached threads capture `[&]` references to `main` locals; safe only because exit is `ExitProcess` (Quit) or process death. The `return 1` after bind failure and the fall-through at end of `main` destroy them while threads run (TD-11, TD-15).
- `SetEnvironmentVariableA("XDG_*")` is process-global and set from several threads (`provisioner.cpp:204-205`, `runtime_host.cpp:41-42`, `wsmd.cpp:367-368`); identical values, so benign today.
- `Provisioner::set()` writes the log file while holding `mu_` (`:96-100`), so a slow disk stalls `/api/setup/progress`.
- Provisioner has no cancel and `reims()` waits `INFINITE` (TD-18).

---

## 7. Persistent state

Root = `resolve_wsm_root()` (normally `%LOCALAPPDATA%\Programs\WSM`). Paths below `<root>` unless stated.

| Path | Writer | Content / notes |
|---|---|---|
| `%LOCALAPPDATA%\WSM\root.txt` | `save_wsm_root` | chosen root (one line) |
| `%LOCALAPPDATA%\WSM\ssh\<fnv1a>\id_ed25519` | `ssh_private_key.hpp:78-88` | ACL-restricted key copy when root drive cannot hold ACLs |
| `runtime\config\guest\id_ed25519(.pub)` | Provisioner | **SSH key**, ACL hardened |
| `runtime\config\guest\password`, `password.pending` | Provisioner, `runtime_password.cpp` | **macOS account password, plaintext**; two-phase change via `MoveFileEx(REPLACE_EXISTING|WRITE_THROUGH)`; no explicit ACL |
| `runtime\config\runtime-ready.json` | `step_finish` | `{"runtime":"full","vm":"wsm-default"}`; selects `/` vs `/setup` |
| `runtime\config\{auto-start, auto-update, idle-shutdown, no-autopause, share-off, setup-running, compact-pending, compact-last, setup-cleaned, update-checked, ui-scale, share-token, hidden-apps.txt, recent-apps.txt, storage-path.txt, installer-path.txt, license-acceptance.json}` | wsmd, Updater, Provisioner | presence flags, `on/off`, ints, 32-hex token, unix seconds, one id per line |
| `runtime\config\apps.json` | `AppRegistry` | hand-formatted JSON, line-parser reload; `icon_path` not persisted |
| `runtime\config\reims-ctl\` | reims-ctl via `REIMS_CTL_CONFIG_DIR` | per-install registry (isolated unless legacy install) |
| `runtime\reims-ctl\vms\wsm-default\` | reims-ctl + RuntimeHost | `vm.toml`, `disk.qcow2` (128 GiB virtual), `opencore.qcow2`, `OVMF_VARS.fd`, `qemu.pid`, `qemu.log`, `qmp.sock`, `wsm-in.sock`, `wsm-cap.sock`, `wsm-profile` (`1`/`2-trial`/`2`/`2-ahci`), `wsm-installing`, `wsm-welcome-restart`, transient `disk.compact.qcow2`/`disk.old.qcow2` |
| `runtime\reims-ctl\installers\macOS-*-offline-installer.img` (+ `.part`, `.lock`) | reims-util | 13-20 GB; deleted after setup |
| `runtime\reims-ctl\{vms,installers}`, `cache\tmp` | storage selection | NTFS junctions to `<chosen>\WSM-Runtime\...` when relocated |
| `runtime\apps\icons\`, `runtime\templates\macos-base.qcow2`, `runtime\shared` | wsmd | icons, legacy template, default share mapping |
| `cache\tmp\wsm-payload\` | Provisioner | transient clear-text payload (left behind if process dies mid-setup) |
| `cache\tmp\prov_screen.ppm`, `wsm_setup_frame.ppm`, `frame-*.bmp` | setup/QMP | screendumps |
| `cache\webview2\` | WsmManager | WebView2 profile |
| `logs\runtime.log`, `provision.log`, `*-qemu.log`, `*-serial.log`, `installer-error-screen.ppm`, `last-*-screen.ppm` | various | unbounded append; `runtime.log` silently skipped if `logs\` missing (`runtime_host.cpp:66`) |
| `%TEMP%\WSM-Update\WSM-Setup-<ver>.exe` | Updater | not deleted |
| `%TEMP%\wsm_stream_frame.ppm` | streamer | per-frame screendump |
| `%USERPROFILE%\Desktop\WSM-diagnostics-<ts>.txt` (+ `.bmp`) | `/api/diagnostics/export` | username redacted by substring replace |
| Start Menu `Programs\<App>.lnk`, Desktop `<App>.lnk` | shell_integration | target `wsmlaunch.exe "<bundle-id>"`; collision suffixes ` (macOS)`, ` (macOS N)` |
| `HKCU\Software\Microsoft\Windows\CurrentVersion\Run\WSM` | wsmd | `"<bin>\wsmlaunch.exe" --background` iff `auto-start` |
| `HKCU\Software\Classes\.dmg|.pkg|.app` + ProgIDs `WSM.MacDiskImage|MacPackage|MacAppBundle` | wsmd (every start) | `wsmlaunch.exe --install "%1"` |
| Inno uninstall key, AppId `{FC777B63-3C0A-4B29-9E05-817D50AA8BA9}` | installer | `packaging/wsm-setup.iss:6` |
| Guest: user `wsm` uid 501, `/etc/sudoers.d/wsm`, `/etc/kcpassword`, `~wsm/.ssh/authorized_keys`, `/Library/WSM/{first-login-watchdog.sh,trim-version}`, `~/Library/Caches/WSM/`, `~/Windows`, launchd override DBs, `.wsm-setup-done` | offline script, trim, installer | |

Credentials inventory: SSH private key (ACL), runtime password (plaintext, no ACL), share token (plaintext file; also in the guest mount command line), `kcpassword` (reversible XOR by design), payload dir password (transient), `license-acceptance.json` (accepted_via text hard-coded to "setup wizard", `provisioner.cpp:1411-1413`).

---

## 8. Tests and CI

CI: `.github/workflows/ci.yml`, one job, `windows-2022`, 20 min, `contents: read`. Steps: checkout (pinned SHA), fetch WebView2 nupkg (no hash), CMake VS2022 x64, build Release, `ctest -R "^(wsm_app_sync_tests|wsm_child_process_tests|wsm_qmp_input_tests|wsm_qmp_inheritance_tests|wsm_runtime_storage_tests)$"`, licence-file check. No lint, static analysis, sanitizers, packaging build, or release workflow. States it does not boot macOS (`ci.yml:46-48`).

| Test exe | In CI | Covers | Needs |
|---|---|---|---|
| `wsm_app_sync_tests` | yes | Setup-Assistant classification over 21 fixtures at many resolutions, false-positive guard, restart predicates, `setup_memory_mib`, `qemu_extra_arg`, `legacy_install_needs_resume`, CRC vectors, `unexpected_setup_stop`, ssh key path logic, password change with fake runner, `pick_free_ssh_port`, guest probes, input batching/cadence, `gui_open_command` quoting, `compare_versions`, idle predicates | none |
| `wsm_qmp_input_tests` | yes | QMP input building against fake AF_UNIX server | none |
| `wsm_qmp_inheritance_tests` | yes | non-inheritable sockets | none |
| `wsm_child_process_tests` | yes | job object ownership, relaunch blocked after stop | none |
| `wsm_runtime_storage_tests` | yes | junction creation, refusal rules | writes to cwd; cross-volume if D:/E: free |
| `wsm_core_tests` | **no** | proto header, **real WHPX + Vulkan assert**, SharedFolderManager, Mach-O arch, keycode map, compositor present, icns | hardware; hard-coded `F:\WSM\cache\tmp\...` (`wsm_core_tests.cpp:72-73,179`) |
| `wsm_fullscreen_tests` | **no** | viewport/fullscreen/menu placement | interactive desktop + GPU |
| `wsm_recovery_script_tests`, `wsm-stage-installer-tests.sh` | **no** | typed-transfer script in real Bash; stage script with mocked tools | MSYS bash at `toolchains/msys64` (`tests/CMakeLists.txt:31-43`) |

Plain `main()` programs with ad-hoc `CHECK` macros; no framework.
Not covered anywhere: wsmd routing and parsing (`url_decode`, `read_full_http_request`), `RuntimeHost` state machine, `Updater` beyond `compare_versions`, `Provisioner` orchestration (1400 lines), `VmManager`, shell links, tray, session-end, `host_probe`, WebDAV, `drive_kind`, `make_payload`, `wsm-offline-setup.sh`, `wsm-trim.sh`, `wsm-shrink.sh`, `wsm-install.sh`, `setup.js`/`app.js`, packaging scripts, and every real-VM path.

---

## 9. Technical debt register

Severity: high / med / low. Sorted by severity. Notes referenced as N1/N2/N3 for detail.

| ID | Area | Sev | Issue | Location | Suggested fix |
|---|---|---|---|---|---|
| TD-01 | Security / HTTP API | high | No auth, no Origin/Host check, `ACAO: *` on every response. Any web page (CSRF with text/plain POST, DNS rebinding) can start/stop VM, forge `license_accepted`, inject keys/clicks (`/api/setup/click|key`, `/api/stream/key`), install arbitrary Windows paths into macOS, toggle USB, change update settings, and read responses (`/api/apps`, `/api/system`, `/api/vm/cmdline`). Guest may reach it via 10.0.2.2 **(inferred)**. Appears in N1, N2, N3. | `wsmd.cpp:171-183,939-962,1041-1651` | Per-install bearer token in `runtime\config` injected into WebView2 and CLI; reject unexpected `Host`; drop `ACAO: *`; require `application/json` for POST. Mandatory before any exec endpoint. |
| TD-02 | HTTP API / robustness | high | `url_decode` uses `std::stoi` unguarded; `GET /api/apps/icon?id=%zz` throws out of `main`, terminating daemon (and streamer, QEMU supervision). No exception handler in the request loop. | `wsmd.cpp:185-193` | Validate hex digits; wrap per-request handling in try/catch returning 400/500; add unit test. |
| TD-03 | Security / injection | high | `/api/provision/deploy-agent` splices request body into `powershell -ExecutionPolicy Bypass -File ... -GuestUser "<body>"`; script passes it to `ssh "${GuestUser}@127.0.0.1"` (option injection). Legacy; hard-codes `F:\WSM`. | `wsmd.cpp:1478-1483`; `scripts/provision-guest.ps1:15-23` | Delete the route, `/api/provision/*`, `/api/template/save`, and the script. |
| TD-04 | Concurrency / HTTP | high | Single-threaded blocking server: `ensure_running` (reims-ctl start, `WaitForSingleObject(INFINITE)`, no timeout), `launch_app` (30-300 s), modal dialogs, 2 GB update download, diagnostics export stall `/api/health`, tray, shortcut launches. Hung reims-ctl hangs wsmd. Slow-loris holds the loop (2 s per `recv`, 256 KB cap). | `wsmd.cpp:969-1642,1538`; `runtime_host.cpp:63`; `wsmd.cpp:126,161,66-74` | Worker pool or per-connection threads with per-route timeouts; run lifecycle ops as async jobs with status polling; add timeout and kill to `reims()`; dialogs on UI-owned thread without blocking the router. |
| TD-05 | Updater / fork | high | Feed and winget id hard-wired to `mxhm11cr/WSM`; a fork auto-installs upstream releases (automatic mode installs silently when macOS stopped). SHA-256 checked only if GitHub publishes a digest; no Authenticode check; installer left in user-writable `%TEMP%`. | `updater.cpp:21-22,310-313,340-343`; `updater.hpp:4,6`; `make-manifests.ps1:16-18` | Retarget constants (or disable updater) before first build; require digest or signature; download to a private dir; delete after run. |
| TD-06 | Security / WebDAV | high | Share exposes RW access to every FIXED and REMOVABLE drive including `C:\` (delete/move/create), gated only by a URL token. `SharedFolderManager` "never share C:\" policy is not consulted. | `webdav_server.cpp` `drives()`; `services.cpp:285`; `wsmd.cpp:571,936` | Per-folder allowlist via `SharedFolderManager`; read-only default; opt-in per drive. |
| TD-07 | Supply chain / architecture | high | Core logic (QEMU args, VM create, macOS download, OpenCore) lives in prebuilt `reims-ctl` copied from the dev's `cache\cargo\bin`; not reproducible from repo; CLI surface (`create/start/stop/set/eject/delete`, `--macos`, `--offline`, `--installer`, `--extra-args`, `--disk-controller`, `--env`) is an unversioned API contract. `--extra-args` overwrites the whole string. | `provisioner.cpp:464,179`; `runtime_host.cpp:37,230-235`; `build-release.ps1:54`; `build-reims-vgpu.ps1:15` | Pin reims-ctl version and hash, check `--version` at startup, document the verb contract; centralise argv building behind one interface; build from pinned source in CI. |
| TD-08 | Supply chain | high | No checksum/pin visible for macOS image, OpenCore, EDK2, or reims binaries (delegated, unseen). Build fetches rustup and WebView2 nupkg without hash. | `provisioner.cpp:464`; `build-reims-vgpu.ps1:33`; `ci.yml:29-34` | Record and verify hashes in `licenses\`/manifest; pin CI downloads. |
| TD-09 | Setup / fragility | high | Every Recovery command's success is read from the Terminal background colour; Terminal identified by (38,44,56); menu fallback uses fixed 872x492 fractions; 21 pixel templates keyed to Tahoe builds/themes. UI change or non-English UI makes setup stall into 20 min / 4 h timeouts. | `provisioner.cpp:317-329,402-412,426-428`; `setup_assistant.cpp:27-58` | Prefer the offline-script path (no templates); add a serial/virtio return channel from Recovery if reims-ctl allows; surface a "stuck" diagnostic early. |
| TD-10 | Security / credentials | med | macOS password plaintext in `runtime\config\guest\password` (no explicit ACL, unlike the key), returned to the web page via `runtime-password:get`, base64-wrapped into SSH scripts, in the payload dir/USB stick during setup (survives hard crash); guest `wsm` has `NOPASSWD: ALL`; kcpassword reversible. | `provisioner.cpp:842-856,1117`; `runtime_password.cpp:66,150-175`; `wsm-offline-setup.sh:35,55` | DPAPI-protect or ACL the file; remove `get` or gate it; scrub payload dir on startup; stdin-only script delivery everywhere. |
| TD-11 | Lifecycle | med | No single-instance guard. A second wsmd registers associations, may call `ensure_running`, starts threads, then fails to bind 17421 and `return 1`, destroying locals under detached threads. WsmManager and wsmlaunch both `ensure_service` (race). WsmManager has no mutex either. | `wsmd.cpp:939-960`; `wsm_app_launcher.cpp:39-54`; `wsm_manager_launcher.cpp:113-128` | Named mutex first thing in `main`; bind before starting threads; mutex in WsmManager. |
| TD-12 | Security / SSH | med | `StrictHostKeyChecking=no`, `UserKnownHostsFile=NUL` on every call. A local process owning the forwarded port could receive scripts and passwords (only `pick_free_ssh_port` bind check guards it). | `window_streamer.cpp:253`; `runtime_password.cpp:35-41`; `provisioner.cpp:990,1000,1010,1026,1163` | Pin guest host key at first boot into a per-install known_hosts and use `StrictHostKeyChecking=yes`. |
| TD-13 | Security / VNC | med | VNC on `127.0.0.1:5915` with security type None; any local process/user can view and drive the macOS screen. | `runtime_host.cpp:232`; `window_streamer.cpp:1125-1245` | Use `-vnc unix:` socket or password/`vnc=...,password` via QMP `set_password`; or drop VNC for a shared-memory path later. |
| TD-14 | Shutdown / threads | med | Console control handler returns TRUE for all events and unblocks `main`, whose teardown destroys objects referenced by detached threads and `Provisioner`'s detached worker (UAF). Only tray Quit (`ExitProcess`) is clean. `~Provisioner` detaches a worker capturing `this`. | `wsmd.cpp:166-169,1644-1650`; `provisioner.cpp:86` | Cooperative stop flags and joinable threads; or always `ExitProcess` after graceful shutdown. |
| TD-15 | Setup / robustness | med | Heavy sleep/timing heuristics (33 `Sleep`s): Cmd+R taps for 25 s ("misses about half the time"), 15 s settle, 600 s boot, 7200 s copy, 4 h install, 20 min sign-in, 300 s offline script. Slow hosts or HDDs hit caps. | `provisioner.cpp:505,897-959,1098,646,1189` | Event-driven waits where possible; make caps scale with drive kind; telemetry for slow steps. |
| TD-16 | Architecture / single-VM | med | Hard-coded single instance: VM `wsm-default` (~10 places), user `wsm`/uid 501, port 17421, VNC `:15`, global `runtime-ready.json`, `setup-running`, one `guest\` key/password dir, default ssh port 2222, `--macos tahoe`. VM-dir string hand-built in >= 8 places. | `provisioner.hpp:108`; `provisioner.cpp:464,1396`; `wsmd.cpp:231,443,1056,1091,1216,1425,1461`; `runtime_host.cpp:36` | Introduce a `VmId`/`VmPaths` value type (root, name, dir, sockets, marker files); parameterise before adding multi-VM or multi-version. |
| TD-17 | Setup / UX | med | Provisioner cannot be cancelled; `reims()` waits `INFINITE`; Failed state is terminal; Quit uses `stop_child_processes` + `ExitProcess`. | `provisioner.cpp:235`; `wsmd.cpp:987-1017` | Cancel token + timeouts around `reims()`; map to CLI Ctrl+C. |
| TD-18 | Setup / destructive | med | `diskutil eraseDisk` on "the last internal physical disk lacking OPENCORE/Installer/RECOVERY" chosen by text heuristics inside Recovery. Scoped to the VM, unrecoverable without wipe if wrong. | `provisioner.cpp:570-584` | Select by explicit size/identifier from `diskutil list -plist`; log chosen disk before erase. |
| TD-19 | HTTP / JSON | med | `/api/windows` emits window titles unescaped (invalid JSON/injection); `/api/setup/begin` parses JSON by `find`; hand-rolled JSON in updater, app registry (`icon_path` dropped, partial unescape), `esc()` drops control chars. | `wsmd.cpp:1623-1631,1146`; `updater.cpp:103-115`; `app_registry.cpp:~175-215`; `provisioner.cpp:34-42` | Adopt one small JSON library (nlohmann/simdjson) for parse and emit. |
| TD-20 | Portability | med | AF_UNIX `sun_path` is 108 bytes; deep storage roots make `wsm-cap.sock` bind/connect fail silently, QMP appears unreachable. | `qmp_unix.cpp:47,443` | Check length at setup/storage selection; use a short socket dir (e.g. `%LOCALAPPDATA%\WSM\s`). |
| TD-21 | Updater / injection | med | JSON scraped by substring; network-supplied tag concatenated into a `cmd /c` line and a filename. | `updater.cpp:285-290,336,351` | Validate tag with `^v?\d+\.\d+\.\d+$`; use argv-based `CreateProcess` rather than `cmd /c`. |
| TD-22 | WebDAV | med | Token in `mount_webdav` command line (visible in guest `ps`) and plaintext file, no rotation. PUT truncates before reading body (partial files on disconnect); MOVE across volumes fails; locks fake; reparse points followed; reserved device names not filtered; 20000 x 1 MiB litter in RAM; detached threads outlive `stop()`. | `window_streamer.cpp:540-541`; `wsmd.cpp:662-675`; `webdav_server.cpp` PUT/MOVE | Temp+rename for PUT; reject reparse points; token via keychain-style file read by mount helper; bound litter. |
| TD-23 | Streaming / UX | med | Pixel heuristics tuned to one macOS appearance: menu-bar scan, traffic-light colours, title-bar "smooth pixels", 90x44 close region, default button centres (49,26)/(72,26), corner radius 24, shadow margins 28/44. Dark mode, accents, new macOS releases or odd scaling break them. | `window_streamer.cpp:1329-1362,1467-1482,1724-1788,1610` | Move geometry into a per-macOS-version profile; test with fixtures like the Setup-Assistant tests. |
| TD-24 | Streaming / UX | med | Window management by synthetic guest mouse drags/clicks (fit-offscreen, focus raise, resize) shares the single guest pointer with user input; gated only by `last_input_ms_ < 1500`. | `window_streamer.cpp:1829-1872,1067-1105,1942-1987` | Use accessibility/AppleScript window APIs through the JXA channel for move/raise/resize. |
| TD-25 | Streaming / data loss | med | Last-window-closed app gets `kill -TERM` after 2.5 s when the user closed within 10 s; apps that do not handle SIGTERM may lose state. | `window_streamer.cpp:935-973` | Use `osascript quit` first, then TERM after a longer grace. |
| TD-26 | Input | med | No IME/`WM_CHAR`, no horizontal wheel, no smooth scroll, partial VK map (no F13+, media), US-positional punctuation, AltGr correct only for matching layouts, 3 buttons. Non-US/CJK typing broken. | `compositor.cpp`; `window_streamer.cpp:145-190,1601` | Send Unicode text via `CGEventKeyboardSetUnicodeString`-style JXA path or `osascript` for text input; map by scancode + layout. |
| TD-27 | Streaming / architecture | med | Pixels come from the VM's display (whole-screen readback, raw RFB/PPM, CPU crop, up to 4 copies per frame); occluded/off-screen windows get stale or guessed pixels; screensaver/login blanks all windows; no encoding (4K would not scale). | `window_streamer.cpp:1125-1508,1283-1284`; `compositor.cpp:939-986` | Long-term: per-window capture in guest or shared surface path (`pixel_format=2` placeholder); short-term: reduce copies, GPU swizzle. |
| TD-28 | Portability | med | Hard-coded values: `wsm`/`/Users/wsm`, `C:\Windows\System32\tar.exe`, `C:\Program Files\7-Zip\7z.exe`, `F:\WSM\...` in scripts and tests, `C:\` fallback root, default screen 1920x1080, ANSI `MAX_PATH` buffers and `*A` APIs (non-ASCII user names/long paths fail). | `window_streamer.cpp:83,253,701`; `app_registry.cpp:~265`; `paths.hpp:20,28,42`; `provision-guest.ps1`; `wsm_core_tests.cpp:72` | Wide APIs and `std::filesystem`; resolve tools by PATH/known folders; remove dev paths. |
| TD-29 | Compatibility | med | Tied to Tahoe: `--macos tahoe`, UserAccountUpdater/IndexSettings workarounds, MiniBuddy keys, `DidSee*` list, reduceTransparency geometry; plist keys and `startosinstall` flags may differ on other versions. | `wsm-offline-setup.sh:65-73,170-171,215-246`; `setup_assistant.cpp:122-129`; `provisioner.cpp:464` | Per-version profile table keyed by macOS name; keep scripts versioned. |
| TD-30 | Resource usage | med | Poll-hide thread: 400 ms process snapshot + `EnumWindows` forever on top of the WinEvent hook; prevents idle CPU states. | `wsmd.cpp:889-908` | Drop the poll; rely on the hook plus a one-shot retry after QEMU start. |
| TD-31 | CLI | med | `wsm launch` advertised but unimplemented; `register-shell` writes `<root>\build\native\bin\wsm.exe --install "%1"` which `wsm.exe` cannot handle; CLI never contacts wsmd; no arg parser or `--help`; banner `v0.1.0`; window-parking logic duplicated. | `wsm_cli.cpp:20,28,128-159,237-245` | Replace with a real wsmd-client CLI (section 11). |
| TD-32 | Packaging / layout | med | Setup scripts are read from `<root>\src\wsm-guest\...` at runtime; UI served from `<root>\src\wsm-manager` or `ui`; install tree must keep these paths. | `provisioner.cpp:595-597,857-859`; `wsmd.cpp:557-559` | Embed scripts or resolve via one `resources_dir()`. |
| TD-33 | Tooling / loading | med | `ssh` search falls through to every PATH entry (planted binary if a user-writable dir precedes); `WinHvPlatform.lib` linked statically so missing DLL fails load before the friendly message **(inferred)**; WsmManager and unvalidated `.exe` locations from `cmd.exe`/`powershell.exe` by name. | `ssh_tools.hpp:17-36`; `wsm-core/CMakeLists.txt:13`; `host_probe.cpp:140` | Restrict to System32/Program Files; delay-load `WinHvPlatform`; use full paths. |
| TD-34 | Security / WebView | med | Drop-install branch of `add_WebMessageReceived` does not check source origin; `runtime-password:get` returns the plaintext password to the page. | `wsm_manager_launcher.cpp:307-318,284-304` | Apply `trusted` check to all branches; remove or re-auth password read. |
| TD-35 | Privacy | med | Clipboard bridge syncs every Windows text copy (password-manager entries included) to the guest pasteboard; `suppress_next` set before `SetClipboardData` so a failure swallows the next copy; `set_host_text` called from watcher thread while monitor thread owns HWND. | `services.cpp:139-141`; `window_streamer.cpp:380-390` | Honour `ExcludeClipboardContentFromMonitorProcessing`/history formats; toggle in Settings; marshal to owner thread. |
| TD-36 | Versioning | low | Version drift: `kWsmVersion` 0.2.5; `/api/health` `0.1.0` (`wsmd.cpp:1200`); `CMakeLists.txt:2` 0.1.0; CLI banner `v0.1.0`; `build-release.ps1:16` default `0.2.0` vs `.iss` `0.2.5`; `version.hpp:2` comment names `WSM-Setup.iss` (file is `wsm-setup.iss`). | as listed | Single source (CMake-generated header) feeding code, `.iss`, ps1. |
| TD-37 | Docs/code | low | Comment says idle shutdown after 10 minutes, code uses 7 (`> 7 * 60 * 1000`). | `wsmd.cpp:739-744` | Fix comment or constant (code is authoritative today). |
| TD-38 | HTTP logic | low | `POST /api/update/install` shuts macOS down before verifying an update exists; a stray click stops the runtime. | `wsmd.cpp:1366-1376` | Check availability first. |
| TD-39 | Maintainability | low | `vm.toml` parsed three ways with different defaults (`runtime_size` 4/4096, `RuntimeHost::resources` 4/5120, `runtime_ssh_port`); `VmConfig` defaults call `resolve_wsm_root()` ~8 times with file I/O; `plan()` loops installers without `break` (last entry wins). | `wsmd.cpp:523-532`; `runtime_host.cpp`; `ssh_port.hpp:25-43`; `vm_manager.hpp:21-30`; `provisioner.cpp:129-141` | One `VmToml` reader; pick installer by name. |
| TD-40 | Maintainability | low | `wsmd.cpp` `main` is ~1100 lines, one ~70-branch `if/else` router, ~40 inline lambdas. | `wsmd.cpp:534-1650` | Route table with handler functions; split composition root. |
| TD-41 | Dead code | low | `VmManager` start/stop/snapshot/TCP QMP (4444/4445), `/api/vm/log`, `legacy_state`/`qemu_log_tail`, `/api/provision/*`, `/api/template/save`, `GuestBridge`, `src/wsm-guest-agent/`, `src/wsm-arm64/`, `WasapiAudioBridge` (unfed), `SharedFolderManager` (unused), `ssh_port_`, `qemu_img_`, `share_dir_`, `wait_for_marker`, `fnv1a`/`last_hash`, `InputText` (0x0124), `qmp-reset-hold`, `/api/compositor/test-window`, lightweight-runtime wizard option. | N1 8, N2 8.17, N3 7 | Delete in a first cleanup commit; keep `protocol.hpp` structs still used by the compositor. |
| TD-42 | Observability | low | `provision.log` and `runtime.log` unbounded append (provision opens per line, logs typed guest commands; `runtime.log` skipped silently if `logs\` absent). | `provisioner.cpp:88-100`; `runtime_host.cpp:66` | Rotate; `create_directories`. |
| TD-43 | Setup / UI | low | Percent goes backwards (FirstBoot 96 then Finishing 94); `S.runtime` and `retry` ignored; install-time RAM boost to 8 GiB on >= 24 GiB hosts and commit check uses `ullAvailPageFile`. | `provisioner.cpp:1120,1381,456-459,1431-1439`; `setup.js:84,202` | Monotonic progress; honour fields or drop. |
| TD-44 | Compositor | low | `new CreateUpdatePayload` leaks if `PostMessageW` fails; `set_window_identity` calls `CoInitializeEx` per call without uninit; `resolve_safe_host_path` prefix compare lacks separator boundary (unused). `in_q_` unbounded while QMP stalls. | `compositor.cpp:930-931,1046`; `services.cpp:325`; `window_streamer.hpp:265` | Free on failure; one-time COM init; bound the queue. |
| TD-45 | Streaming / races | low | `watch_proc_`, `vnc_sock_`, `trim_report_`, `g_end_hook` accessed from several threads without synchronisation; detached threads capture `this` and outlive `stop()` (clipboard paste, mount, drop-open). | `window_streamer.cpp:~262-264,603-606`; `wsmd.cpp:502,914` | Atomics or `mu_`; joinable helper-thread pool. |
| TD-46 | Licensing | low | Winget manifest says `License: Proprietary` while repo is Apache-2.0. | `packaging/winget/make-manifests.ps1:65` | Correct to Apache-2.0 (and mention bundled GPL). |
| TD-47 | Static serving | low | `/ui/*` rejects `..` and `\` only; `/` subpaths and `:` forms not normalised **(inferred, likely harmless)**. | `wsmd.cpp:1167-1180` | Canonicalise and prefix-check against `ui_dir`. |
| TD-48 | Shell integration / WebView | low | Win11-only DWM attributes set without a version check; WsmManager UI thread blocks up to 3.2 s in `ensure_wsmd_running`. | `wsm_manager_launcher.cpp:195-200,113-128` | Gate on OS build; move off the UI thread. |
| TD-49 | Test coverage | low | `wsm_core_tests` needs hardware and `F:` drive; Provisioner, RuntimeHost, wsmd router, Updater, guest scripts untested; 3 test exes not in CI. | `tests/`, `ci.yml:40` | Interface-ise reims/QMP/SSH for fakes; add HTTP-layer tests; run bash tests in CI via Git Bash. |
| TD-50 | Legacy agent (if revived) | low | Unauthenticated listener on all interfaces, SIGPIPE unhandled, unchecked `malloc`, desync on bad magic, 16 ms full-window capture of all windows, deprecated `CGWindowListCreateImage`, global-coordinate mouse. README claims arm64 translation but installer rejects arm64-only apps. | `wsm_guest_agent.m:85-94,148-231,244,284`; `wsm-install.sh:39-43` | Do not revive; delete (TD-41). |
| TD-51 | Setup / UI | med | **Observed by owner on WSM 0.2.5 (2026-12-06):** in the setup wizard, choosing a new runtime storage location (create a new folder in the picker, select it) and then pressing Install does nothing. Restarting the app and pressing Install works. Root cause not confirmed. Suspects: `startInstall` returns silently when `/api/setup/begin` fails without an `error` field or `api()` rejects; `go("review")` re-render after `S.env = null`; the modal folder picker runs on wsmd's single HTTP thread; the chosen folder gets `\WSM-Runtime` appended. | `setup.js:129-153,201-209`; `wsmd.cpp:136-162,1130-1143`; `runtime_storage.cpp` | Reproduce on T2, fix root cause, add a regression test: choose new folder, then Install starts setup without a restart, and any failure shows an error. WSMac P6 U1 (297f3ba, T1 only): three code paths fixed and tested; T2 pending (L-04). |
| TD-52 | Setup / GPU | high | **Observed on owner's PC with WSM 0.2.6 (2026-12-06):** setup stops at 42% ("The macOS installer didn't start"). reims-vgpu picks a discrete GPU before an integrated one, and its metal2vulkan translator refuses the GTX 1050 Ti (Pascal, driver 560.94, Vulkan 1.3): `InvalidDescriptor(DeviceDescription)`, then `rvg_graphics_device_create: the host refused memory, a pipe, a thread or a GPU device`. The Intel UHD 630 on the same PC works. WSM never sets `--gpu` and has no fallback, and the setup UI shows only a generic error. | `provisioner.cpp` (start path), reims-ctl `[gpu]` in `vm.toml` | On a GPU device-create refusal, retry with the next GPU from `reims-ctl gpus` and persist it with `reims-ctl set <vm> --gpu N`. Expose the GPU choice in settings, and surface the refusal reason in setup. Workaround applied: `reims-ctl set wsm-default --gpu 2`. |

Counts: 10 high (TD-01..TD-09, TD-52), 27 med (TD-10..TD-35, TD-51), 15 low (TD-36..TD-50); 52 items.

Merge notes: TD-01 merges N1 H, N2 #1, N3 #1 (and the "slirp reaches host" note); TD-04 merges N1 H blocking-loop, N2 #12, N3 #6; TD-10 merges N1 M plaintext password, N2 #8; TD-12 merges N1 M and N2 #9, N3 #12 SSH options; TD-16 merges N1 L (vm-dir strings), N2 #6; TD-19 merges N1 M, N2 #19, N3 #16.

---

## 10. Fork hygiene: what to rename or re-point so WSMac coexists with WSM

| Item | Current value | Location | Action |
|---|---|---|---|
| HTTP port | 17421 | `wsmd.cpp:939-960`; `wsm_app_launcher.cpp`; `wsm_manager_launcher.cpp:235`; `app.js`; `setup.js`; origin check `wsm_manager_launcher.cpp:246-249` | New port, single constant shared by all 3 exes and the JS origin check |
| WebDAV port | 17422 | `wsmd.cpp:678`; `webdav_server.hpp:154` | New port |
| VNC | `-vnc 127.0.0.1:15` (TCP 5915) | `runtime_host.cpp:232`; `window_streamer.hpp:85` (`kVncPort`); `provisioner.cpp:1112` | New display number or unix socket |
| SSH port | default 2222, then 52222-52321 | `ssh_port.hpp:55-77` | Different default range |
| VM name | `wsm-default` | ~10 places (TD-16) | Constant or parameter; different name avoids sharing `vms\wsm-default` |
| Guest account | `wsm`, uid 501 | `wsm-offline-setup.sh`, `window_streamer.cpp:83,253,701` | Optional; rename only with the scripts |
| Root/data dir | `%LOCALAPPDATA%\WSM`, `root.txt`, default install `%LOCALAPPDATA%\Programs\WSM`, fallback `C:\WSM`, env `WSM_ROOT` | `paths.hpp:16-70`; `wsm-setup.iss:20` | Rename all; rename env var |
| `%LOCALAPPDATA%\WSM\ssh\<hash>\` | key copy dir | `ssh_private_key.hpp:78-88` | Rename |
| Window classes | `WsmNativeManagerWindow` (wsmd `FindWindowW` at `:107,144`, `wsm_cli.cpp:45`), `WSM.Runtime.Tray` (`tray_icon.hpp:18`), `WsmSessionWatcher` (`wsmd.cpp:919`), compositor window class (`compositor.cpp`, not captured in notes) | as listed | Rename; Quit logic finds WsmManager by class and image path |
| Executable names | `wsmd.exe`, `WsmManager.exe`, `wsmlaunch.exe`, `wsm.exe` | CMake, launchers' sibling-exe lookup, process-identity checks, Inno `[Run]`, updater restart line, tray Quit | Rename consistently, including `TerminateProcess` image match |
| Registry | `HKCU\...\Run\WSM`; ProgIDs `WSM.MacDiskImage`, `WSM.MacPackage`, `WSM.MacAppBundle`; `.dmg/.pkg/.app` associations (written on every wsmd start) | `wsmd.cpp:689-718`; `shell_integration.cpp:259-279` | Rename keys; **do not** claim `.dmg/.pkg/.app` while WSM is installed (last writer wins), or make association opt-in |
| AUMIDs | `WSM.App.<bundle-id>` | `compositor.cpp:1039-1070`; `shell_integration.cpp` | Prefix change; shortcuts and taskbar grouping use it |
| Shortcut folders/names | Start Menu `Programs\WSM Apps`, ` (macOS)` suffix | `shell_integration.cpp`; `wsm_cli.cpp relink-shortcuts` | Rename |
| Updater feed | `/repos/mxhm11cr/WSM/releases/latest`, asset `WSM-Setup-*.exe`, `https://github.com/` URL prefix | `updater.cpp:21-22` and asset matching | Re-point to WSMac repo or disable (TD-05) |
| Winget id | `mxhm11cr.WSM` | `updater.cpp:22`; `make-manifests.ps1:1,16-18` | New id and manifest path |
| Inno Setup | `AppId {FC777B63-3C0A-4B29-9E05-817D50AA8BA9}`, `AppName=WSM`, `DefaultDirName`, `OutputName WSM-Setup-<ver>`, installer refuses when QEMU/reims-ctl files in use (`:163-167`) | `wsm-setup.iss:5-26,74` | **New AppId GUID** (same GUID = in-place upgrade over WSM); new names |
| Package/zip names | `WSM-<ver>-win64` | `build-release.ps1:21-22` | Rename |
| Version constants | `kWsmVersion`, `/api/health`, CMake project, CLI banner, ps1 default | TD-36 | Single source |
| QEMU window / sockets | `wsm-in.sock`, `wsm-cap.sock`, `wsm-profile`, `wsm-installing`, `wsm-welcome-restart`, `WSMPAYLOAD`, `id_ed25519 -C wsm-runtime` | `runtime_host.cpp:230-235`; `provisioner.cpp` | Rename optional (live in per-VM dir); keep consistent |
| Guest-side paths | `/Library/WSM`, `~/Library/Caches/WSM`, `~/Windows`, `~/Downloads/WSM`, LaunchDaemon `com.wsm.firstlogin` | guest scripts, `window_streamer.cpp` | Rename together with scripts |
| WebView2 user data | `<root>\cache\webview2` | `wsm_manager_launcher.cpp:205,208` | follows root rename |
| reims-ctl state | `REIMS_CTL_CONFIG_DIR` isolation under `runtime\config\reims-ctl`; legacy installs share reims-ctl's global registry (`reims_registry.hpp:8-14`) | `wsmd.cpp:547-556` | Ensure a fresh root always isolates, so WSMac and WSM do not see each other's VMs |
| Coexisting QEMU | `qemu.pid` file-id check pins the exe path under root | `runtime_host.cpp:71-76` | Fine when roots differ; both can run only if ports/VNC/ssh differ and RAM allows |
| Hard-coded dev paths | `F:\WSM` | scripts, `wsm_core_tests.cpp:72-73,179` | Remove |
| Branding | UI strings "WSM", tray tooltip, `README`, `NOTICE`, `THIRD_PARTY_NOTICES.md` (lists upstream revisions), icons `wsm.rc` | | Replace; keep Apache NOTICE and third-party notices accurate |
| License wording | winget `Proprietary` | TD-46 | Fix |

---

## 11. Extension points for WSMac

Consolidated from N1 9, N2 9, N3 8. Prerequisite for anything below that adds exec: fix TD-01, TD-02, TD-03 first.

### 11.1 `wsmac` CLI binary (WSL-style)

- Do not extend `wsm.exe`; create a new exe that is a wsmd HTTP client. Reuse `ensure_service()` and `post()/get()` from `wsm_app_launcher.cpp:30-104` (also duplicated in `wsm_manager_launcher.cpp:66-128`; hoist into one shared header). Existing endpoints already cover `--status` (`GET /api/vm/status`), `--shutdown` (`POST /api/vm/stop`), start (`POST /api/vm/start`), sleep (`POST /api/vm/sleep`).
- Alternative for pure-local tools: header-only helpers usable without wsmd: `ssh_tool_command()` (`ssh_tools.hpp`), `ssh_private_key_path()` (`ssh_private_key.hpp`), `runtime_ssh_port()` (`ssh_port.hpp`), `resolve_wsm_root()` (`paths.hpp`), QMP client (`qmp_unix.hpp`).

### 11.2 Run commands in the guest (`wsmac <cmd>`, shell, pipes, exit codes, PTY)

- Best channel: SSH as `wsm@127.0.0.1:<ssh_port>` (key, passwordless sudo already provisioned). Ensure runtime awake via `RuntimeHost::ensure_running` (resumes Paused) and count activity so the idle thread does not pause mid-session (`last_activity_ms_` is touched only by `guest_exec`/`quick`/`queue_events`; an interactive `ssh -tt` must refresh it or add a "CLI session active" guard next to `no-autopause`, `wsmd.cpp:770-772`).
- Option A (cheap, correct): the CLI spawns `ssh.exe` directly (stdin/stdout/stderr inherited, `-tt` for TTY, ConPTY for resize/signals). Copy the pattern in `runtime_password.cpp:29-59`.
- Option B (through wsmd): `POST /api/exec` -> `WindowStreamer::guest_exec(command,&out,timeout,on_line)`. Limits to design around: one `ssh.exe` per call (~1 s), stdin closed immediately (`window_streamer.cpp:274`), stdout+stderr merged (`spawn`, `:209-210`), `quote_arg` escapes only `"` and uses ANSI `CreateProcessA` (TD-28). Needs a new `spawn` variant with separate stderr and stdin forwarding plus a streaming transport (chunked HTTP or named pipe).
- Never route user commands through `quick()` (global lock, no PTY, marker spoofable).

### 11.3 Installing macOS versions headlessly (`wsmac --install --version <name>`)

- `Provisioner` has no GUI dependency: construct with the root, `begin(true, err)`, poll `snapshot()`/`busy()`, join before exit. Map `--accept-license` to `license_accepted` and make the recorded `accepted_via` truthful (`provisioner.cpp:1411-1413`). `plan()` for preflight, `select_runtime_storage()` for `--storage <dir>` (folder picker is the only GUI part).
- Required changes: parameterise `vm_` and `--macos` (replacing `"tahoe"`, `provisioner.cpp:464`), per-VM `runtime-ready-<vm>.json`/`setup-running-<vm>`, `guest\<vm>\{id_ed25519,password}` (`ssh_private_key.hpp:68`, `make_payload`, `runtime_password.cpp:15-17`), per-VM VNC/SSH ports, installer discovery by name (TD-39), per-version size estimates (19.7/40 GB constants `:162-163`), per-version Setup-Assistant `samples[]` (or rely on offline-script layers which need no templates), cancel + timeouts (TD-17). Which `--macos` values reims-ctl accepts and per-version OpenCore config are **unknown**.
- Progress output: add stdout/exit-code mapping (provisioner only writes `provision.log` + snapshot today).

### 11.4 Post-setup provisioning hook (Homebrew, Xcode, keychain)

- Insert between `wait_for_first_sign_in()` success and `step_finish()` (`provisioner.cpp:1497-1499,1472`; `repair_first_boot` `:1366-1369`). Network is on, SSH + sudo work, `wsm` owns the console, Finder up. Use stdin-delivered scripts (`ssh ... /bin/sh -s`).
- Homebrew: `NONINTERACTIVE=1` as `wsm` after Command Line Tools; persist PATH in `~wsm/.zprofile` (extend `wsm-offline-setup.sh` section 5 or ship `agent/wsm-brew.sh` via `copy_to_guest` like `wsm-trim.sh`).
- Xcode: `wsm-install.sh` already handles `.xip/.dmg/.app`, `xcode-select -s`, license accept, `-runFirstLaunch`, `DevToolsSecurity`, `_developer` group (`:54-62`); transport pattern in `app_installer.cpp:244-296`.
- Keychain: auto-login via `kcpassword` does not unlock the login keychain; add `security unlock-keychain -p "$(cat password)"` over SSH per session (password sync already in `runtime_password.cpp:165`).
- Offline (Recovery) additions belong in `wsm-offline-setup.sh`; network/session-context items belong in the post-sign-in hook or the versioned `wsm-trim.sh` flow (`window_streamer.cpp:747-751`).

### 11.5 Port forwarding (guest listening port to `localhost`)

- Guest to host push channel: add a `P <port,port,...>` line to the JXA loop (low cadence; source e.g. `lsof -iTCP -sTCP:LISTEN -nP` **(inferred; not in repo)**) and extend the parser at `window_streamer.cpp:730-790`.
- Forwarding: simplest is per-port `ssh -N -L 127.0.0.1:<p>:127.0.0.1:<p>` reusing `ssh_base()`; or QMP `human-monitor-command hostfwd_add net0 tcp:127.0.0.1:<h>-:<g>` / `hostfwd_remove` (netdev id `net0` confirmed only for the legacy line, `vm_manager.cpp:91`; verify the id reims-ctl uses **(inferred)**). QEMU only forwards declared ports; reims-ctl owns the netdev, so no `hostfwd` edits from this repo except via `--extra-args` (which overwrites the whole string: merge with `apply_profile`, `runtime_host.cpp:230-235`). Forwards vanish on QEMU restart: persist rules and replay after `ensure_running` (`runtime_host.cpp:165`) or in the keep-warm thread.

### 11.6 Windows interop (guest launches Windows executables, e.g. `code`)

- Needs a guest-to-host request path: (1) guest shim writes to a FIFO read by the JXA watcher which prints `X <b64 argv>` (authenticated by the SSH session); or (2) guest calls `10.0.2.2` on a new token-protected endpoint (do not reuse the open 17421 API). Host side: `guest_path_of_windows` (`window_streamer.cpp:455-464`) maps Windows to `~/Windows/<drive>/...`; add the reverse mapper, an allowlist/quoting policy, `CreateProcess`, optional stdio proxy, and a guest shim. `protocol.hpp` has no exec message.

### 11.7 Clipboard for `pbcopy`/`pbpaste`

- Guest `pbcopy` already reaches Windows (JXA `changeCount` to `C` line) and Windows copies reach `pbpaste` (`window_streamer.cpp:112-119,388`) while the watcher is live (needs GUI console session). For a Windows-side `pbcopy`/`pbpaste` CLI, call `set_guest_clipboard` / `quick("pbpaste")` via a host entry point; images/RTF and no-GUI-session sync are future work.

### 11.8 Windows drives as `/Volumes/C`

- Server already serves each drive at `/<token>/C/`; `mount_webdav 'http://10.0.2.2:17422/<token>/C/' /Volumes/C` should work without server changes **(inferred)**; needs `sudo mkdir /Volumes/C && sudo chown wsm` or a cheap `sudo ln -s ~/Windows/C /Volumes/C` alias **(inferred)**. Missing: drive hot-plug, read-only option, and TD-06/TD-22 fixes before widening exposure.

### 11.9 Reusable infrastructure

- `RuntimeHost` is the seam for start/stop/status; idle policy lives in `wsmd.cpp:726-818`.
- Two extra QMP sockets via `QmpSession` for new host-to-QEMU control; `AppInstaller` as template for long guest jobs with `STAGE`/`ERROR`/`APP` line progress; `scp` helper for bulk transfer (slow, per call); `wsm-trim.sh` deployment pattern for shipping a guest helper without compiling in macOS; marker-file pattern in `runtime\config\` or a new `wsmac.toml` there.
- Disk compaction pipeline (`wsm-shrink.sh` + `qemu-img convert`) is reusable for per-distro-style images.

---

## 12. Known gaps in this analysis

- **reims-vgpu / reims-ctl / reims-util internals not analyzed** (source absent): QEMU argument construction, `vm.toml` schema, Apple download endpoints, board IDs, OpenCore version/config/checksums, macOS values other than `tahoe`, netdev id, how `--extra-args` merges, `reims-graphics-pci` and metal2vulkan internals. Real QEMU command line is therefore unknown beyond the fragments WSM injects (`-vnc`, `-qmp`, `-set drive.disk.*`, USB payload, `--disk-controller`); the only full command line in the repo is the dead legacy one (`vm_manager.cpp:27-105`).
- No code was built or run; no hardware (WHPX, GPU), VM, or network behaviour was observed. All timing/latency numbers are the authors' comments (e.g. 68 ms vs 106 ms key-to-pixel, `window_streamer.cpp:1286-1287`).
- Unverified or **(inferred)**: guest reachability of 17421 via 10.0.2.2 (slirp policy); `WinHvPlatform` load-order failure on missing DLL; guest `/Volumes/<letter>` mounts; port forwarding via HMP `hostfwd_add`; `lsof` as a port source; JXA/`osascript` TCC and pasteboard behaviour on newer macOS; AltGr behaviour; whether older Setup-Assistant templates (1744x984) come from Sequoia or an earlier Tahoe build; OpenCore/EDK2 license text; Win11 DWM attributes harmless on Win10.
- Not analyzed in depth: compositor internals beyond what N3 covers (e.g. window class name, DWM calls), `host_probe.cpp`, `shell_integration.cpp`, `tray_icon.hpp`, `app_registry` 7-Zip import, the HTML/JS UI beyond endpoint inventory, `packaging/*.ps1` details, `THIRD_PARTY_NOTICES.md` revisions, git history, upstream issue tracker.
- Legal: Apple SLA/EULA restrictions on macOS virtualisation on non-Apple hardware, and GPL source-offer mechanics for the bundled QEMU/reims binaries, were flagged but not assessed.
- Third-party upstream code (steelbrain/reims-vgpu, qemu-reims-vgpu, Nwflower/Reims-Go patches) was not fetched; patch descriptions come from the repo's own `packaging/patches`.

### Contradictions between notes, resolved against source

| Topic | Notes disagreed | Resolution |
|---|---|---|
| Idle-shutdown delay | N1: comment says 10 min, code 7 min | Code is 7 min (`wsmd.cpp:744` `7 * 60 * 1000`); comment at `:739-740` is stale (TD-37) |
| `.iss` vs ps1 version default | N2: `.iss` 0.2.0 vs `build-release.ps1` 0.2.5 (as written: ".iss and build-release.ps1 disagree (0.2.5 vs 0.2.0)", order ambiguous) | `wsm-setup.iss:3` = `0.2.5`; `build-release.ps1:16` = `0.2.0` |
| Guest agent connection direction | N3: agent header comment says agent "connects to" host (4445); code listens | Agent binds `0.0.0.0:4445` and `accept()`s (`wsm_guest_agent.m:238-256`); header comment is wrong; host `GuestBridge` connects out via hostfwd |
| Which QEMU command line is real | N1/N2 vs older mentions of `vm_manager` cmdline | `build_qemu_command` is dead for launching; real line is built by reims-ctl; legacy line still shows hostfwd 4444/4445/2222, TCP QMP, `-vga`, which the live runtime does not use |
| QMP in setup vs runtime | N2: setup uses `qmp.sock`; N3: input/capture use `wsm-in/cap.sock` | Both right: setup uses `qmp.sock` (reims-ctl default); `wsm-in.sock`/`wsm-cap.sock` are added only for the runtime profile (`provisioner.cpp:1109-1115`, `runtime_host.cpp:230-235`); `setup_assistant_loop` during runtime uses the shared session |
