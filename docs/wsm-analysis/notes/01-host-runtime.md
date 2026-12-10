# 01 - Host runtime core, process lifecycle, CLI, build/tests

Source: `H:/Coding/_untrusted/WSM` (shallow clone, HEAD `4580bd15` per graph report). All paths are relative to that root. Version in code: `kWsmVersion = "0.2.5"` (`src/wsm-runtime/include/wsm/version.hpp:5`). Read-only analysis; nothing was built or run. The graphify graph was only used for orientation; every claim below was checked against source. **(inferred)** marks anything not read directly.

## 0. Headline findings

1. **wsmd does not launch QEMU itself.** The single runtime owner is `RuntimeHost`, which shells out to an external, prebuilt `reims-ctl.exe` (`<root>\cache\cargo\bin\reims-ctl.exe`, `runtime_host.cpp:37`) for every start/stop/config change (`start|stop|set|eject|delete|create`). The real QEMU command line is built inside reims-ctl from `vm.toml` plus WSM's `--extra-args`; **it is not in this repo**. `VmManager::build_qemu_command` (`vm_manager.cpp:27-105`) is legacy/dead for launching: it is only reachable via `GET /api/vm/cmdline` and `wsm vm-cmd`, and `runtime_host.hpp:5-7` says so explicitly.
2. **wsmd = single-threaded blocking HTTP/1.1 server on `127.0.0.1:17421`** (`wsmd.cpp:939-962,969-1642`) with `Access-Control-Allow-Origin: *`, no auth, no Origin/Host check. This HTTP API is the only control plane: `WsmManager` (WebView2 UI), `wsmlaunch` (shortcuts) and the tray all go through it, or through in-process calls. There are no named pipes, COM servers or `WM_COPYDATA` channels.
3. **The in-guest channel is SSH, QMP and VNC, not an agent.** `wsm@127.0.0.1:<ssh_port>` with a per-install ed25519 key (OpenSSH client from Windows), QMP over AF_UNIX sockets, and QEMU's VNC on `127.0.0.1:5915`. The old guest-agent bridge on TCP 4445 is not started (`wsmd.cpp:656-658`). `WindowStreamer::guest_exec()` is a ready-made "run a command in macOS, get an exit code" primitive.
4. `wsm.exe` (CLI) never talks to wsmd. It is a grab-bag of in-process dev/diagnostic commands. `wsm launch` is advertised in usage text but **not implemented** (`wsm_cli.cpp:28` vs. no branch).
5. **Security posture is poor for a local daemon**: CSRF/CORS-readable control API, an uncaught `std::stoi` exception in `url_decode` (remote crash), PowerShell command assembly from a request body, plaintext runtime password on disk, unauthenticated loopback VNC, `StrictHostKeyChecking=no`. See section 8.
6. **Updater is hard-wired to upstream** (`github.com/mxhm11cr/WSM`, `updater.cpp:21-22`; winget id `mxhm11cr.WSM`). A WSMac fork must retarget or disable it, or it will offer to install upstream releases over WSMac.
7. Tests: 8 test executables; CI runs only 5 headless ones. No test covers wsmd's HTTP layer, RuntimeHost, Updater, or anything needing WHPX/a GPU/a VM.

## 1. Architecture

### 1.1 CMake targets (`CMakeLists.txt`, `src/*/CMakeLists.txt`, `tests/CMakeLists.txt`)

Top-level: C++20, no extensions (`CMakeLists.txt:4-6`); MSVC flags `/W4 /utf-8 /EHsc /MP`, defines `NOMINMAX WIN32_LEAN_AND_MEAN UNICODE _UNICODE _CRT_SECURE_NO_WARNINGS` (`:8-10`). Output to `build/bin` (`:12-14`). Subdirs order: proto, core, compositor, services, runtime, tests (`:16-22`). Windows-only; no non-MSVC branch (the packaging script mentions `toolchains\msys64` but only for tools/strip, `build-release.ps1:16`).

| Target | Type | Sources | Links (PUBLIC unless noted) |
|---|---|---|---|
| `wsm-proto` | INTERFACE | headers only (`protocol.hpp`) | - |
| `wsm-core` | STATIC | `host_probe.cpp`, `vm_manager.cpp`, `qmp_unix.cpp` (`wsm-core/CMakeLists.txt:1-5`) | wsm-proto, `WinHvPlatform`, dxgi, ws2_32 |
| `wsm-compositor` | STATIC | `compositor.cpp` | wsm-proto, d3d11, dxgi, dcomp, user32 |
| `wsm-services` | STATIC | `services.cpp` (clipboard, WASAPI, shared-folder map) | wsm-proto, ole32, user32 |
| `wsm-appman` | STATIC | app_registry, guest_bridge, shell_integration, provisioner, runtime_host, window_streamer, setup_assistant, runtime_storage, app_installer, webdav_server, updater (`wsm-runtime/CMakeLists.txt:1-13`) | wsm-core, wsm-compositor, wsm-services, ws2_32, ole32, shell32, advapi32, psapi, winhttp, bcrypt |
| `wsm` | exe (console) | `wsm_cli.cpp` | core, compositor, services, appman |
| `wsmd` | exe (console subsystem, hidden via `CREATE_NO_WINDOW` by launchers) | `wsmd.cpp` | core, compositor, services, appman, ws2_32 |
| `WsmManager` | exe (`WIN32`) | `wsm_manager_launcher.cpp`, `runtime_password.cpp` | wsm-core, **static** `WebView2LoaderStatic.lib`, dwmapi, ole32, ws2_32, shell32, advapi32 |
| `wsmlaunch` | exe (`WIN32`) | `wsm_app_launcher.cpp` | ws2_32, shell32 (TaskDialog resolved by `LoadLibrary` at runtime, `wsm_app_launcher.cpp:159`) |
| `wsm_icon_res` | custom target | `wsm.rc` -> `wsm.res` via `${CMAKE_RC_COMPILER}` directly (`CMakeLists.txt:60-69`) | linked into wsm, wsmd, WsmManager, wsmlaunch via `target_link_options` |

Notes:
- `WSM_WEBVIEW2_DIR` defaults to `third_party/webview2` (extracted NuGet `Microsoft.Web.WebView2`; CI pins 1.0.4370.26, `ci.yml:26-32`). `third_party/` is **not** in the clone; the configure fails without it.
- `wsm-core` links `WinHvPlatform.lib` statically (`wsm-core/CMakeLists.txt:13`) while `host_probe.cpp:140` also does `LoadLibraryW(L"WinHvPlatform.dll")` with a friendly "enable Windows Hypervisor Platform" error. If the DLL is absent, every exe that links wsm-core (wsm, wsmd, WsmManager) would fail to load before that message is reachable **(inferred; loader behaviour)**.
- `wsm-appman` is one big static lib that contains essentially all runtime logic; `wsmd.cpp` (1651 lines) is the composition root plus the HTTP router.
- The `src/wsm-manager/` directory is the HTML/JS UI (`index.html`, `setup.html`, `app.js`, `setup.js`, `styles.css`), served by wsmd from `ui_dir` (`wsmd.cpp:557-559`: `<root>\src\wsm-manager` if it exists, else `<root>\ui`). Release layout (`packaging/build-release.ps1:1-14`): `bin\ ui\ src\wsm-guest\... cache\cargo\bin\ runtime\reims-ctl\qemu\current\ runtime\reims-ctl\prebuilt\ licenses\`.

### 1.2 Module responsibilities

| Module | File(s) | Responsibility |
|---|---|---|
| Composition root + HTTP API | `wsmd.cpp` | Wires compositor, clipboard, audio, streamer, installer, updater, WebDAV share, tray; runs idle/keep-warm policy; session-end handler; HTTP router (1041-1638) |
| Runtime lifecycle owner | `runtime_host.cpp/.hpp` | `RuntimeHost`: status via `qemu.pid` + QMP `query-status`; pause/resume (`stop`/`cont`); start/stop/set via reims-ctl; applies WSM's QEMU extra-args profile; disk compaction via `qemu-img` |
| Legacy VM manager | `wsm-core/vm_manager.cpp` | Builds a QEMU command line, direct `CreateProcessA`, TCP QMP. Effectively dead for launching (see 3.2) |
| QMP client | `wsm-core/qmp_unix.cpp` | AF_UNIX Winsock QMP: one-shot `QmpUnixClient`, persistent thread-safe `QmpSession`, key/mouse/typing helpers, PPM->BMP |
| Host probe | `wsm-core/host_probe.cpp` | WHPX capability + partition create/delete, DXGI adapters, dynamic Vulkan probe, OS/CPU/RAM/disk (`/api/system`, `wsm doctor`) |
| Paths | `wsm-core/paths.hpp` | `resolve_wsm_root()`, `save_wsm_root()`, `compute_recommended_guest_resources()` |
| Child-process job | `child_processes.hpp` | Job object that owns spawned helpers; `stop_child_processes()` on Quit |
| Process identity | `process_identity.hpp` | Verifies a PID really runs a given exe (file-id compare), used to validate `qemu.pid` |
| Tray | `tray_icon.hpp` | Notification-area icon thread; menu: Open WSM / Stop macOS / Quit WSM completely |
| Shell integration | `shell_integration.cpp` | .icns->.ico, Start Menu + Desktop `.lnk` per Mac app (target `wsmlaunch.exe "<bundle-id>"`, AUMID `WSM.App.<id>`), HKCU file associations |
| Updater | `updater.cpp` | GitHub latest-release check, download+verify, detached silent installer |
| Runtime password | `runtime_password.cpp` | Read/change the macOS account password over SSH with a pending/commit file protocol; used by WsmManager |
| Storage selection | `runtime_storage.cpp` | Chooses a drive for VMs/installers/tmp using NTFS junctions + `storage-path.txt` |
| Launchers | `wsm_app_launcher.cpp` (`wsmlaunch`), `wsm_manager_launcher.cpp` (`WsmManager`) | See 3.7, 3.8 |
| Small policy headers | `runtime_idle.hpp`, `runtime_desktop.hpp`, `vm_health.hpp`, `ssh_port.hpp`, `qemu_extra_args.hpp`, `reims_registry.hpp`, `diagnostic_output.hpp`, `ssh_tools.hpp`, `ssh_private_key.hpp` | Pure functions (unit-tested): idle rules, guest probe shell snippets, QMP status parsing, SSH port selection, QEMU arg quoting, etc. |

Key types: `RtState {NotInstalled, Off, Starting, Running, Paused, Stopping}` and `RtStatus {state,pid,working_set_mb,qmp_reachable}` (`runtime_host.hpp:21-28`); `VmState` (9 states) / `VmConfig` / `VmStatus` (legacy, `vm_manager.hpp:9-44`); `ProvisionState` (anonymous-namespace struct in `wsmd.cpp:314-451`, a log-tailing wrapper for ad-hoc PowerShell jobs); `UpdateState` (`updater.hpp:25-38`); `TrayAction {Open, StopRuntime, Quit}`.

`RtState` -> API string (`runtime_host.cpp:23-33`): `Running` is reported as `"ready"`, `Off` as `"stopped"`. wsmd further downgrades `ready` to `waiting_for_guest` until `streamer.desktop_ready()` and to `setup_attention` during setup (`wsmd.cpp:1237-1239`).

## 2. Dependencies

### 2.1 Windows APIs / SDKs (observed)
- Win32: Job Objects, Toolhelp32, `SetWinEventHook`, `EnumWindows`, `SetWindowLongPtr`, `ShutdownBlockReasonCreate`, `SetProcessShutdownParameters(0x3FF)`, `Shell_NotifyIcon`, `RegCreateKeyEx`, `DeviceIoControl(IOCTL_STORAGE_QUERY_PROPERTY)` on `\\.\X:` (`wsmd.cpp:473-499`), `FSCTL_SET_REPARSE_POINT` (junctions, `runtime_storage.cpp:206-230`), `GetFinalPathNameByHandle`.
- Winsock: TCP loopback (HTTP, WebDAV, QMP legacy, VNC), **AF_UNIX** (`afunix.h`, Win10 1803+) for QMP, `WSA_FLAG_NO_HANDLE_INHERIT` (`qmp_unix.cpp:34-35,438-439`).
- WinHTTP + BCrypt (updater), WHPX (`WHv*`), DXGI 1.6, D3D11/DirectComposition, WASAPI, COM shell (`IShellLink`, `IFileOpenDialog`), WebView2 (WRL).
- Windows 10 floor: README says Win10 21H2+ (`README.md:64`). Win11-only DWM attributes (caption colour 35/36, backdrop 38) are set without version checks (`wsm_manager_launcher.cpp:195-200`); on Win10 they are ignored by DWM **(inferred)**.

### 2.2 Third-party binaries expected at runtime (none are in this repo)
| Binary | Expected path (relative to WSM root) | Located by | Notes |
|---|---|---|---|
| **reims-ctl.exe** (+ reims-util.exe) | `cache\cargo\bin\reims-ctl.exe` | hard-coded `runtime_host.cpp:37`, `provisioner.cpp:78` | Rust tool from `steelbrain/reims-vgpu`; owns `vm.toml`, builds the QEMU command line. Build script: `scripts/build-reims-vgpu.ps1` (hard-coded `F:\WSM`, `install-ctl.sh` via MSYS2 CLANG64 + rustup) |
| **QEMU** (patched, with `reims-graphics-pci`) | `runtime\reims-ctl\qemu\current\bin\qemu-system-x86_64.exe`, `qemu-img.exe` | hard-coded `runtime_host.cpp:75,274`, `wsmd.cpp:442` | Baseline `steelbrain/qemu-reims-vgpu@4571...`+3 Win10/WHPX patches (`packaging/patches/QEMU-SOURCES.txt`) |
| Option ROM / GPU kexts | `runtime\reims-ctl\prebuilt\ReimsGraphics-...rom` | `vm_manager.hpp:25` (legacy), packaging | |
| **OpenSSH client** (`ssh`, `scp`, `ssh-keygen`) | search order: `System32\OpenSSH`, `%ProgramW6432%\OpenSSH`, `%ProgramFiles%\OpenSSH`, then every `PATH` entry (`ssh_tools.hpp:17-36`) | `ssh_tool_command()` | Missing -> `ssh_tools_missing_message()`. PATH search after Program Files = planted-binary risk if a user-writable dir is earlier on PATH (low) |
| **WebView2 runtime** | system Evergreen | `CreateCoreWebView2EnvironmentWithOptions`, user-data `<root>\cache\webview2` (`wsm_manager_launcher.cpp:205,208`) | |
| `winget`, `cmd.exe`, `powershell.exe` | PATH / System32 | `updater.cpp:249,183`; `wsmd.cpp:1421,1472,1481` | |
| macOS installer/OS image | downloaded by reims-ctl from Apple at setup | `provisioner.cpp` | Not shipped |
| Vulkan loader | `vulkan-1.dll` (dynamic) | `host_probe.cpp:236` | `wsm doctor` exit code requires Vulkan (`wsm_cli.cpp:164`) |

### 2.3 Locating the root (`paths.hpp:16-58`)
Priority: (1) env `WSM_ROOT`; (2) first line of `%LOCALAPPDATA%\WSM\root.txt` (`SHGetFolderPathA`); (3) walk up to 4 parents of the exe looking for `src\wsm-manager` or `ui`; (4) `%LOCALAPPDATA%\WSM`; (5) `C:\WSM`. `VmConfig` default member initialisers call `resolve_wsm_root()` ~8 times per construction (file I/O each time, `vm_manager.hpp:21-30`). All path buffers are `MAX_PATH` ANSI (`paths.hpp:20,28,42`): non-ANSI user names / long paths fail or mojibake (low-med; `A` APIs throughout, e.g. `CreateProcessA`, `CreateFileA`).

Other env: `WSM_QMP_SOCKET` (dev override of default QMP socket, `qmp_unix.cpp:182-186`), `REIMS_CTL_CONFIG_DIR` (set by wsmd, see 3.1), `XDG_DATA_HOME=<root>\runtime`, `XDG_CACHE_HOME=<root>\cache` (set process-wide via `SetEnvironmentVariableA` before every reims-ctl call, `runtime_host.cpp:41-42`, `wsmd.cpp:367-368`), `REIMS_VGPU_WINDOW`/`REIMS_VGPU_LOG` (legacy path only, `vm_manager.cpp:170-175`).

## 3. Execution flows

### 3.1 wsmd startup (`wsmd.cpp:534-966`)
1. `SetConsoleCtrlHandler(console_ctrl_handler)` (`:535`) - handler returns TRUE for **every** control event and just clears `g_running` (`:166-169`).
2. `initialize_child_processes()` creates the job object (`:536`; `child_processes.hpp:11-15`). Job has no `KILL_ON_JOB_CLOSE` limit, so children survive a wsmd crash by design (comment `child_processes.hpp:6-7`).
3. `WSAStartup` (`:538`). `wsm_root = resolve_wsm_root()` (`:544`).
4. Registry isolation: if `REIMS_CTL_CONFIG_DIR` unset and `should_isolate_reims_registry(root)` (true if `<root>\runtime\config\reims-ctl` exists, or no existing `wsm-default\vm.toml`), create that dir and export the env var (`:547-556`; `reims_registry.hpp:8-14`). Legacy installs keep reims-ctl's shared registry.
5. Construct, in order (`:561-580`): `VmManager vm` + `VmConfig` (`compute_recommended_guest_resources`: vCPU 2/4/6 by host threads, RAM = 1/3 of host clamped 4-12 GB, `paths.hpp:74-91`; only used by `/api/vm/cmdline` and `headless`/`reims_vgpu` flags in `/api/vm/status`), `ProvisionState`, `Provisioner`, `RuntimeHost`, `RootlessCompositor`, `ClipboardBridge`, `WasapiAudioBridge`, `SharedFolderManager`, `AppRegistry(<root>\runtime\config\apps.json)` + `load()`, `GuestBridge` (constructed, **never started**), `WindowStreamer`, `apps_mu`, `AppInstaller`, `Updater`.
6. Detached **updater thread**: sleep 3 min, then loop `updater.tick(stopped)` every 10 min where `stopped` = no QEMU pid, provisioner/installer idle, no `setup-running` marker (`:583-591`).
7. Wire compositor input callbacks to `streamer.on_*` first, fallback `guest_bridge.send_frame` (`:593-620`).
8. `compositor.start()` (pump thread, `compositor.cpp:866`); `apply_ui_scale()` AFTER start because compositor makes the process per-monitor DPI aware (`:643-650`). Scale from `runtime\config\ui-scale` (`auto` or 100-300 step 25, `:625-640`).
9. `clipboard.start`, `streamer.start()` (spawns 7 threads, `window_streamer.cpp:591-601`).
10. WebDAV share on `127.0.0.1:17422` with a 32-hex token in `runtime\config\share-token` (generated with `std::random_device`, `:662-686`); disabled by `share-off` marker. Guest reaches it through QEMU user-net **(inferred; comment `webdav_server.cpp:305`)**.
11. HKCU `Run\WSM` = `"<bin>\wsmlaunch.exe" --background` iff `runtime\config\auto-start` exists (`:688-718`); always (re)registers `.dmg/.pkg/.app` HKCU associations pointing at `wsmlaunch.exe --install "%1"` (`:716`, `shell_integration.cpp:259-279`).
12. Spawn: idle/keep-warm thread (3.4), app-sync thread (3.4), WinEvent hook thread + 400 ms poll thread that park QEMU windows off-screen (`:889-908`), session-end watcher thread (`:912-928`).
13. `audio.initialize(48000,2)`, `shared_folders.add_mapping(default -> <root>\runtime\shared)` (`:930-937`).
14. Create loopback listen socket, `SO_EXCLUSIVEADDRUSE`, non-inheritable, bind `127.0.0.1:17421`, `listen(16)`; **on bind failure `return 1`** (`:939-960`) - after the daemon has already started threads (see 8, "no single-instance guard").
15. Start tray (`:964-966`) and enter the accept loop (`:969`).

### 3.2 VM launch
**Actual path (`RuntimeHost::ensure_running`, `runtime_host.cpp:117-167`)** - triggered by `POST /api/vm/start`, `/api/apps/launch`, `/api/fs/open`, tray/idle logic, WsmManager `wake_runtime()`:
1. `status()` (`:82-101`): no `vm.toml` => `NotInstalled` (error "isn't installed"); read `<vm_dir>\qemu.pid` and accept only if that PID's image is the same file as `qemu\current\bin\qemu-system-x86_64.exe` (`pid()`, `:71-76`); QMP `query-status` on `<vm_dir>\qmp.sock` (1.5 s) -> `Starting` if unreachable, `Running` if `"running": true`, `Paused` if `"paused"`, `Stopping` if `shutdown`.
2. Refuse while `<root>\runtime\config\setup-running` exists (`:127`).
3. Running/Starting -> done. Paused -> `cont`, sleep 250 ms, if still paused check `qemu.log` tail for `WHPX: Unexpected VP exit code 4` -> `reims-ctl stop --force` + `start` (`:129-148`).
4. Off: stale `qemu.pid` is renamed `qemu.pid.stale-<tick>` (refuse if QMP answers but pid unverifiable) (`:153-161`); `apply_profile()`; `ensure_free_ssh_port()`; then `reims-ctl start wsm-default` (`:162-165`). `reims()` runs the tool hidden with stdout/stderr piped, stdin NUL, waits `INFINITE`, appends to `<root>\logs\runtime.log` (`:40-69`).
5. `apply_profile()` (`:206-245`), run once per boot, via `reims-ctl set`:
   - `--env REIMS_VGPU_WINDOW=0` once `runtime-ready.json` exists (no QEMU window);
   - `--extra-args "-vnc 127.0.0.1:15,display=gfx -set drive.disk.detect-zeroes=on -set drive.disk.l2-cache-size=32M -qmp 'unix:<vmdir>/wsm-in.sock,server=on,wait=off' -qmp 'unix:<vmdir>/wsm-cap.sock,server=on,wait=off'"` if `wsm-cap.sock`/`l2-cache-size=32M` are missing from `vm.toml` (`:230-235`);
   - profile marker `wsm-profile`: `1` -> try `--disk-controller virtio` => `2-trial`; `confirm_disk_profile(came_up)` later keeps `2` or reverts to `ahci` (`2-ahci`) (`:236-268`; wsmd decides at `wsmd.cpp:756-765` using a 12 min timeout).
6. `ensure_free_ssh_port()` (`:194-204`): if QEMU is off and the `ssh_port` in `vm.toml` is busy (`tcp_port_free` bind test), `reims-ctl set --ssh-port N` with N from `pick_free_ssh_port` (2222, then 52222-52321, then OS ephemeral) (`ssh_port.hpp:67-87`).

**Legacy path (`VmManager::build_qemu_command`, `vm_manager.cpp:27-105`)** - the "full QEMU command line as built by vm_manager". Not what actually runs (see section 0 item 1), but this is the only command line in the repo. Default values from `VmConfig` (`vm_manager.hpp:21-44`):

```
"<qemu_binary>" -name "<name>"
 -machine q35,memory-backend=ram,max-ram-below-4g=1G
 -object memory-backend-ram,id=ram,size=<ram_mb>M,share=on
 [-accel whpx]                                   # enable_whpx
 -m <ram_mb>M
 -cpu Skylake-Client-noTSX-IBRS,kvm=on,vendor=GenuineIntel,+invtsc,vmware-cpuid-freq=on,+ssse3,+sse4.2,+popcnt,+avx,+aes,+xsave,+xsaveopt,check
 -smp <vcpus>,sockets=1,cores=<vcpus>,threads=1
 -global ICH9-LPC.acpi-pci-hotplug-with-bridge-support=off
 -global ICH9-LPC.disable_s3=1
 -device pcie-root-port,bus=pcie.0,addr=0x1,slot=1,speed=16,width=32
 [-device isa-applesmc,osk="<smc_osk>"]          # default OSK = Apple's well-known "ourhardwork..." string
 -smbios type=2 -smbios type=17,speed=2666,memory_type=26
 -drive if=pflash,format=raw,readonly=on,file="<OVMF_CODE.fd>"
 -drive if=pflash,format=raw,file="<OVMF_VARS.fd>"
 -device ich9-ahci,id=sata,addr=0x2
 [-drive id=OpenCore,if=none,format=qcow2,file="<opencore.qcow2>" -device ide-hd,bus=sata.2,drive=OpenCore,bootindex=1]   # if file exists
 [-drive id=MacHDD,if=none,format=qcow2,cache.no-flush=on,file="<disk.qcow2>" -device ide-hd,bus=sata.3,drive=MacHDD,rotation_rate=1]
 enable_reims_vgpu ? -vga none -device reims-graphics-pci,id=gfx,bus=pcie.0,addr=0x4,resolution=<W>x<H>[,romfile="<rom>"]
                   : -vga std
 [-display none]                                 # headless (default true)
 -device qemu-xhci,id=xhci,addr=0x5,conditional-intr-mapping=on,p2=7,p3=7
 -device usb-kbd,bus=xhci.0 -device usb-tablet,bus=xhci.0
 -netdev user,id=net0,ipv6=off,hostfwd=tcp:127.0.0.1:4445-:4445,hostfwd=tcp:127.0.0.1:2222-:22
 -device virtio-net-pci,netdev=net0,addr=0x3
 -audiodev dsound,id=snd0 -device virtio-sound-pci,id=audio,audiodev=snd0,addr=0x7,streams=1
 -qmp tcp:127.0.0.1:4444,server=on,wait=off
 -serial file:"<log_dir>\<name>-serial.log"
```
Defaults: 6 vCPU, 5120 MB, 1920x1080, QMP 4444, agent 4445, SSH 2222 (`vm_manager.hpp:36-44`). Line refs: machine/ram `:29-32`; whpx `:34-36`; cpu/smp/globals `:39-45`; applesmc `:47-49`; pflash `:51-54`; sata+disks `:57-65`; GPU `:69-79`; xhci/HID `:86-88`; net+hostfwd `:91-94`; audio `:97-98`; QMP+serial `:101-102`.
Observed differences vs. the real runtime: real QEMU uses **unix** QMP sockets (`qmp.sock`, `wsm-in.sock`, `wsm-cap.sock`), VNC `:15`, virtio-blk by default after trial, and no 4445 hostfwd. `VmManager::start()` (CreateProcessA + 600 ms early-exit check, `:126-249`), `stop_graceful` (`system_powerdown`, `:296-315`), `save_snapshot/load_snapshot` (HMP `savevm/loadvm` over QMP, `:335-353`) are never called by wsmd. `runtime_host.hpp:8-9` documents why snapshots do not work: reims-graphics-pci registers a migration blocker.

Because `vm` is never started, `/api/vm/status` always returns `legacy_state:"stopped"` (or `not_installed`) and empty `qemu_log_tail`, and `GET /api/vm/log` is always `{"log":""}` (`wsmd.cpp:1241,1249,1259`; `qemu_log_path_` empty) - dead fields kept for UI compatibility **(inferred for UI use)**.

### 3.3 Readiness / health
- `GET /api/health` -> constant `{"status":"ok","version":"0.1.0","service":"wsmd"}` (`:1199-1200`; version string is stale vs `0.2.5`). This is what launchers poll (they just `connect()` to 17421).
- `GET /api/vm/status` (`:1231-1257`): `state` from `RuntimeHost::status()` + streamer (`desktop_ready`, `setup_active`), plus `working_set_mb`, pid, `qmp_reachable`, `guest_connected = streamer.watching()`, `open_windows`, vcpus/ram parsed from `vm.toml` (`runtime_size()`, `:523-532`; defaults 4/4096, differ from RuntimeHost's 4/5120), compositor GPU name, audio device.
- "Guest ready" is defined by the window watcher's SSH session: `desktop_ready() = watching && setup_detection_known && !setup_active` (`window_streamer.hpp:~66`), which depends on `desktop_probe_command()` returning `READY` (`runtime_desktop.hpp:33-45`: Dock and Finder running with console user `wsm`; also reports `UAU`/`LOGIN` states and kickstarts Dock/Finder).
- Setup progress: `GET /api/setup/progress` (Provisioner), `/api/stream/status`, `/api/stream/latency`.
- Guard rails: `vm_health.hpp:13-16` (`unexpected_setup_stop` for paused/internal-error/io-error/guest-panicked) used by Provisioner; wsm_core has no watchdog restarting a crashed QEMU **(inferred; nothing in wsmd/RuntimeHost auto-restarts except the WHPX VP-exit-4 case at `runtime_host.cpp:140-146`)**.

### 3.4 App launch request, idle pause/resume/reclaim

**App launch** (`POST /api/apps/launch`, body = bundle id, `wsmd.cpp:1520-1558`): `++foreground_requests`; look up in `AppRegistry`; `runtime.ensure_running()` (resumes or cold-boots, **blocks the HTTP thread** for the whole reims-ctl start); `streamer.kick()` if it was not already running/watching; `streamer.launch_app(id)` which runs over SSH `sudo -n launchctl asuser $(id -u) sudo -n -u "$(id -un)" open -b <id>` (`gui_open_command`, `runtime_desktop.hpp:46-50`) with 30 s (Xcode: 300 s + first-launch license accept) timeout. If dispatch fails, a detached thread retries every 3 s up to 60 times (`:1541-1544`). Response includes `dispatched`, `ms`, `runtime_state`, and an Xcode memory hint when RAM < 8 GB.
Triggers: `wsmlaunch.exe <bundle-id>` (Start Menu / Desktop shortcut) -> HTTP POST (3.7).

**Keep-warm / idle thread** (`wsmd.cpp:726-818`, detached, 5 s tick):
1. After 3 s, if `auto-start` marker, runtime installed, and `runtime-ready.json` exists -> `ensure_running()` (boot in background at login).
2. *Idle shutdown*: if state is `Paused`, marker `idle-shutdown` exists, and it has been paused > **7 min** (code `:744`; comment at `:739-740` says 10 min) and no installer/provisioner/setup -> `resume`, `sudo shutdown -h now` over SSH, `runtime.shutdown()` (`:741-752`).
3. *Disk profile trial*: see 3.2 step 5 (`:753-765`).
4. *Idle detection*: `runtime_idle_ready(running, desktop_ready, window_count==0, busy, quiet_ms>180000)` (`runtime_idle.hpp:7-10`) AND `runtime-ready.json` exists AND no `setup-running`, no `no-autopause`, no running ProvisionState. `busy` = installer/provisioner/app-scan/launching. Needs `idle_since` to stay set for another 3 min (`:777-779`) => pause roughly 3-6 min after last activity.
5. *Compaction* (`compact-pending` marker containing `asked`, written by `POST /api/vm/compact`): if QEMU `detect_zeroes` is on (QMP `query-block`) copy `src\wsm-guest\agent\wsm-shrink.sh` into the guest and run it (40 min timeout); then if nothing foreground happened meanwhile (`maintenance_can_shutdown`), shut macOS down, `qemu-img convert -c -m 8 -W -O qcow2 -o compression_type=zstd` -> `qemu-img check` -> atomic rename swap (`runtime_host.cpp:270-315`), write `compact-last`, `ensure_running()`. Gives up after >3 attempts (`:783-787`).
6. Otherwise `runtime.pause()` = QMP `stop` (`:815`). Resume = QMP `cont` on next `ensure_running()`.

**App sync thread** (`:823-884`, 20 s): when streamer is watching and not in setup, SSH-lists `/Applications/*.app` bundle ids, skips ids in `hidden-apps.txt`, seeds ~6 built-in Apple apps, and calls `installer.start_builtin()` for the first unknown one (one per round).

**Window parking**: QEMU's own window (reims-vgpu presenter) must stay alive but invisible; `hide_runtime_windows_once()` moves it to (-32000,-32000), adds `WS_EX_TOOLWINDOW|NOACTIVATE|TRANSPARENT` (`:266-294`, comment explains `SW_HIDE` stalls the swapchain). Triggered by a WinEvent hook (`EVENT_OBJECT_CREATE..SHOW`) plus a 400 ms poll that re-snapshots all processes each tick (`:889-908`).

### 3.5 Shutdown / crash recovery
- **`POST /api/vm/stop`** (`:1274-1279`): if watching, SSH `sudo shutdown -h now` (5 s) so macOS does not block on an invisible "unsaved document" dialog, then `RuntimeHost::shutdown()` = QMP `cont` then `reims-ctl stop wsm-default` (graceful; reims-ctl decides the timeout/force) (`runtime_host.cpp:317-324`). Tray "Stop macOS" does the same but only if provisioner idle (`wsmd.cpp:975-979`).
- **Tray Quit** (`:980-1016`): graceful macOS shutdown if not provisioning; `stop_child_processes()` (terminates job, blocks future spawns); if a QEMU pid is still alive, QMP `quit` on the verified socket (deliberately not killing by name, comment `:988-989`); posts `WM_CLOSE` to every `WsmManager.exe` window whose process image matches the sibling exe, `TerminateProcess` after 3 s; `ExitProcess(0)`.
- **Windows shutdown** (`end_session_proc`, `:504-520`): `WM_QUERYENDSESSION` -> `ShutdownBlockReasonCreate("Closing your Mac apps safely")`; `WM_ENDSESSION` -> resume if paused, SSH `sync; sudo shutdown -h now` (8 s), wait up to 45 s for the QEMU pid to vanish. `SetProcessShutdownParameters(0x3FF,0)` (`:925`).
- **Crash recovery**: stale `qemu.pid` quarantine (`runtime_host.cpp:151-161`); WHPX VP exit 4 on resume -> force-stop + start (`:140-146`); virtio disk trial rollback (3.2); `SSH port busy` relocation. A crashed QEMU is not auto-restarted; the next app launch/`/api/vm/start` starts it (`ensure_running` sees `Off`). wsmd crash: QEMU and helpers survive (no kill-on-close job limit); a new wsmd re-adopts via `qemu.pid` ("hot-swap" wording in `wsmd.cpp:988`).
- **Ctrl+C / console event path** ends the loop and runs C++ teardown (`:1644-1650`) while detached threads still reference main's locals - see 8.

### 3.6 Update flow (`updater.cpp`)
1. `Updater` ctor loads `auto-update` marker and `update-checked` timestamp (`:210-216`).
2. Triggers: wsmd's 10-min tick (`tick`, `:306-314`: check if >24 h since last; install if `available && automatic && runtime_stopped`), `POST /api/update/check` (`check_async`, worker thread, `:253-258`).
3. `check_now` (`:260-304`): HTTPS GET `https://api.github.com/repos/mxhm11cr/WSM/releases/latest` (WinHTTP, auto proxy, 10/15/30/60 s timeouts, 4 MB cap, no redirect to http, `:47-101`); hand-rolled JSON string scraping (no parser; `json_string_after` ignores escapes, `:103-115`); picks first asset named `WSM-Setup-*.exe` whose URL starts with `https://github.com/`; reads `size` and `digest: "sha256:..."` when present; `available` iff tag > `kWsmVersion` (`compare_versions`, `:191-208`) and an installer exists; detects winget management via `winget list --id mxhm11cr.WSM -e` (60 s).
4. `install` (`:316-360`; `POST /api/update/install` first shuts macOS down, `wsmd.cpp:1366-1376`): winget -> `cmd /c winget upgrade --id mxhm11cr.WSM -e --silent ... --override "/VERYSILENT /SUPPRESSMSGBOXES /NORESTART /UPGRADE=1" & start "" WsmManager.exe`; otherwise download to `%TEMP%\WSM-Update\WSM-Setup-<tag>.exe` (2 GB cap), check size, check SHA-256 **only if GitHub published a digest**, then `cmd /c ""<setup>" /VERYSILENT /SUPPRESSMSGBOXES /NORESTART /UPGRADE=1 /DIR="<install dir>" & start "" "<WsmManager.exe>""` launched with `CREATE_BREAKAWAY_FROM_JOB` so it outlives wsmd (`launch_detached`, `:169-181`). Inno Setup script: `packaging/wsm-setup.iss` (refuses if QEMU/reims-ctl files are in use, `:163-167`).
5. UI: `GET /api/update/status` (`state_json`), `POST /api/update/auto on|off`.

### 3.7 `wsmlaunch.exe` (`wsm_app_launcher.cpp`) - target of all Mac-app shortcuts
`wWinMain` (`:177-211`): no args -> message box. `--background` -> `ensure_service()` only (used by the HKCU Run key). `--install <file>` or `open <file>` -> ensure service, `POST /api/apps/install` with the UTF-8 path, show a TaskDialog with a progress bar that polls `GET /api/apps/install/status` on a timer (`:122-175`). Otherwise `argv[1]` is a bundle id: ensure service, `AllowSetForegroundWindow(ASFW_ANY)`, `POST /api/apps/launch` (60 s receive timeout), error box on `"ok":false`.
`ensure_service()` (`:39-54`): `connect()` to 127.0.0.1:17421; if refused, `CreateProcessW(<exe dir>\wsmd.exe, CREATE_NO_WINDOW|DETACHED_PROCESS)` and poll 100x100 ms. Note: bundle id is narrowed by `std::string(wid.begin(), wid.end())` (`:194`) - non-ASCII ids are mangled (low).

### 3.8 `WsmManager.exe` (`wsm_manager_launcher.cpp`)
`wWinMain` (`:161-352`): per-monitor-v2 DPI, STA COM, `ensure_wsmd_running()` (spawns `wsmd.exe`, waits <= 40x80 ms **on the UI thread**, `:113-128`), registers window class `WsmNativeManagerWindow` (also used by wsmd to parent its file dialogs, `wsmd.cpp:107,144`), Mica/dark title bar, creates the WebView2 environment with user-data `<root>\cache\webview2`, navigates to `http://127.0.0.1:17421/` if `runtime\config\runtime-ready.json` exists, else `/setup` (`--settings` adds `#settings`). Settings: devtools and context menus disabled, status bar/zoom off.
Host<->web messaging (`add_WebMessageReceived`, `:240-331`): trusts only source `http://127.0.0.1:17421/[#...]`. Message strings: `runtime-password:capabilities`, `runtime-password:get`, `runtime-password:set:<password>`; replies posted as JSON `{"type":"runtimePassword","action":...,"ok":...,"password"|"message":...}` (`send_password_result`, `:58-64`). Password work runs on detached threads and returns via `PostMessage(WM_APP+42)` (`:34,132-137,262-274,294-304`), guarded by an atomic busy flag. Dropped files: `AdditionalObjects` -> `ICoreWebView2File::get_Path` -> `{"installPath":"..."}` back to the page (works for any source, not only the trusted origin, `:308-328`). No single-instance mutex: a second WsmManager opens a second window.

### 3.9 CLI: `wsm.exe` subcommands (`wsm_cli.cpp:35-360`)
All run in-process; **none contacts wsmd**. `argc<2` prints usage, exit 0; unknown command prints usage, exit 1.

| Subcommand | Listed in usage | What it does |
|---|---|---|
| `doctor` | yes | `probe_host_system` -> JSON; exit 0 only if WHPX partition verified **and** Vulkan supported (`:161-165`) |
| `vm-cmd` | yes | prints legacy `VmManager::build_qemu_command(default VmConfig)` (`:167-172`) |
| `inspect <path>` | yes | `inspect_macos_app` -> name/id/version/min macOS/arch/exec path |
| `apps` | yes | loads registry, prints `apps.json` content |
| `import <path>` | yes | register app, convert icon, create Start Menu/Desktop shortcuts |
| `open <path>` | yes | same as `import` (Explorer double-click handler, per comment) |
| `launch <bundle_id>` | yes | **Not implemented** (no branch; falls through to usage, exit 1) |
| `register-shell` | yes | writes HKCU associations pointing at `<root>\build\native\bin\wsm.exe --install "%1"`, but `wsm.exe` has no `--install` handler (bug/stale; wsmd uses `wsmlaunch.exe` instead) |
| `bench` | yes | compositor present benchmark 1080p full/dirty |
| `compositor-verify` | yes | opens a test DirectComposition window |
| `audio-verify` | yes | WASAPI init + 480-frame silence |
| `snap-manager <out.bmp>` | no | screenshot of the `WsmNativeManagerWindow` |
| `qmp <json>...` | no | send raw QMP commands to default socket (`WSM_QMP_SOCKET` override) |
| `qmp-reset-hold <combo> <sec>` | no | `system_reset` then repeated `send-key` (OpenCore Recovery hotkey) |
| `relink-shortcuts` | no | recreate all app shortcuts; delete empty `Programs\WSM Apps` |
| `hide-runtime-windows` | no | parks QEMU windows (duplicate of wsmd code `:266-294`) |
| `qmp-status` | no | QMP `query-status` |
| `qmp-type <text>` | no | Ctrl+C then types ASCII via QMP key events |
| `qmp-dump <out.bmp>` | no | QMP `screendump` ppm -> BMP |

No argument parsing library, no `--help`, no machine-readable exit codes beyond 0/1, version string `v0.1.0` (`:20`).

## 4. IPC inventory

| Channel | Endpoint | Client -> Server | Format / auth | Where |
|---|---|---|---|---|
| **wsmd HTTP API** | `127.0.0.1:17421` TCP | WsmManager (WebView2 page), wsmlaunch, WsmManager `wake_runtime` -> wsmd | HTTP/1.1, one request per connection (`Connection: close`), JSON or text/plain bodies, bodies are ad-hoc: raw text (bundle id, path, `on`/`off`, `"x,y"`), `"<cpus> <mib>"`, `"<vm> <port>"`, `"<bus> <addr> <product> [vendor]"`. **No auth**, `ACAO: *` | `wsmd.cpp:171-183,939-962` |
| Static UI | same port: `/`, `/setup`, `/ui/*` | WebView2 -> wsmd | file read from `ui_dir` | `:1043-1050,1167-1198` |
| WebDAV share | `127.0.0.1:17422` | macOS guest (via QEMU user-net) -> wsmd | token as first URL path segment (32 hex) | `:678`, `webdav_server.cpp:291,306,338` |
| QMP (control socket) | AF_UNIX `<vm_dir>\qmp.sock` (owned by reims-ctl) | wsmd/CLI -> QEMU | JSON lines; greeting, `qmp_capabilities`, then command; one-shot connection per command (`QmpUnixClient`); returns true iff a `"return"` line arrives | `qmp_unix.cpp:20-113,190-194` |
| QMP (WSM input/capture) | AF_UNIX `wsm-in.sock`, `wsm-cap.sock` (added via `-qmp` extra args) | `QmpSession` in WindowStreamer -> QEMU | persistent connection, reconnect once, then fallback to `qmp.sock` | `qmp_unix.cpp:401-493`, `runtime_host.cpp:230-235` |
| QMP commands used (this subsystem) | | | `query-status`, `stop`, `cont`, `quit`, `query-block`, `screendump` (device `gfx`, ppm), `input-send-event` (abs/btn/key), `send-key`, `system_reset`, `device_add usb-host` / `device_del`, legacy `system_powerdown`, `human-monitor-command savevm/loadvm` | `runtime_host.cpp`, `wsmd.cpp:1087-1102,1433-1457`, `wsm_cli.cpp`, `vm_manager.cpp` |
| VNC | `127.0.0.1:5915` (`-vnc 127.0.0.1:15`) | WindowStreamer -> QEMU | RFB, **no password** | `window_streamer.hpp:~120`, `runtime_host.cpp:232` |
| SSH | `wsm@127.0.0.1:<ssh_port>` (default 2222; read from `vm.toml` `ssh_port`, `ssh_port.hpp:25-43`) | wsmd/WsmManager spawn `ssh.exe`/`scp.exe` -> macOS sshd (QEMU `hostfwd`) | key `<root>\runtime\config\guest\id_ed25519` (ACL-locked, else per-install copy in `%LOCALAPPDATA%\WSM\ssh\<fnv1a>\`, `ssh_private_key.hpp:65-89`); options `-o IdentitiesOnly=yes BatchMode=yes StrictHostKeyChecking=no UserKnownHostsFile=NUL ConnectTimeout=8..10` (`runtime_password.cpp:39-41`, `window_streamer.cpp:251-255`) | |
| Child processes | stdout pipes | wsmd -> reims-ctl / PowerShell / qemu-img | text; progress inferred by substring match on log lines (`ProvisionState::append_log`, `wsmd.cpp:323-345`) | |
| reims-ctl CLI | `<root>\cache\cargo\bin\reims-ctl.exe <verb>` | RuntimeHost/Provisioner | verbs seen: `start`, `stop [--force]`, `set --cpus --memory --ssh-port --network --audio --disk-controller --env --extra-args`, `create ... --macos tahoe`, `eject`, `delete --yes` | `runtime_host.cpp`, `provisioner.cpp:464-501` |
| Window messages | `WsmNativeManagerWindow` (found by title-less class lookup by wsmd for dialog owner and Quit); `WM_APP+42` WsmManager password result; `WM_APP+1` tray callback (class `WSM.Runtime.Tray`); `WsmSessionWatcher` hidden window gets `WM_QUERYENDSESSION/ENDSESSION`; `WM_CLOSE` posted to WsmManager windows on Quit | | in-process or loopback of the same user | `wsmd.cpp:107,144,504-520,912-928,1005`; `tray_icon.hpp:27,46` |
| WebView2 web messages | page <-> `WsmManager` | string / JSON as in 3.8 | origin check on source URL | `wsm_manager_launcher.cpp:247-306` |
| Marker files as signals | in `<root>\runtime\config\`: `setup-running` (setup in progress; blocks start/resize/USB), `runtime-ready.json`, `auto-start`, `idle-shutdown`, `no-autopause`, `compact-pending`, `share-off`, `auto-update`, `ui-scale` | many | existence/line content | see section 6 |
| Registry | `HKCU\Software\Microsoft\Windows\CurrentVersion\Run\WSM`; `HKCU\Software\Classes\.dmg|.pkg|.app` + `WSM.MacDiskImage|MacPackage|MacAppBundle` | wsmd writes | REG_SZ | `wsmd.cpp:689-708`, `shell_integration.cpp:259-279` |
| Env vars | `XDG_DATA_HOME`, `XDG_CACHE_HOME`, `REIMS_CTL_CONFIG_DIR`, `WSM_ROOT`, `WSM_QMP_SOCKET`, `REIMS_VGPU_*` | | inherited by reims-ctl children | |
| Legacy (unused) | TCP `127.0.0.1:4444` QMP, `:4445` guest agent (`GuestBridge::io_loop`), QEMU `-serial file:` | | | `vm_manager.cpp:91-102`, `wsmd.cpp:656` |

### 4.1 wsmd HTTP routes (all in `wsmd.cpp`, line = start of branch)
Setup/provision: `GET /api/setup/plan` 1111, `POST /api/setup/storage` 1129 (folder dialog), `GET /api/setup/progress` 1142, `POST /api/setup/begin` 1144, `POST /api/setup/repair` 1150, `GET /api/setup/frame` 1431 (QMP screendump as BMP), `POST /api/setup/click` 1442, `POST /api/setup/key` 1453, `GET /api/setup/telemetry` 1458, `GET /api/provision/status` 1413, `POST /api/provision/start` 1415 (410 Gone), `/delete` 1419, `/stop` 1475, `/deploy-agent` 1478, `POST /api/template/save` 1470.
Runtime: `GET /api/health` 1199, `GET /api/vm/status` 1231, `GET /api/vm/log` 1258, `POST /api/vm/start` 1260, `/sleep` 1270, `/stop` 1274, `/compact` 1377, `GET /api/vm/cmdline` 1381, `GET /api/system` 1228, `GET /api/system/storage` 1213.
Settings: `/api/settings/auto-start` 1280/1282, `/ui-scale` 1295/1299, `/idle-shutdown` 1311/1317, `/resources` 1324/1338 (`reims-ctl set --cpus/--memory`; limits 2..min(16,host) cores, 4 GB..max(...) RAM), `GET|POST /api/share` 1201/1204.
Apps: `GET /api/apps` 1505, `/api/apps/icon?id=` 1183, `POST /api/apps/import` 1507, `/launch` 1520, `/remove` 1559, `/install` 1583, `/add-builtin` 1589, `GET /api/apps/install/status` 1597, `POST /api/fs/open` 1484, `POST /api/dialog/pick-app` 1498.
Update: `GET /api/update/status` 1357, `POST /check` 1359, `/auto` 1362, `/install` 1366.
Diagnostics/dev: `POST /api/diagnostics/export` 1190 (writes redacted report + setup-failure BMPs to Desktop/logs/%TEMP%, `export_diagnostics`, `:208-263`), `GET /api/stream/status|latency|windows`, `POST /api/stream/key|dump` 1599-1620, `GET /api/windows` 1621, `POST /api/compositor/test-window|close-test` 1390-1412, `GET|POST /api/usb/devices|attach|detach` 1051 (QMP `device_add usb-host` on `xhci.0`, Apple vendor 0x05ac by default).

## 5. Threading model

| # | Thread | Created at | Role | Sync / shared state |
|---|---|---|---|---|
| 1 | **main / HTTP loop** | `main` | tray-action dispatch, `select` 250 ms, accept, **parse+handle+reply inline**, one client at a time (`wsmd.cpp:969-1642`) | `apps_mu` taken for the whole request (`:1035`), then `api_mutex` (`:1039`, redundant: only this thread takes it) |
| 2 | Compositor pump (UI) | `compositor.cpp:866` | DirectComposition windows + message loop; invokes `InputCallbacks` (to `streamer.on_*`) | internal to compositor (sibling scope) |
| 3 | Clipboard thread | `services.cpp:86` | clipboard listener window | internal |
| 4 | WindowStreamer x7 | `window_streamer.cpp:591-601` | watch (SSH+JXA window list), capture, menubar, dump, vnc, input, setup-assistant | `mu_`, `frame_mu_`, `fb_mu_`, `cap_mu_`, `in_mu_`, `dump_mu_`, `sh_mu_`, `held_mu_`, `share_mu_`, `recent_mu_`, `clip_mu_`, many atomics (sibling scope) |
| 5 | Updater tick thread (detached) | `wsmd.cpp:583-591` | sleep 3 min, then `tick()` every 10 min; may block in `install()` (HTTPS download up to 2 GB) | `Updater::mu_` |
| 5b | Updater worker | `updater.cpp:257` | `check_now`, joined on next `check_async`/dtor | `busy_` atomic, `mu_` |
| 6 | Idle/keep-warm (detached) | `wsmd.cpp:726` | 3.4 | reads atomics (`foreground_requests`, `app_scan_busy`), `provision.mutex` briefly (`:776`), calls `runtime.*` (`RuntimeHost::mu_`), `streamer.quick` (`sh_mu_`) |
| 7 | App-sync (detached) | `:823` | 3.4 | `apps_mu` when reading the registry, `app_scan_busy` |
| 8 | WinEvent hook + message loop (detached) | `:889` | parks QEMU windows | none |
| 9 | Poll-hide thread (detached) | `:908` | 400 ms `Toolhelp` snapshot + `EnumWindows` forever | none |
| 10 | Session watcher (detached) | `:912` | hidden window, shutdown handling (blocks up to ~55 s inside `WM_ENDSESSION`) | global `g_end_hook` raw pointer set from this thread (`:502,914`) |
| 11 | TrayIcon | `tray_icon.hpp:15` | message loop for tray; posts action into `std::atomic<int> tray_request` (`wsmd.cpp:964-966`); only the latest unprocessed action is kept | atomic |
| 12 | ProvisionState pump (detached, per `start_command`) | `wsmd.cpp:390` | reads child stdout, updates progress, waits for exit | `ProvisionState::mutex`; `this` captured, lifetime = process |
| 13 | STA dialog threads | `wsmd.cpp:104,138` | `GetOpenFileNameW` / `IFileOpenDialog` | **joined immediately on the HTTP thread** (modal wait) |
| 14 | Ad-hoc detached threads in handlers | `:1492` (wait <=60 s for guest then reveal drives), `:1541` (launch retry <=180 s), `:1570` (`pkill; sudo rm -rf` of removed app) | | capture `&streamer` by reference |
| 15 | `on_sta` helper | `shell_integration.cpp:198-206` | shell link creation on a fresh STA thread, joined | |
| 16 | Installer worker | `app_installer.cpp:167,184` | one job at a time | `mu_`, uses `registry_mu_` (= `apps_mu`) (`:338`) |
| 17 | Provisioner worker | `provisioner.cpp:1364,1416` | setup/repair | `SetupLock` marker file; dtor detaches worker (`:86`) |
| 18 | WebDAV acceptor + per-client detached threads | `webdav_server.cpp:313,329` | | `clients_` atomic |
| 19 | WsmManager password threads (detached) | `wsm_manager_launcher.cpp:262,294` | SSH password ops | `g_password_busy` atomic, result via `PostMessage` (heap-allocated, freed in handler) |

Lock ordering / blocking observations:
- Only one nested pair is visible in wsmd: `apps_mu` -> `api_mutex` on the HTTP thread. `RuntimeHost::mu_` is a plain mutex and `ensure_running` holds it across a **blocking reims-ctl start** (`runtime_host.cpp:150-165`); `pause/resume/shutdown/set_resources/compact` use the same mutex, so a pause request blocks while a start is in flight. `status()` takes no lock and does a QMP round trip (1.5 s timeout) each call - polled by UI and the idle thread.
- `confirm_disk_profile` releases `mu_` before calling `ensure_running` (`:259-267`), avoiding self-deadlock. `ensure_running`'s Paused branch calls `resume()` (locks and releases) before re-locking (`:130,144`): safe.
- **HTTP thread blocking calls** (every other API request stalls, including `/api/health`, tray actions and shortcut launches): `ensure_running` (reims start; `WaitForSingleObject(INFINITE)` with no timeout, `runtime_host.cpp:63`), `shutdown` (reims stop), `streamer.quick(...)` up to 5-8 s, folder/file dialogs (until user closes them, `wsmd.cpp:126,161`), `updater.install` (download), `export_diagnostics`, `Sleep(120)` in `/api/compositor/test-window`, shell-link creation joins, `ResumeThread` etc.
- `read_full_http_request` sets a 2 s `SO_RCVTIMEO` per `recv` (`:66-67`), so a client trickling bytes can hold the single thread for a long time (cap is 256 KB, `:74`).
- `PostMessage` to WsmManager window is the only cross-thread UI marshalling; wsmd's own UI-ish work is in dedicated threads with their own loops. WsmManager UI thread blocks up to 3.2 s in `ensure_wsmd_running` at startup only.
- Possible data race: `ProvisionState::proc` is read/terminated under mutex (ok); `static` locals in the idle thread (`trial_since`, `compact_tries`) are single-thread; `static std::string usb_vm_pid` / `attached_usb` live in the HTTP handler (single thread, ok).
- Detached threads capture `[&]` references to `main` locals (`runtime`, `streamer`, `installer`, `provisioner`, `updater`, `apps`): safe only because normal exit goes through `ExitProcess` (Quit) or process death. The `return 1` after a failed bind (`:957-959`) and the normal fall-through at the end of `main` destroy those objects while detached threads run (UB).

## 6. Persistent state

All under the WSM root unless noted (`root` = `resolve_wsm_root()`).

| Path | Writer | Content |
|---|---|---|
| `%LOCALAPPDATA%\WSM\root.txt` | `save_wsm_root` (`paths.hpp:60-70`) | chosen root, single line |
| `%LOCALAPPDATA%\WSM\ssh\<fnv1a>\id_ed25519` | `ssh_private_key.hpp:78-88` | ACL-restricted copy of key when root drive cannot enforce ACLs |
| `HKCU\...\CurrentVersion\Run\WSM` | wsmd | `"<bin>\wsmlaunch.exe" --background` (only deleted when value matches exactly, `wsmd.cpp:701-704`) |
| `HKCU\Software\Classes\...` | wsmd/CLI | file associations |
| `<root>\runtime\config\apps.json` | AppRegistry | registered apps (sibling doc) |
| `<root>\runtime\config\{auto-start,auto-update,idle-shutdown,no-autopause,share-off,setup-running,runtime-ready.json,compact-pending,compact-last,update-checked,ui-scale,share-token,hidden-apps.txt,storage-path.txt,license-acceptance.json,recent-apps.txt}` | wsmd/Updater/Provisioner/Storage | markers or one-liners; formats: presence flag, `on`/`off`, integer, 32-hex token, unix seconds, ids one per line |
| `<root>\runtime\config\guest\{id_ed25519,id_ed25519.pub,password,password.pending}` | Provisioner / `runtime_password.cpp:15-17,140-148,179` | SSH key; **macOS account password in plaintext**; two-phase change: create `password.pending` with `CREATE_NEW`, run guest script, `MoveFileEx(REPLACE_EXISTING|WRITE_THROUGH)` to `password` |
| `<root>\runtime\config\reims-ctl\` | wsmd (isolated reims-ctl registry) | reims-ctl state (format owned by reims-ctl) |
| `<root>\runtime\reims-ctl\vms\wsm-default\` | reims-ctl + RuntimeHost | `vm.toml` (keys read: `cpus`, `memory_mib`, `ssh_port`, `REIMS_VGPU_WINDOW = "0"`, extra args), `disk.qcow2`, `opencore.qcow2`, `OVMF_VARS.fd`, `qemu.pid`, `qemu.log`, `qmp.sock`, `wsm-in.sock`, `wsm-cap.sock`, `wsm-profile` (`1`/`2-trial`/`2`/`2-ahci`), `disk.compact.qcow2`/`disk.old.qcow2` transient |
| `<root>\runtime\reims-ctl\{vms,installers}` and `<root>\cache\tmp` | `select_runtime_storage` | NTFS junctions to `<chosen>\WSM-Runtime\{vms,installers,tmp}`; requires >= ~59.7 GB free; only before any VM exists; target must be empty and local (`runtime_storage.cpp:249-290`) |
| `<root>\runtime\apps\icons\<id>.ico|.png`, `<root>\runtime\templates\macos-base.qcow2` + `OVMF_VARS.fd` | wsmd | icons; saved base image |
| `<root>\runtime\shared` | SharedFolderManager default mapping | |
| `<root>\logs\runtime.log` (appended, never rotated, `runtime_host.cpp:66`), `provision.log`, `wsm-default-qemu.log`, `wsm-default-serial.log`, `installer-error-screen.ppm` etc. | | |
| `<root>\cache\webview2\` | WebView2 user data | |
| `<root>\cache\tmp\wsm_setup_frame.ppm`, `frame-<id>.bmp`, `cli_screendump.ppm` | | |
| `%TEMP%\WSM-Update\WSM-Setup-<ver>.exe` | Updater | downloaded installer (not deleted after launch) |
| `%TEMP%\wsm_stream_frame.ppm` | WindowStreamer | per-frame screendump (deliberately on system drive) |
| `%USERPROFILE%\Desktop\WSM-diagnostics-<ts>.txt` (+ `.bmp`) | `/api/diagnostics/export` | username/profile path redacted by substring replace (`wsmd.cpp:212-218`) |
| Start Menu `Programs\<App>.lnk`, Desktop `<App>.lnk` | shell_integration | `wsmlaunch.exe "<bundle-id>"`, collision variants ` (macOS)`, ` (macOS N)` up to 100 |

## 7. Tests & CI

CI (`.github/workflows/ci.yml`): single job on `windows-2022`, 20 min timeout, `contents: read`, concurrency-cancelled. Steps: checkout (pinned SHA) -> download pinned WebView2 NuGet into `third_party/webview2` -> `cmake -G "Visual Studio 17 2022" -A x64` -> `cmake --build --config Release --parallel` -> `ctest -R "^(wsm_app_sync_tests|wsm_child_process_tests|wsm_qmp_input_tests|wsm_qmp_inheritance_tests|wsm_runtime_storage_tests)$"` -> check that licence/notice files exist. CI comment: it does not boot macOS or validate hardware (`ci.yml:46-48`). No lint, no static analysis, no sanitizers, no packaging build, no release workflow in the clone.

| Test exe (`tests/`) | In CI | Covers | Needs |
|---|---|---|---|
| `wsm_core_tests` | **no** | proto header validate; **asserts real WHPX + Vulkan GPU**; SharedFolderManager (blocks `C:\` root and `..`); Mach-O arch; `vk_to_mac_keycode`; compositor window present; icns->ico. Hard-codes `F:\WSM\cache\tmp\...` paths (`wsm_core_tests.cpp:72-73,179`) | hardware, F: drive |
| `wsm_app_sync_tests` (links `runtime_password.cpp` too; fixture `tests/fixtures/setup_assistant/*.ppm`) | yes | pure logic: guest probes, input batching/cadence, `gui_open_command` quoting, `compare_versions`, `pick_free_ssh_port`, desktop elapsed parsing, idle/maintenance predicates, wheel handling, setup-assistant screenshot classification, password reconcile/change via injected runner | none |
| `wsm_qmp_input_tests` | yes | QMP client input building against a fake AF_UNIX server | none |
| `wsm_qmp_inheritance_tests` | yes | sockets are non-inheritable so SSH children do not hold QEMU's single-client monitor | none |
| `wsm_child_process_tests` | yes | job-object ownership, unrelated process survives, relaunch blocked after stop | none |
| `wsm_runtime_storage_tests` | yes | junction creation, refusing non-empty/unsafe targets; optionally cross-volume on D:/E: when >= 59.7 GB | writes to cwd |
| `wsm_fullscreen_tests` | **no** | compositor viewport/fullscreen/menu placement | interactive desktop + GPU |
| `wsm_recovery_script_tests` + `wsm-stage-installer-tests.sh` | **no** (only if `toolchains/msys64/usr/bin/bash` exists, `tests/CMakeLists.txt:31-42`) | recovery-script transfer quoting; guest installer script with mocked `stat/df/installer` | MSYS2 bash |

Not tested anywhere: wsmd HTTP routing/parsing (`url_decode`, `read_full_http_request`), `RuntimeHost` state machine and reims-ctl interaction, `Updater` (only `compare_versions`), `VmManager`, shell-link creation (hooks exist for dir injection, `shell_integration.cpp:210-230`), tray, session-end logic, `host_probe`, WebDAV, and every real-VM path. Tests are plain `main()` programs with ad-hoc `CHECK` macros; no framework.

## 8. Technical debt and risks (concrete)

Severity: H high, M medium, L low.

| Sev | Where | Issue |
|---|---|---|
| **H** | `wsmd.cpp:171-183,939-962` | Unauthenticated loopback control API with `Access-Control-Allow-Origin: *` and no Origin/Host/CSRF check. Any web page in the user's browser can issue simple cross-origin POSTs (text/plain bodies need no preflight) to `/api/vm/stop`, `/api/apps/launch`, `/api/apps/install` (arbitrary Windows path is copied into the guest and installed), `/api/update/install`, `/api/settings/*`, and **read** responses (`/api/apps`, `/api/system`, `/api/vm/cmdline`) because of ACAO `*`. DNS-rebinding also works (no Host check). WSMac must add a token/Host+Origin check before exposing any exec endpoint. |
| **H** | `wsmd.cpp:185-193` | `url_decode` uses `std::stoi(s.substr(i+1,2),nullptr,16)` with no validation/try-catch; `GET /api/apps/icon?id=%zz` throws `std::invalid_argument` out of `main` -> `std::terminate` (remote crash, killing the whole daemon incl. streamer). No exception handler anywhere in the request loop. |
| **H** | `wsmd.cpp:1478-1483` | `POST /api/provision/deploy-agent` splices the raw request body into a PowerShell command line (`-GuestUser "<body>"`) -> argument injection; `scripts/provision-guest.ps1:20-21` then passes it into `ssh ... "${GuestUser}@127.0.0.1"` (option-injection class, e.g. `-oProxyCommand=`). Script also hard-codes `F:\WSM` (`provision-guest.ps1:15,20-23`) so it likely only works on the author's machine **(inferred)**. Dead/legacy; remove. |
| **H** | single-threaded blocking loop (`wsmd.cpp:969-1642`, `runtime_host.cpp:63`) | One long call (reims-ctl `start` with `INFINITE` wait and no timeout, file dialog, 2 GB update download, SSH shutdown) freezes `/api/health`, tray actions, shortcut launches, and wsmlaunch (its `post()` has a 60 s recv timeout, `wsm_app_launcher.cpp:59`). A hung reims-ctl hangs wsmd permanently. A slow-loris client can also hold the loop (`:66-67`). |
| **H** (for WSMac) | `updater.cpp:21-22`, `updater.hpp:4` | Hard-coded upstream release feed + winget id. Fork would auto-update to upstream WSM (automatic mode installs silently when macOS is stopped, `:310-313`). Also the installer path integrity: SHA-256 only if GitHub publishes a digest (`:340-343`), no Authenticode check, file left in `%TEMP%` (user-writable). |
| M | `wsmd.cpp:939-960` | No single-instance guard (no mutex/named object). A second wsmd registers shell associations, may call `ensure_running`, starts streamer/SSH watchers and hide threads, and only then fails to bind 17421 and `return 1`s (UB with detached threads). Launchers avoid it by probing the port first, but races exist (WsmManager and wsmlaunch both `ensure_service`). |
| M | `runtime_password.cpp:66`, `provisioner` | macOS account password stored plaintext in `runtime\config\guest\password`; guest user `wsm` has passwordless sudo (`runtime_password.cpp:152`, `window_streamer.cpp` uses `sudo -n`); password also sent through SSH base64 in script bodies. Any local process of the same user can read it; path may be on a non-NTFS-ACL drive (only the SSH key gets ACL hardening). |
| M | `runtime_password.cpp:40`, `window_streamer.cpp:253` | `StrictHostKeyChecking=no` + `UserKnownHostsFile=NUL` against a loopback forward. If another local process owns the forwarded port (WSM tries to avoid this with `ensure_free_ssh_port`), commands containing the password/script run on the impostor. |
| M | `runtime_host.cpp:232` | VNC on `127.0.0.1:5915` without a password; any local process/user (multi-user hosts, other apps) can view and drive the macOS screen. |
| M | `wsmd.cpp:166-169,1644-1650` | Console control handler returns TRUE for every event and just unblocks `main`, which then destroys locals referenced by detached threads (idle, app-sync, updater) and by `Provisioner`'s detached worker. Only the tray Quit path (`ExitProcess`) is clean. |
| M | `runtime_host.cpp:40-69` | `reims()` passes arguments by string concatenation (`"\"" + reims_ctl_ + "\" " + args`); callers pass `vm_` (validated alnum/-/_ only in `/api/setup/repair`, `wsmd.cpp:1162-1164`) and numbers. Output only written to `logs\runtime.log` if `<root>\logs` exists (no `create_directories`), silent otherwise. Also inherited pipe: if reims-ctl lets QEMU inherit stdout, `ReadFile` loop would not return until QEMU exits **(inferred; apparently not the case in practice)**. |
| M | `wsmd.cpp:1087-1108` | USB attach: validates numeric tuples, ok. But `/api/usb/*` parsing uses `>>` on bodies and is unrate-limited; `device_add usb-host` of arbitrary host devices (vendor default 0x05ac but any vendor allowed if provided, `:1073-1078`) - Windows-side WinUSB driver replacement is implied by the error text. |
| M | `wsmd.cpp:908` + 889-907 | 400 ms loop doing a full process snapshot + `EnumWindows` forever, in addition to the event hook: constant background CPU/handle churn; wakes machine from idle states. |
| M | `wsm_cli.cpp:28,237-245` | `wsm launch` advertised but unimplemented; `wsm register-shell` writes `wsm.exe --install "%1"` which `wsm.exe` cannot handle, to `<root>\build\native\bin\wsm.exe` (stale layout). |
| M | `wsmd.cpp:1623-1631` | `/api/windows` emits `wins[i].title` into JSON **without escaping** (other fields use `json_escape_str`) -> invalid JSON / injection if a guest window title contains `"`. |
| M | `qmp_unix.cpp:47,443` | `sun_path` is 108 bytes; `qmp.sock` paths under a deep root (`<root>\runtime\reims-ctl\vms\wsm-default\wsm-cap.sock`) fail silently (`return false`) - QMP appears "unreachable" with a long storage root. |
| M | `updater.cpp:285-290,351` | JSON scraped by substring search; tag (`next.latest`) from the network is concatenated into a `cmd /c` line and a file name (`:336,351`). Trusted-feed assumption; unvalidated tag chars (`"`, `&`) would break out. |
| L | `wsmd.cpp:1200` | Health reports version `0.1.0` (code `0.2.5`; `CMakeLists.txt:2` project 0.1.0; CLI banner `v0.1.0`); four places drift. |
| L | `wsmd.cpp:739-744` | Comment says idle shutdown after 10 min; code uses 7 min paused. |
| L | `wsmd.cpp:1167-1180` | `/ui/` static handler rejects `..` and `\` only; `ui_dir + "\\" + name` accepts `/` subpaths and `:` forms (NTFS stream / drive-relative oddities) **(inferred, likely harmless)**. |
| L | `wsmd.cpp:1368-1371` | `/api/update/install` shuts macOS down before verifying that an update is available (`updater.install` then returns "up to date"), so a stray click stops the runtime. |
| L | `wsmd.cpp:1481`, `scripts/*.ps1` | Hard-coded `F:\WSM` developer paths in scripts and tests (`wsm_core_tests.cpp:72`). |
| L | duplicated logic | window-parking code duplicated in `wsm_cli.cpp:128-159` and `wsmd.cpp:266-294` (CLI version lacks the "already parked" guard); VM-dir path strings (`...\\runtime\\reims-ctl\\vms\\wsm-default`) hand-built in at least 8 places (`wsmd.cpp:231,443,1056,1091,1216,1461`, `provisioner.cpp:77,1360,1374`, `runtime_host.cpp:36`); `vm.toml` parsed ad hoc three ways (`runtime_size`, `RuntimeHost::resources`, `runtime_ssh_port`) with different defaults. |
| L | `wsmd.cpp` size | `main` is ~1100 lines with the router as one `if/else if` chain of ~70 branches and ~40 inline lambdas; no handler table. |
| L | Dead/legacy | `VmManager` (start/stop/snapshot/TCP QMP, ports 4444/4445), `/api/vm/log`, `legacy_state`/`qemu_log_tail` in status, `/api/provision/*`, `/api/template/save`, `GuestBridge` (constructed, unused) and the `wsm-guest-agent` .m sources, `/api/compositor/test-window`. |
| L | Win10 compat | AF_UNIX (1803+), high-resolution waitable timer (1803+, `qmp_unix.cpp:274`), `GetDpiForSystem` (1607+), DWM Win11 attributes set unconditionally, QEMU patched for WHPX on Win10 (`packaging/patches/qemu-whpx-win10-*.patch`), `WinHvPlatform.lib` hard link (see 1.1). |
| L | `child_processes.hpp:8-10` | `inline` mutable globals in a header (`children_job`, `children_closing`) - one definition per program via C++17 inline variables, but `wsm.exe`/tests linking `wsm-appman` each get their own; the job is only created by wsmd. |

## 9. WSMac extension points (short)

- **New `wsmac` CLI binary**: do not extend `wsm.exe` (no wsmd client, no arg parsing). Make a new exe (or rework `wsm_cli.cpp`) that is an HTTP client of wsmd, reusing the `ensure_service()` + `post()/get()` helpers from `wsm_app_launcher.cpp:30-104` (copy into a shared header; they are currently duplicated in `wsm_manager_launcher.cpp:66-128`). `wsmac --status` -> `GET /api/vm/status` (already returns state, pid, uptime, qmp_reachable, guest_connected, open_windows, vcpus, ram); `--shutdown` -> `POST /api/vm/stop` (graceful: SSH shutdown then reims stop); also `POST /api/vm/start|sleep`.
- **`wsmac <cmd>` with pipes and exit codes**: add `POST /api/exec` in `wsmd.cpp` routing to `WindowStreamer::guest_exec(command, &out, timeout, on_line)` (`window_streamer.hpp`, impl `window_streamer.cpp:257-299`). Facts to design around: it spawns `ssh.exe` per call (~1 s connect), runs via `quote_arg(command)`, **stdin is closed immediately** (`CloseHandle(p.in_w)`, `:274`) and **stdout and stderr are merged** into one pipe (`spawn` sets both std handles, `:209-210`). A WSL-style interactive/streaming/exit-code-faithful exec needs either a new streaming transport (HTTP chunked / local named pipe) plus a `spawn` variant with separate stderr and stdin forwarding, or a direct `ssh.exe` passthrough from the CLI process (reuse `ssh_tool_command()`, `ssh_private_key_path()`, `runtime_ssh_port()` from `ssh_tools.hpp`/`ssh_private_key.hpp`/`ssh_port.hpp`, all header-only and usable without wsmd; this is how `runtime_password.cpp:29-59` already pipes a script on stdin with 60 s timeout and returns the exit code). `WindowStreamer::quick()` (`:343-...`) is the persistent-zsh fast path but serialises on `sh_mu_` and is for short commands; do not use it for user commands. Ensure the runtime is awake first (`RuntimeHost::ensure_running`, which resumes `Paused`). Count CLI use as activity (`last_activity_ms_`) so the idle thread does not pause mid-command (`guest_exec` already updates it, `:259-260`).
- **Port forwarding**: reims-ctl creates the user-net netdev, so `hostfwd` is not editable from this repo; use QMP via `RuntimeHost::qmp()` / `QmpUnixClient` (`runtime_host.cpp:78`, `qmp_unix.cpp:190`) with HMP: `{"execute":"human-monitor-command","arguments":{"command-line":"hostfwd_add net0 tcp:127.0.0.1:<host>-:<guest>"}}` and `hostfwd_remove` (the netdev id `net0` is only confirmed for the legacy command line, `vm_manager.cpp:91`; verify the id reims-ctl uses **(inferred)**). Forwards are lost on QEMU restart, so persist rules in a config file and replay after `ensure_running`/boot in the idle/keep-warm thread (`wsmd.cpp:726`) or after `reims-ctl start` in `RuntimeHost::ensure_running` (`runtime_host.cpp:165`). For persistent rules, `reims-ctl set --extra-args` is already the mechanism WSM uses (`apply_profile`, `:230-235`), but it overwrites the extra-args string, so any new args must be merged into that single string.
- **Config files**: follow the existing marker-file pattern in `<root>\runtime\config\` (see section 6) or add one `wsmac.toml`/JSON there; root resolution via `resolve_wsm_root()` already supports `WSM_ROOT` and `root.txt` (rename the `%LOCALAPPDATA%\WSM` folder, env var and `root.txt` for the fork to avoid colliding with an installed upstream WSM; also the Run key name `WSM`, `WsmNativeManagerWindow` class, tray class, port 17421/17422, HKCU ProgIDs, AUMIDs `WSM.App.*`, `mxhm11cr.WSM`).
- **Lifecycle hooks**: `RuntimeHost` is the right seam for `start/stop/status` (wrap or call it from new routes); policy lives in the idle thread (`wsmd.cpp:726-818`) - add a "CLI session active" guard there next to `no-autopause`. Per-distro style multi-VM is not supported: `"wsm-default"` is hard-coded in ~10 places.
- **Security prerequisites before adding exec**: authenticate the HTTP API (shared secret in `runtime\config`, `Host` header check, drop `ACAO: *`, reject non-`application/json` POSTs), fix `url_decode`, and remove `/api/provision/deploy-agent` (section 8).
- **Fork hygiene**: disable or re-point the updater (`updater.cpp:21-22`), regenerate version constants in one place, and decide whether to keep the Manager/WebView UI (`WsmManager`, `src/wsm-manager/`) or make the CLI the primary surface; the tray and `wsmlaunch` can remain unchanged.
