# Quince porting map

What each WSMac file under `src/`, `tests/`, `scripts/`, `packaging/`, `.github/workflows/` and
`.github/actions/` becomes on Linux, and in which phase (spec
`docs/superpowers/specs/2026-12-10-quince-design.md`, sections 5.2 and 7). Checked by
`scripts/porting-map-check.sh docs/quince-analysis/porting-map.md`: every file needs a row (a row
ending in `/` covers its directory), and `delete` rows must no longer exist.

Verdicts:

- **builds**: compiles (or runs) on Linux now, unchanged, and goes into the P0 build.
- **port**: kept, modified for Linux in the named phase.
- **replace**: a Linux-specific file takes its role in the named phase (named in Notes).
- **delete**: no Linux future; removed in P0 (Task B3).

Compile facts come from `g++ -std=c++20 -fsyntax-only` (g++ 13, 2026-12-10) with include dirs
`src/wsm-core/include`, `src/wsm-runtime/include`, `src/wsm-proto/include`,
`src/wsmac-cli/include`, `src/wsm-compositor/include` and `vendor`. Only 7 of the 44 host sources
in `src/wsm-core`, `src/wsm-runtime` and `src/wsmac-cli` compile: every other one stops at
`<windows.h>` or `<winsock2.h>`. A header is `builds` when it compiles and holds no Windows-only
API; otherwise it follows its module.

Phases: P0 bootstrap, P1 headless core (daemon, API, reims-ctl, provisioner, secrets, WebDAV,
SSH), P2 CLI, P3 desktop (Wayland windows, input, clipboard, launchers, Manager), P4 instances,
P7 iOS, P8 release and packaging.

| Path | Verdict | Phase | Notes |
| --- | --- | --- | --- |
| `src/wsm-compositor/` | delete | P0 | DirectComposition/DXGI `RootlessCompositor`; P3 Wayland client takes its role. `window_streamer.hpp` and `wsm_cli.cpp` include `wsm/compositor.hpp`: B3 must cut that include |
| `src/wsm-services/` | delete | P0 | Win32 services, `ClipboardBridge`; P3 uses `wl-copy`/`wl-paste` |
| `src/wsm-core/CMakeLists.txt` | port | P1 | Linux CMake build; P1 done K1 |
| `src/wsm-core/include/wsm/api_client.hpp` | port | P1 | control plane client (Winsock → POSIX); P1 done A4; P2 done A1; P4 done C1 |
| `src/wsm-core/include/wsm/api_listener.hpp` | port | P1 | who listens on the API port: process SID → uid from `/proc`; P1 done A4 |
| `src/wsm-core/include/wsm/api_token.hpp` | port | P1 | token stored through `secret_file` (0600 file) instead of DPAPI; P1 done A3 |
| `src/wsm-core/include/wsm/host_probe.hpp` | replace | P1 | WHPX/arm64 probe → KVM probe (`/dev/kvm` access), same module name; P1 done K2; P2 done F4 |
| `src/wsm-core/include/wsm/ini.hpp` | builds | P0 | |
| `src/wsm-core/include/wsm/paths.hpp` | port | P1 | `%LOCALAPPDATA%` → XDG dirs (`$XDG_DATA_HOME/quince` etc.); P1 done K1 |
| `src/wsm-core/include/wsm/process_identity.hpp` | port | P1 | file identity via `/proc/<pid>/exe`; P1 done A2 |
| `src/wsm-core/include/wsm/product.hpp` | port | P1 | Quince names (`quince`, `quinced`, ...); drop Windows classes, mutexes, `.exe`, update feed. Compiles now; P1 done K1; P2 done A1 |
| `src/wsm-core/include/wsm/qmp_unix.hpp` | builds | P0 | AF_UNIX QMP API; `qmp_unix.cpp` is the port |
| `src/wsm-core/include/wsm/secret_file.hpp` | replace | P1 | DPAPI → files with mode 0600 in `$XDG_DATA_HOME/quince`, same module name (spec 5.2); P1 done A3 |
| `src/wsm-core/include/wsm/single_instance.hpp` | port | P1 | named mutex → lock file; stop signals, runtime_dir; P1 done C4 |
| `src/wsm-core/include/wsm/tcp_owner.hpp` | port | P1 | connection table → `/proc/net/tcp`; P1 done A2; P2 done P2-PROC; P2 done FW (fail closed on fd-dir errors) |
| `src/wsm-core/include/wsm/vm_manager.hpp` | port | P1 | P1 done K3 |
| `src/wsm-core/src/host_probe.cpp` | replace | P1 | see `host_probe.hpp`; P1 done K2; P2 done F4 |
| `src/wsm-core/src/qmp_unix.cpp` | port | P1 | Winsock AF_UNIX → POSIX sockets; P1 done K3 |
| `src/wsm-core/src/vm_manager.cpp` | port | P1 | P1 done K3 |
| `src/wsm-guest/agent/com.wsmac.boot.plist` | builds | P0 | guest file, shared with WSMac |
| `src/wsm-guest/agent/git-credential-wsmac.sh` | builds | P0 | guest script; host side `git_credential.cpp` is P2 |
| `src/wsm-guest/agent/wsm-app-check.sh` | builds | P0 | guest script |
| `src/wsm-guest/agent/wsm-grow-disk.sh` | builds | P0 | guest script |
| `src/wsm-guest/agent/wsm-install.sh` | builds | P0 | guest script |
| `src/wsm-guest/agent/wsm-shrink.sh` | builds | P0 | guest script |
| `src/wsm-guest/agent/wsm-sim-tune.sh` | builds | P0 | guest script (used in P7) |
| `src/wsm-guest/agent/wsm-system-icons.sh` | builds | P0 | guest script |
| `src/wsm-guest/agent/wsm-trim.sh` | builds | P0 | guest script |
| `src/wsm-guest/agent/wsmac-boot.sh` | builds | P0 | guest script |
| `src/wsm-guest/agent/wsmac-devtools.sh` | builds | P0 | guest script |
| `src/wsm-guest/agent/wsmac-guest-setup.sh` | port | P2 | guest script; names for Linux interop; P2 done C2; P2 done P2SYNC (0.2.0: installs wsmac-sim, P7-A) |
| `src/wsm-guest/agent/wsmac-interop.sh` | port | P2 | `.exe` allowlist → Linux programs (spec 9); P2 done D2 |
| `src/wsm-guest/agent/wsmac-keychain.sh` | builds | P0 | guest script; host side `keychain.cpp` is P2 |
| `src/wsm-guest/agent/wsmac-sim.sh` | builds | P0 | guest script (used in P7) |
| `src/wsm-guest/agent/wsmacpath.sh` | port | P2 | drive letters, backslashes → Linux paths (spec 9); P2 done C1 |
| `src/wsm-guest/provision/wsm-offline-setup.sh` | builds | P0 | guest script |
| `src/wsm-guest/provision/wsm-pick-disk.sh` | builds | P0 | guest script |
| `src/wsm-guest/provision/wsm-stage-installer.sh` | builds | P0 | guest script; P2 done P2-L114 (online mode) |
| `src/wsm-manager/app.js` | port | P3 | WebView2 bridge → WebKitGTK; node tests run it unchanged in P0; app library API from P1 A6; P3 done D1 (Undo move offered while switching); P4 done V3 (new-instance form) |
| `src/wsm-manager/index.html` | port | P3 | Windows wording and WebView2 hooks; P4 done V3 (new-instance form) |
| `src/wsm-manager/setup.html` | builds | P0 | |
| `src/wsm-manager/setup.js` | port | P3 | Windows drive/path wording; node tests run it unchanged in P0; P3 done |
| `src/wsm-manager/styles.css` | port | P3 | Segoe UI Variable → Cantarell/Adwaita Sans (spec 5.4); P3 done |
| `src/wsm-manager/wsm.png` | replace | P3 | done in M2: `src/wsm-manager/quince.png` (128 px export of `assets/icons/quince.svg`); P3 done |
| `src/wsm-manager/quince.png` | builds | P3 | new in M2: the Quince icon, 128 px |
| `tools/render-icons.cpp` | builds | P3 | new in M2: `quince-render-icons <svg> <out dir>` (CMake target, `EXCLUDE_FROM_ALL`, gdk-pixbuf), run by hand when `assets/icons/quince.svg` changes |
| `assets/icons/` | builds | P3 | new in M2: `quince.svg` and its `hicolor/<n>x<n>/apps/quince.png` exports (16 to 512 px), committed |
| `src/wsm-proto/CMakeLists.txt` | builds | P0 | |
| `src/wsm-proto/include/wsm/protocol.hpp` | builds | P0 | |
| `src/wsm-runtime/CMakeLists.txt` | port | P0 | Linux CMake build; drop `wsm.rc`, manifest, updater, manager launcher; K1 adds `vm_paths.cpp`, `reims_args.cpp`, links `wsm-core`, `Threads::Threads` |
| `src/wsm-runtime/include/wsm/api_router.hpp` | port | P1 | `is_qemu_image(std::string_view)`; P1 done A2 |
| `src/wsm-runtime/include/wsm/app_installer.hpp` | port | P1 | moved to P1 by owner ruling 2026-12-10; P1 done A6 |
| `src/wsm-runtime/include/wsm/app_registry.hpp` | port | P1 | icons, launchers stay P3; moved to P1 by owner ruling 2026-12-10; P1 done A6 |
| `src/wsm-runtime/include/wsm/cancel_token.hpp` | port | P1 | Win32 event → POSIX wait (eventfd); P1 done C1 |
| `src/wsm-core/include/wsm/child_processes.hpp` | port | P1 | job objects → process groups; P1 done C0; moved from wsm-runtime in A4 hardening (wsm-core api_client uses it); P1 done G1 |
| `src/wsm-runtime/include/wsm/devtools.hpp` | port | P2 | Xcode Command Line Tools and MacPorts install (`--devtools`); P2 done X2; P2 done P2SYNC (0.2.0 MacPorts 2.12.7 pin, 3 h limit) |
| `src/wsm-runtime/include/wsm/diagnostic_output.hpp` | builds | P0 | |
| `src/wsm-runtime/include/wsm/drive_kind.hpp` | port | P1 | volume kind from `/sys/block`; P1 done K2 |
| `src/wsm-runtime/include/wsm/file_access.hpp` | builds | P0 | |
| `src/wsm-runtime/include/wsm/git_credential.hpp` | port | P2 | host Git for Windows credential helper → host `git credential`; P2 done D1 (R1: host_git_exe, run_git_credential on spawn_owned; X3 keeps the route behaviour and T2); P2 done X3 |
| `src/wsm-runtime/include/wsm/gpu_choice.hpp` | builds | P0 | P2 done P2-L120 |
| `src/wsm-runtime/include/wsm/guest_app_path.hpp` | builds | P0 | |
| `src/wsm-runtime/include/wsm/guest_clock.hpp` | port | P1 | `gmtime_s` → `gmtime_r`; P1 done C3 |
| `src/wsm-runtime/include/wsm/guest_link.hpp` | builds | P1 | new in P1 G1: headless `GuestLink`, `ShareMounter`, `mount_guest_share` (moved from `window_streamer`); P1 done G1; P2 done P2-L120 |
| `src/wsm-runtime/include/wsm/guest_paths.hpp` | port | P2 | Windows ↔ guest path mapping (mirrors `wsmacpath.sh`); P2 done C1 |
| `src/wsm-runtime/include/wsm/guest_setup.hpp` | port | P1 | P1 done G1; P2 done P2SYNC (kGuestScriptTimedOut 258, wsmac-sim payload) |
| `src/wsm-runtime/include/wsm/guest_ssh.hpp` | port | P1 | system `ssh`; P1 done E3; P1 done G1; P1 done A6; P2 done P2SYNC (guest_run and guest_exec_lines take a timeout_rc) |
| `src/wsm-runtime/include/wsm/icon_png.hpp` | builds | P3 | new in P3 L2: app icons from the guest into hicolor |
| `src/wsm-runtime/include/wsm/doc_types.hpp` | builds | P3 | new in P3 L3: CFBundleDocumentTypes to MIME types for Open With |
| `src/wsm-runtime/include/wsm/app_launcher.hpp` | builds | P3 | new in P3 L4: quince-launch argument parsing, GVariant quoting, notify argv, run_launcher |
| `src/wsm-runtime/include/wsm/uri_list.hpp` | builds | P3 | new in P3 L4: parse_uri_list moved out of window_streamer (the launcher links no Wayland) |
| `src/wsm-runtime/src/uri_list.cpp` | builds | P3 | new in P3 L4: parse_uri_list (moved from window_streamer.cpp) |
| `src/wsm-runtime/include/wsm/host_proxy.hpp` | builds | P0 | pure parsing; `host_proxy.cpp` is the port; P1 done G1 |
| `src/wsm-runtime/include/wsm/http_message.hpp` | builds | P0 | |
| `src/wsm-runtime/include/wsm/http_server.hpp` | port | P1 | Winsock → POSIX sockets; P1 done A4 |
| `src/wsm-runtime/include/wsm/input_batches.hpp` | builds | P0 | |
| `src/wsm-runtime/include/wsm/input_map.hpp` | builds | P3 | P1 splits the pure types (`KeyboardMap`, `MacKey` helpers) into `keyboard_map.hpp` (builds, needed by `wsmac_config.hpp` and `wsmd_routes.hpp`); P3 W3 ported the evdev table (`evdev_to_qcode`), `KeyMapper`, `wheel_button` and the Wayland wheel path; no `<windows.h>` |
| `src/wsm-runtime/include/wsm/instance_archive.hpp` | port | P4 | System32 `tar.exe` → system `tar`; P4 done A1 (`ArchiveMember`, `list_archive_verbose`, `archive_size_error`, `import_instance` gains `max_disk_bytes`) |
| `src/wsm-runtime/include/wsm/instance_snapshot.hpp` | port | P4 | qcow2 snapshots; Windows paths; P4 done A2 |
| `src/wsm-runtime/include/wsm/interop.hpp` | port | P2 | allowlist `xdg-open`, `code` (spec 9); P2 done D1 (plan_interop with realpath containment, trusted_binary, ShowFolders/systemd-run launch) |
| `src/wsm-runtime/include/wsm/interop_token.hpp` | builds | P1 | new in P1 G1: interop token moved from `interop.hpp`, `secret_file` Regenerate; P1 done G1 |
| `src/wsm-runtime/include/wsm/job_runner.hpp` | builds | P0 | |
| `src/wsm-runtime/include/wsm/keyboard_map.hpp` | port | P1 | created by P1 from the pure part of `input_map.hpp`; P1 done K1 |
| `src/wsm-runtime/include/wsm/keychain.hpp` | port | P2 | signing identities into the guest keychain for Xcode builds; P2 done X1 |
| `src/wsm-runtime/include/wsm/log_file.hpp` | port | P1 | C1 swapped `MoveFileExW` for `rename` (build only); C3 owns the rest; P1 done C3; P2 done P2-L120; P2 done S2 |
| `src/wsm-runtime/include/wsm/macos_profile.hpp` | builds | P0 | K5 adds `reims_metal` and `graphics_for` |
| `src/wsm-runtime/include/wsm/port_forward.hpp` | builds | P0 | |
| `src/wsm-runtime/include/wsm/port_forwarder.hpp` | port | P2 | P2 done E2 |
| `src/wsm-runtime/include/wsm/port_rules.hpp` | port | P3 | manual port rules (QMP hostfwd); includes `ssh_port.hpp`; P3 done N1 |
| `src/wsm-runtime/include/wsm/conf_file.hpp` | builds | P3 | new in N1: quince.conf read-modify-write under one mutex (settings and ports routes) |
| `src/wsm-runtime/include/wsm/progress_watch.hpp` | builds | P0 | |
| `src/wsm-runtime/include/wsm/provisioner.hpp` | port | P1 | P1 done C2; P1 done K5; P1 done A5a |
| `src/wsm-runtime/include/wsm/qemu_extra_args.hpp` | builds | P0 | |
| `src/wsm-runtime/include/wsm/recovery_script.hpp` | builds | P0 | |
| `src/wsm-runtime/include/wsm/reims_args.hpp` | builds | P0 | `reims_args.cpp` is the port; K5: `create_args` takes graphics and network; P5 done K1 |
| `src/wsm-runtime/include/wsm/reims_contract.hpp` | builds | P0 | K5 adds `reims_catalog_has` |
| `src/wsm-runtime/include/wsm/reims_registry.hpp` | builds | P0 | P4 done R1 (reims_registry_file, registry_vms) |
| `src/wsm-runtime/include/wsm/reims_runner.hpp` | port | P1 | spawn with timeout and cancel; P1 done C1; P2 done P2-L120; P4 done A1 |
| `src/wsm-runtime/include/wsm/resource_change.hpp` | builds | P0 | P4 done X1 |
| `src/wsm-runtime/include/wsm/runtime_desktop.hpp` | builds | P0 | |
| `src/wsm-runtime/include/wsm/runtime_host.hpp` | port | P1 | backslash VM paths (`qemu_log_path`, `qmp_socket`). Compiles now; K1 set `qemu_log_path` to `<vm>/logs/qemu.log` (for `wsmac_gpu_choice_tests`); P1 done C1 |
| `src/wsm-runtime/include/wsm/runtime_idle.hpp` | builds | P0 | P2 E2 adds runtime_busy (quinced's busy input, extra_busy) |
| `src/wsm-runtime/include/wsm/runtime_password.hpp` | builds | P0 | DPAPI use is in `runtime_password.cpp` |
| `src/wsm-runtime/include/wsm/runtime_sockets.hpp` | port | P1 | `%LOCALAPPDATA%` → `$XDG_RUNTIME_DIR/quince`; `runtime_socket_dir` = checked `$XDG_RUNTIME_DIR/quince/<8 hex of root_id>` (E4), "" when unsafe; P1 done E4; P5 done K1 |
| `src/wsm-runtime/include/wsm/runtime_storage.hpp` | builds | P0 | |
| `src/wsm-runtime/include/wsm/setup_assistant.hpp` | builds | P0 | |
| `src/wsm-runtime/include/wsm/setup_memory.hpp` | builds | P0 | |
| `src/wsm-runtime/include/wsm/setup_payload.hpp` | builds | P0 | |
| `src/wsm-runtime/include/wsm/setup_resume.hpp` | builds | P0 | |
| `src/wsm-runtime/include/wsm/share_policy.hpp` | port | P1 | Windows final paths, drive letters → `~/Quince-share` (spec 9). Compiles now; P1 done E1 |
| `src/wsm-runtime/include/wsm/shell_integration.hpp` | port | P3 | `.lnk`, HKCU, `.ico` → `.desktop`, hicolor PNG, `xdg-mime` (spec 5.2); app library API from P1 A6; P3 done |
| `src/wsm-runtime/include/wsm/integrate.hpp` | port | P3 | declarations moved out of `wsmac/cli.hpp` (N3); P3 done |
| `src/wsm-runtime/include/wsm/sleep_ledger.hpp` | builds | P0 | |
| `src/wsm-runtime/include/wsm/ssh_port.hpp` | port | P1 | POSIX probes; E3 tests them (`wsmac_ssh_tests`); P1 done E3; P4 done R1 (other_instances_ssh_ports also reads the registry dirs: in-place instances) |
| `src/wsm-runtime/include/wsm/ssh_private_key.hpp` | port | P1 | key file mode 0600; P1 done E3 |
| `src/wsm-runtime/include/wsm/ssh_tools.hpp` | port | P1 | fixed paths `/usr/bin/ssh`, `/usr/bin/scp` (TD-33); P1 done E3 |
| `src/wsm-runtime/include/wsm/storage_move.hpp` | port | P3 | `std::wstring` volume fs; moved from P4 to P3 (P3 ruling 3); P3 done D1 (`std::string` volume fs, Linux `MoveEnv`, symlink switch) |
| `src/wsm-runtime/include/wsm/stream_dirty.hpp` | builds | P0 | P5 done D2 (window_script declaration) |
| `src/wsm-runtime/include/wsm/tray_icon.hpp` | delete | P0 | no tray in v1 (non-goal) |
| `src/wsm-runtime/include/wsm/updater.hpp` | delete | P0 | updater removed (non-goal) |
| `src/wsm-runtime/include/wsm/usb_passthrough.hpp` | port | P3 | USB passthrough and its settings UI (beta.1); usbdk → QEMU usb-host, libusb on Linux; P3 done D2 (Windows enumeration deleted; sysfs enumeration, attach through reims-ctl usb) |
| `src/wsm-runtime/include/wsm/version.hpp.in` | builds | P0 | |
| `src/wsm-runtime/include/wsm/vm_guest_detect.hpp` | port | P1 | SMBIOS from `/sys/class/dmi/id`; P1 done K2 |
| `src/wsm-runtime/include/wsm/vm_health.hpp` | builds | P0 | |
| `src/wsm-runtime/include/wsm/vm_paths.hpp` | builds | P0 | `vm_paths.cpp` is the port |
| `src/wsm-runtime/include/wsm/vm_toml.hpp` | builds | P0 | |
| `src/wsm-runtime/include/wsm/webdav_server.hpp` | port | P1 | Windows share wording, `~/Windows` → `/Volumes/Quince-share`; P1 done E1 |
| `src/wsm-runtime/include/wsm/window_focus.hpp` | builds | P0 | |
| `src/wsm-runtime/include/wsm/wayland_display.hpp` | builds | P3 | new in P3 W0: `resolve_wayland_display` |
| `src/wsm-runtime/include/wsm/wayland_host.hpp` | builds | P3 | new in P3 W1: `WaylandHost`, `FramePacer`, `ShmRing`, `SurfaceQueue` |
| `src/wsm-runtime/include/wsm/text_route.hpp` | builds | P6 | new in P6 N2a: host keys to QEMU keys or text (`route_key`, `TextKeys`, `TextInputBatch`) |
| `src/wsm-runtime/include/wsm/clipboard_bridge.hpp` | builds | P3 | new in P3 W5: `pick_text_mime`, `ClipboardEcho`, `deliver_selection` (capped pipe read), `kClipboardMax`, the clipboard-off flag |
| `src/wsm-runtime/src/wayland_display.cpp` | builds | P3 | new in P3 W0 |
| `tests/quince-t2-env-tests.sh` | builds | P3 | new in P3 W0: lane a keeps the display, lane b unsets it (stubs) |
| `tests/quince-t2-lane-tests.sh` | builds | P4 | new in P4 T0: stub-based tests of quince-t2-lane.sh |
| `tests/quince_wayland_display_tests.cpp` | builds | P3 | new in P3 W0 |
| `tests/wsmac_text_route_tests.cpp` | builds | P6 | new in P6 N2a |
| `src/wsm-runtime/include/wsm/text_channel.hpp` | builds | P6 | new in P6 N2b: text through the guest pasteboard and Command+V (`text_chunks`, `InputHold`, `paste_keys`, `kTextHelperScript`) |
| `tests/wsmac_text_channel_tests.cpp` | builds | P6 | new in P6 N2b |
| `src/quince-manager/` | builds | P3 | new in P3 M1: `quince-manager` (WebKitGTK 6, libadwaita) and its display-free `quince-manager-logic`; replaces `wsm_manager_launcher.cpp` |
| `tests/quince_manager_tests.cpp` | builds | P3 | new in P3 M1: proxy checks, navigation, bridge, L-326 quit marker and wait |
| `src/wsm-runtime/include/wsm/window_pixels.hpp` | builds | P0 | |
| `src/wsm-runtime/include/wsm/window_sink.hpp` | builds | P3 | new in P3 W1: `WindowSink`, `WinDesc` (the streamer's view of the desktop; replaces `RootlessCompositor`) |
| `src/wsm-runtime/include/wsm/window_streamer.hpp` | port | P3 | keeps JXA watcher protocol; Win32 input → Wayland. Includes `wsm/compositor.hpp` (delete): B3 must cut it; P3 done W2 (WindowSink, POSIX, parse_watch_line; input W3, window behaviour W4, clipboard W5, drops W6) |
| `src/wsm-runtime/include/wsm/wsmac_config.hpp` | port | P1 | `%USERPROFILE%\.wsmacconfig` → `$XDG_CONFIG_HOME/quince`; P1 done K1; P2 done D1 (interop.allow default xdg-open, code; F-09); P2 done F1; P5 done K1 |
| `src/wsm-runtime/include/wsm/wsmd_routes.hpp` | port | P1 | P1 done A5a; P2 done D1 (interop_token, interop_launch, guest_script, git_credential; register_interop_routes); P4 done R1 (qemu_img; register_instance_routes) |
| `src/wsm-runtime/src/api_router.cpp` | port | P1 | P1 done A2 |
| `src/wsm-runtime/src/app_installer.cpp` | port | P1 | moved to P1 by owner ruling 2026-12-10; P1 done A6 |
| `src/wsm-runtime/src/app_registry.cpp` | port | P1 | moved to P1 by owner ruling 2026-12-10; P1 done A6 |
| `src/wsm-runtime/src/git_credential.cpp` | port | P2 | see `git_credential.hpp`; P2 done D1 (R1); P2 done X3 |
| `src/wsm-runtime/src/gpu_choice.cpp` | builds | P0 | P2 done P2-L120 |
| `src/wsm-runtime/src/guest_link.cpp` | builds | P1 | new in P1 G1; P1 done G1; P2 done P2-L120 |
| `src/wsm-runtime/src/guest_setup.cpp` | port | P1 | P1 done G1; P2 done C1; P2 done P2SYNC |
| `src/wsm-runtime/src/host_proxy.cpp` | port | P1 | WinHTTP proxy → `*_proxy` env / GNOME proxy settings; P1 done G1 |
| `src/wsm-runtime/src/http_message.cpp` | builds | P0 | |
| `src/wsm-runtime/src/http_server.cpp` | port | P1 | P1 done A4 |
| `src/wsm-runtime/src/icon_png.cpp` | builds | P3 | new in P3 L2 (links zlib) |
| `src/wsm-runtime/src/instance_archive.cpp` | port | P4 | P4 done A1 (built in quince-core: `/usr/bin/tar` and `sha256sum` through `run_reims`, pax export with SHA-256 sums, size, link and checksum checks on import, private clone keys); P4 done V2 |
| `src/wsm-runtime/src/instance_snapshot.cpp` | port | P4 | P4 done A2 |
| `src/wsm-runtime/src/job_runner.cpp` | builds | P0 | |
| `src/wsm-runtime/src/keychain.cpp` | port | P2 | portable; in quince-core since P2 D1 (R1); X1 ports the verbs and routes; P2 done X1 |
| `src/wsm-runtime/src/log_file.cpp` | builds | P2 | new in P2 sweep S2: `redact_log_line` out of `log_file.hpp` (keeps `<regex>` out of the header); P2 done S2 |
| `src/wsm-runtime/src/macos_profile.cpp` | builds | P0 | K1: every table row sets every field (-Wmissing-field-initializers); K5: `reims_metal` (Tahoe only) |
| `src/wsm-runtime/src/port_forwarder.cpp` | port | P2 | P2 done E2 |
| `src/wsm-runtime/src/provisioner.cpp` | port | P1 | P1 done C2; P1 done K5; P1 done A5a; P2 done P2-L120; P2 done P2-L114; P3 done D1 (a reims start takes the storage-move lock and refuses during a move) |
| `src/wsm-runtime/src/reims_args.cpp` | port | P1 | XDG paths; P1 done K1; P1 done K5; P5 done K1 |
| `src/wsm-runtime/src/reims_runner.cpp` | port | P1 | `spawn_owned` + `poll`, argv via `split_reims_args`; P1 done C1; P2 done P2-L120; P4 done A1 |
| `src/wsm-runtime/src/resource_change.cpp` | builds | P0 | P4 done X1 |
| `src/wsm-runtime/src/runtime_host.cpp` | port | P1 | `tool_path`, `/proc` RSS and meminfo, CLI-only `[runtime] graphics`; storage-move guard deferred to P3 D1; P1 done C1; P1 done K5; P2 done P2-L120; P3 done D1 (move_block_reason in ensure_running, set_resources, grow_disk); P4 done V2; P5 done K1 |
| `src/wsm-runtime/src/runtime_password.cpp` | port | P1 | DPAPI → `secret_file` 0600 file (spec 5.2); P1 done E2 |
| `src/wsm-runtime/src/runtime_storage.cpp` | port | P1 | P1 done K2 |
| `src/wsm-runtime/src/setup_assistant.cpp` | builds | P0 | |
| `src/wsm-runtime/src/setup_assistant_templates.inc` | builds | P0 | included by `setup_assistant.cpp` |
| `src/wsm-runtime/src/share_policy.cpp` | port | P1 | P1 done E1; P3 done D1 (move_protected_paths in share_protected_paths) |
| `src/wsm-runtime/src/shell_integration.cpp` | port | P3 | see `shell_integration.hpp`; P3 done |
| `src/wsm-runtime/src/storage_move.cpp` | port | P3 | moved from P4 to P3 (P3 ruling 3); P3 done D1 (POSIX copy with SHA-256 verify, atomic symlink switch via rename/RENAME_EXCHANGE, statfs/statvfs/sysfs `MoveEnv`, Linux destination rules) |
| `src/wsm-runtime/src/updater.cpp` | delete | P0 | updater removed (non-goal) |
| `src/wsm-runtime/src/vm_paths.cpp` | port | P1 | P1 done K1 |
| `src/wsm-runtime/src/vm_toml.cpp` | builds | P0 | |
| `src/wsm-runtime/src/wayland_host.cpp` | builds | P3 | new in P3 W1: libwayland-client host (in `quince-wayland`) |
| `src/wsm-runtime/src/webdav_server.cpp` | port | P1 | P1 done E1 |
| `src/wsm-runtime/src/window_streamer.cpp` | port | P3 | Wayland `xdg_toplevel` per Mac window, input → QMP; P3 done W2 (VNC/QMP/JXA on POSIX, joined threads; W3-W6 finish input, behaviour, clipboard, drops); P3 done D1 (mark_move_proven at the first sign-in); P5 done D2 (window_script, [experimental] quietWatcher) |
| `src/wsm-runtime/src/wsm_app_launcher.cpp` | port | P3 | becomes `quince-launch`; P3 L4 done (notifications via gdbus, xdg-activation token, --install); P3 done |
| `src/wsm-runtime/src/wsm_cli.cpp` | port | P2 | debug CLI `quince-debug`; keeps doctor, vm-cmd, apps. Deleted: snap-manager, qmp, qmp-reset-hold (closes P1 raw QMP send-key hand-off), relink-shortcuts, hide-runtime-windows, qmp-status, qmp-type, qmp-dump, import, open, register-shell, bench, compositor-verify, and inspect (its backend inspect_macos_app went in P1 A6 r6); P2 done F3 |
| `src/wsm-runtime/src/wsmd.cpp` | port | P1 | becomes `quinced` (systemd user unit, spec 9); the maintenance compact block (the consumer of `/api/vm/compact`'s compact-pending) moves to P4, the `PortRuleSync` tick to P3; the guest app sync (`wsmac-appsync`, `plan_app_sync` in `app_installer.cpp`) and the warm boot stay in P1 (fix round 1); P1 done A5b; P2 done D1 (interop token, register_interop_routes); P2 done E2 (PortForwarder, forwarded_ports, extra_busy via runtime_busy); P3 done W7 (WindowStreamer, LazyDesktop lazy Wayland connect, register_desktop_routes, clipboard and ui-scale wiring, portal pickers, shutdown order); P3 done M1 (L-326 quit marker); P3 done D1 (mark_move_proven when the guest link comes up) |
| `src/wsm-runtime/src/wsmd_routes.cpp` | port | P1 | core route group; P1 done A5a; P2 done P2-L120; P2 done D1 (kDefault, busy_response, read_file_text moved to wsmd_routes_internal.hpp); P2 done P2SYNC (L-603 capture_turned_on); P3 done W7 (`open_windows`, `display` in /api/vm/status; ui_scale_setting, portal_pick); P3 done M3 (Linux /api/settings/theme with the GNOME accent, pin-to-dash; W7 shortcut accent and the desktop-group theme route removed); P3 done D1 (move_block_reason restored in /api/setup/begin, /api/vm/start, move_wait in resources and gpu; register_storage_routes); P4 done R1 (register_instance_routes; follow_instance_apps moved to wsmd_routes_internal.hpp) |
| `src/wsm-runtime/src/wsmd_routes_desktop.cpp` | port | P3 | new in P1 A5a: the desktop route group moved from `wsmd_routes.cpp` (apps window routes, stream, UI settings, port rules, USB); test `tests/wsmac_wsmd_routes_desktop_tests.cpp`; P3 done W7 (built in quince-wayland; /api/apps/import deleted; port rules and USB kept unbuilt for N1, D2); P3 done D2 (/api/usb/* through reims-ctl usb); P3 done M3 (Linux /api/settings/theme with the GNOME accent, pin-to-dash; W7 shortcut accent and the desktop-group theme route removed) |
| `src/wsm-runtime/src/wsm_manager_launcher.cpp` | delete | P0 | WebView2 host; P3 M1 done: `src/quince-manager` |
| `src/wsm-runtime/src/wsmd_routes_instances.cpp` | port | P4 | new in P1 A5a: the instances route group moved from `wsmd_routes.cpp` (instances, snapshots, clone, storage, disk, compact); its header lists the deferred storage-move guard sites P3 D1 restores; test `tests/wsmac_wsmd_routes_instances_tests.cpp`; P3 done D1 (storage, disk and compact routes moved to `wsmd_routes_storage.cpp`); P4 done R1 (built in quince-core: Linux registry file, bundled qemu-img through run_reims, move_wait on every mutating route and export, free-space check for export and clone); P4 done V2 |
| `src/wsm-runtime/src/wsmd_routes_internal.hpp` | builds | P2 | new in P2 D1 (R1): kDefault, busy_response, read_file_text shared by the route files; P3 W7: find_app, qcode_field, as_job, serial_job, fixed_kind moved here for the desktop group; P3 D1: GuestCommand, register_storage_routes; P4 R1: follow_instance_apps |
| `src/wsm-runtime/src/wsmd_routes_storage.cpp` | builds | P3 | new in P3 D1: the storage route group (`/api/settings/storage*`, `/api/settings/disk`, `/api/vm/compact`) moved from `wsmd_routes_instances.cpp`, Linux values (statvfs, `/` paths, the W7 storage picker) |
| `src/wsm-runtime/src/wsmd_routes_interop.cpp` | port | P2 | new in P1 A5a: the interop route group moved from `wsmd_routes.cpp` (interop exec, git credential, devtools, keychain); test `tests/wsmac_wsmd_routes_interop_tests.cpp`; P2 done D1 (built in quince-core, exec route on Linux, mechanical edits to the beta.1 handlers for X1-X3); P2 done X1; P2 done X2; P2 done X3; P2 done P2SYNC (devtools: MacPorts, 3 h, exit 258) |
| `src/wsm-runtime/wsm.rc` | delete | P0 | Windows resource file |
| `src/wsm-runtime/wsmac.manifest` | delete | P0 | Windows manifest (UTF-8 code page, R4) |
| `src/wsmac-bench/CMakeLists.txt` | port | P5 | development tool, never packaged; links DXGI/psapi; rulings round 5: P5 H1; P5 done H1 (target `quince-bench`, links `quince-core`) |
| `src/wsmac-bench/include/wsmac_bench/stats.hpp` | builds | P0 | pure statistics; `wsmac_bench_tests` |
| `src/wsmac-bench/main.cpp` | port | P5 | benchmark driver: DXGI, psapi, toolhelp → `/proc`, Wayland; rulings round 5: P5 H1; P5 done H1 |
| `src/wsmac-bench/include/wsmac_bench/procfs.hpp` | builds | P5 | new in P5 H1: `/proc` and `/sys` parsers of quince-bench; `wsmac_bench_tests` |
| `src/wsmac-cli/CMakeLists.txt` | port | P0 | Linux CMake build; P2 done A1; P2 done A2; P2 done B2 (session.cpp built); P2 done C3 (cwd.cpp built); P2 done D3 (wsmacenv.cpp built) |
| `src/wsmac-cli/include/wsmac/cli.hpp` | port | P2 | P2 done A2 (B2, C3, D3, F2 declarations still wide); P2 done B2 (session: StdFds, std::string argv, guest_running kept); P2 done C3 (resolve_guest_cwd takes the host cwd as std::string); P2 done D3 (quinceenv_vars, map_host_path); P2 done F1; P2 done F2; P2 done X1; P2 done P2SYNC (kDevtoolsWaitMs); P2 done FW; P4 done C1 |
| `src/wsmac-cli/src/cli_args.cpp` | port | P2 | P2 done A2; P2 done F1; P2 done FW; P4 done C1 |
| `src/wsmac-cli/src/cli_control.cpp` | port | P2 | P2 done A2; P2 done B3; P2 done F2; P2 done X1; P2 done X2; P2 done P2SYNC; P2 done FW; P4 done C1 |
| `src/wsmac-cli/src/cwd.cpp` | port | P2 | realpath of the folder and the share roots, then host_to_guest; P2 done C3; P2 done D3 (map_host_path shared) |
| `src/wsm-runtime/src/integrate.cpp` | port | P2 | Windows Terminal fragment -> `.desktop` launcher; Include line + Quince-owned `ssh_config`; poll relay; P2 done F2; P3 N3 moved it into quince-core for the SSH page (header `wsm/integrate.hpp`) |
| `src/wsmac-cli/src/main.cpp` | port | P2 | becomes `quince`; A1: kApiPort -> api_port(); P2 done A2 (control verbs; B2, F2, X1, X2 restore their branches); P2 done B2 (Run/Shell: run_guest, cwd ~ until C3); P2 done C3 (resolve_guest_cwd from current_path and current_shares); P2 done D3 (QUINCEENV into RemoteSpec::env); P2 done F1; P2 done F2; P2 done X1; P2 done X2; P2 done FW; P4 done C1 |
| `src/wsmac-cli/src/remote_command.cpp` | port | P2 | PTY, pipes; in wsmac-cli-lib since A1 (tests: B1); P2 done B1; P2 done FW (quince: wrapper messages) |
| `src/wsmac-cli/src/session.cpp` | port | P2 | system ssh via spawn_owned, self-pipe SIGINT/SIGTERM/SIGHUP, guest_exec stop and probe; P2 done B2 |
| `src/wsmac-cli/src/wsmacenv.cpp` | port | P2 | QUINCEENV (names, /p /l via map_host_path); P2 done D3 |
| `src/wsmac-cli/wsmac-version.rc.in` | delete | P0 | Windows version resource (beta.1) |
| `tests/CMakeLists.txt` | port | P0 | register only the Linux-buildable tests; K1 registers its eight tests and `quince_asset_tree`; P5 done K1 |
| `tests/fake_qemu_img.cpp` | port | P1 | P1 done C2; P4 done A2 (`snapshot` verbs) |
| `tests/fake_reims_ctl.cpp` | port | P1 | P1 done C1; P1 done K5; P2 done P2-L120; P3 done D2 (`usb`); P4 done R1 (`list --json` adds the names in the REIMS_CTL_CONFIG_DIR registry) |
| `tests/fake_ssh.cpp` | port | P1 | P1 done C0 |
| `tests/find-test-bash-tests.cmake` | delete | P0 | tests `find_test_bash.cmake` (delete) |
| `tests/find_test_bash.cmake` | delete | P0 | Windows bash search (MSYS2, Git for Windows); Linux uses `find_program(bash)` |
| `tests/fixtures/hygiene-docs/` | delete | P0 | fixture of `tests/fork_hygiene_check.ps1` (delete) |
| `tests/fixtures/hygiene-instance/` | delete | P0 | fixture of `tests/fork_hygiene_check.ps1` (delete) |
| `tests/fixtures/hygiene-md/` | delete | P0 | fixture of `tests/fork_hygiene_check.ps1` (delete) |
| `tests/fixtures/asset-tree.txt` | builds | P1 | new in P1 K1: paths under `asset_dir()` the code names; each phase adds its lines |
| `tests/fixtures/ios-sample/` | port | P7 | sample Xcode project for the iOS Simulator acceptance run |
| `tests/fixtures/qemu-img-snapshot-l.txt` | port | P4 | `qemu-img snapshot -l` output for `instance_snapshot`; P4 done A2 |
| `tests/fixtures/reims-gpus.txt` | builds | P0 | |
| `tests/fixtures/reims-gpus-linux.txt` | builds | P1 | new in P1 K4 (NVIDIA plan N1 capture or synthesized); P1 done K4 |
| `tests/fixtures/reims-pins/` | delete | P0 | fixture of `tests/reims_pins_check.ps1` (delete) |
| `tests/fixtures/setup_assistant/` | builds | P0 | screen captures for `setup_assistant` |
| `tests/fixtures/vm.toml` | builds | P0 | |
| `tests/fixtures/window_pixels/` | builds | P0 | screen captures for `wsmac_window_pixels_tests` |
| `tests/fixtures/wsmac_paths_vectors.tsv` | port | P2 | Windows path vectors → Linux paths, with `wsmacpath.sh`; P2 done C1 |
| `tests/fixtures/wsmac_shares.tsv` | port | P2 | with `wsmacpath.sh`; P2 done C1 |
| `tests/fork_hygiene_check.ps1` | delete | P0 | PowerShell |
| `tests/js/a11y_test.js` | builds | P0 | passes under node on Linux |
| `tests/js/contrast_test.js` | builds | P0 | passes under node on Linux |
| `tests/js/fake_dom.js` | builds | P0 | |
| `tests/js/instances_test.js` | builds | P0 | passes under node on Linux |
| `tests/js/library_menu_test.js` | builds | P0 | passes under node on Linux |
| `tests/js/new_instance_test.js` | port | P4 | P4 done V3 (the new-instance form) |
| `tests/js/quit_notice_test.js` | builds | P0 | passes under node on Linux |
| `tests/js/settings_keyboard_test.js` | builds | P0 | passes under node on Linux |
| `tests/js/settings_nav_test.js` | builds | P0 | passes under node on Linux |
| `tests/js/settings_pages_test.js` | builds | P0 | passes under node on Linux; P3 done D1 (Linux storage paths, location, Free up space) |
| `tests/js/ssh_page_test.js` | port | P3 | the SSH settings page (N3); P3 done |
| `tests/js/settings_sync_test.js` | builds | P0 | passes under node on Linux |
| `tests/js/settings_test.js` | builds | P0 | passes under node on Linux |
| `tests/js/setup_access_test.js` | builds | P0 | passes under node on Linux |
| `tests/js/setup_install_test.js` | builds | P0 | passes under node on Linux |
| `tests/porting-map-check-tests.sh` | builds | P0 | tests `scripts/porting-map-check.sh` |
| `tests/quince-icon-tests.sh` | builds | P3 | new in M2: every hicolor PNG is n x n |
| `tests/js/theme_tokens_test.js` | builds | P3 | new in M2: resolved theme tokens equal the snapshot |
| `tests/js/version_badge_test.js` | port | P3 | B1: the macOS version and GPU badge; P3 done |
| `tests/js/linux_wording_test.js` | builds | P3 | new in M3: no Windows or WSMac wording in the Manager pages outside the About credits |
| `tests/js/theme_tokens.snapshot.json` | builds | P3 | new in M2: light and dark token snapshot (update on purpose only) |
| `tests/quince-cleanup-tests.sh` | builds | P0 | tests `scripts/quince-cleanup.sh` |
| `tests/bench-disk-chain-tests.sh` | builds | P5 | new in P5 K1: tests `scripts/bench-disk-chain.sh` (dry run) |
| `tests/quince-no-tool-joins-tests.sh` | builds | P8 | A3: only `tool_path()` joins a dev tool path |
| `tests/packaging-patches-tests.sh` | builds | P8 | tests the patch list in `packaging/patches/QEMU-SOURCES.txt`; added by P8 B1 |
| `tests/notices-tests.sh` | builds | P8 | tests NOTICE, THIRD_PARTY_NOTICES.md, docs/LEGAL.md and `packaging/copy-notices.sh`; added by P8 N1 |
| `tests/qemu-gate-tests.sh` | builds | P8 | tests `packaging/qemu-gate.sh`, the manifest and `qemu-build.yml`; added by P8 B3 |
| `tests/appimage-apprun-tests.sh` | builds | P8 | tests `packaging/appimage/AppRun` on a fake APPDIR; added by P8 A2 |
| `tests/verify-release-tests.sh` | builds | P8 | tests `packaging/verify-release.sh` on fake drafts; added by P8 V1 |
| `tests/appimage-build-tests.sh` | builds | P8 | tests `packaging/build-appimage.sh --dry-run` on fake inputs; added by P8 A1 |
| `tests/packaging-checklist-tests.sh` | builds | P8 | greps the release checklist (gates 1-9) and the notes template; added by P8 D1 |
| `tests/release-workflow-tests.sh` | builds | P8 | new in P8 W1: lints `.github/workflows/release.yml` (draft only, pinned actions, order, drift from `qemu-build.yml`) |
| `tests/fixtures/reims-rust-toolchain.toml` | builds | P8 | copy of reims-vgpu rust-toolchain.toml at REIMS_REV; added by P8 B2 |
| `tests/quince-asset-tree-tests.sh` | builds | P1 | new in P1 K1: checks the staged `share/quince` tree against `tests/fixtures/asset-tree.txt` |
| `tests/quince_nvidia_check_tests.cpp` | builds | P2 | new in P2 F4 (NVIDIA plan F4); P2 done F4 |
| `tests/quince_test_sandbox_check.cpp` | builds | P0 | new: asserts the test env stays under `QUINCE_DEV_ROOT` |
| `tests/quince_wayland_host_tests.cpp` | builds | P3 | new in P3 W1 |
| `tests/quince_window_streamer_tests.cpp` | builds | P3 | new in P3 W2: parse caps, FakeSink window list, no host spawn, fake VNC/QMP peers, icon tar |
| `tests/quince_clipboard_tests.cpp` | builds | P3 | new in P3 W5: mime pick, UTF-8, echo, caps both ways, guest paste through `wsmac_fake_ssh`, the setting |
| `tests/support/fake_sink.hpp` | builds | P3 | new in P3 W1: `FakeSink` for the streamer tests (W2 to W7) |
| `tests/reims_pins_check.ps1` | delete | P0 | PowerShell |
| `tests/t2/fixtures/devserver/` | builds | P0 | dev server for the P2 port-forward conformance run |
| `tests/t2/fixtures/HelloMac/` | builds | P2 | new in P2 G2: minimal macOS app project that case 14 builds with `xcodebuild` in the guest |
| `tests/t2/installer-t2.ps1` | delete | P0 | PowerShell, Inno installer |
| `tests/t2/quince-conformance.sh` | builds | P2 | new in P2 B4: manual T2 conformance run (M2.2 cases), not in CTest or CI; P2 done B4 |
| `tests/t2/quince-t2-env.sh` | builds | P2 | new in P2 B4: T2 lane environment and transient quinced start; P2 done B4 |
| `tests/t2/quince-t2-lane.sh` | builds | P4 | new in P4 T0: freeze, seed, lane up/env/run/down, disk lock |
| `tests/t2/send-ctrl-c.ps1` | delete | P0 | PowerShell |
| `tests/t2/storage_move_t2.cpp` | port | P4 | P3 D1 ported it early (SIGKILL crash, symlinks; `storage_move_t2` target, EXCLUDE_FROM_ALL) for its own T2; P4 keeps the row and its T2 runs; P4 done T0 |
| `tests/t2/wsmac-conformance.ps1` | delete | P0 | PowerShell; P2 rewrites the conformance run (tests/t2/quince-conformance.sh); P2 done B4 |
| `tests/wsm-stage-installer-tests.sh` | builds | P0 | guest script test; P2 done P2-L114 |
| `tests/wsm_app_sync_tests.cpp` | port | P1 | drop its `updater.hpp` use; P1 done E2 |
| `tests/wsm_child_process_tests.cpp` | port | P1 | P1 done C0 |
| `tests/wsm_core_tests.cpp` | port | P1 | drop its `compositor.hpp` and `shell_integration` parts; P1 done K2 |
| `tests/wsm_fullscreen_tests.cpp` | delete | P0 | tests `wsm-compositor` |
| `tests/wsm_qmp_inheritance_tests.cpp` | port | P1 | handle inheritance → `O_CLOEXEC`; P1 done K3 |
| `tests/wsm_qmp_input_tests.cpp` | port | P1 | P1 done K3 |
| `tests/wsm_recovery_script_tests.cpp` | port | P1 | P1 done C2 |
| `tests/wsm_runtime_storage_tests.cpp` | port | P1 | P1 done K2 |
| `tests/wsmac-boot-tests.sh` | builds | P0 | guest script test |
| `tests/wsmac-devtools-tests.sh` | builds | P0 | guest script test |
| `tests/wsmac-git-credential-tests.sh` | builds | P0 | guest script test; P2 done X3 |
| `tests/wsmac-grow-disk-tests.sh` | builds | P0 | guest script test |
| `tests/wsmac-guest-setup-tests.sh` | port | P1 | driven by `wsmac_guest_setup_tests.cpp` (port); P1 done G1; P2 done P2SYNC |
| `tests/wsmac-install-xcode-tests.sh` | builds | P0 | guest script test |
| `tests/wsmac-interop-shim-tests.sh` | port | P2 | with `wsmac-interop.sh`; P2 done D2 |
| `tests/wsmac-keychain-tests.sh` | port | P2 | driven by `wsmac_keychain_tests.cpp` (port); P2 done X1 |
| `tests/wsmac-offline-setup-tests.sh` | builds | P0 | guest script test |
| `tests/wsmac-pick-disk-tests.sh` | builds | P0 | guest script test |
| `tests/wsmac-sim-tests.sh` | builds | P0 | guest script test |
| `tests/wsmac_api_client_tests.cpp` | port | P1 | P1 done A4; P2 done A1 |
| `tests/wsmac_api_router_tests.cpp` | port | P1 | P1 done A2; P2 done P2-PROC; P2 done FW |
| `tests/wsmac_app_quit_tests.cpp` | builds | P0 | needs `window_streamer.hpp`, which includes `wsm/compositor.hpp` (delete): B3 must cut that include; P1 done G1 |
| `tests/wsmac_app_registry_json_tests.cpp` | port | P1 | moved to P1 by owner ruling 2026-12-10; P1 done A6 |
| `tests/wsmac_app_installer_tests.cpp` | builds | P1 | new in P1 A6: install source checks, install through the fake ssh; P1 done A6 |
| `tests/wsmac_bench_tests.cpp` | builds | P0 | |
| `tests/quince_desktop_entry_tests.cpp` | builds | P3 | new in P3 L1; holds the ported wsmac_bundle_id_tests checks |
| `tests/quince_icon_png_tests.cpp` | builds | P3 | new in P3 L2: PNG validation and rebuild, hicolor install |
| `tests/quince_doc_types_tests.cpp` | builds | P3 | new in P3 L3: UTI/extension/MIME mapping, registry round trip, MimeType= line |
| `tests/quince_app_launcher_tests.cpp` | builds | P3 | new in P3 L4: launcher args, quoting, notify argv, run_launcher against a fake quinced and notifier |
| `tests/quince_usb_sysfs_tests.cpp` | builds | P3 | new in P3 D2: sysfs USB enumeration, host network adapters, reims-ctl usb arguments and listing |
| `tests/wsmac_cli_args_tests.cpp` | port | P2 | P2 done A2; P2 done X1; P2 done X2; P2 done FW |
| `tests/wsmac_cli_control_tests.cpp` | port | P2 | P2 done A2; P2 done B3; P2 done X2; P2 done P2SYNC; P2 done FW |
| `tests/wsmac_clipboard_tests.cpp` | delete | P0 | tests `wsm-services` `ClipboardBridge` (delete); replaced by `tests/quince_clipboard_tests.cpp` (P3 W5) |
| `tests/wsmac_config_tests.cpp` | port | P1 | P1 done K1; P2 done D1 (xdg-open allow); P5 done K1 |
| `tests/wsmac_cwd_tests.cpp` | builds | P2 | C3: the guest working folder (realpath, links into and out of a share) |
| `tests/wsmac_desktop_probe_tests.cpp` | port | P1 | P1 done G1 |
| `tests/wsmac_devtools_tests.cpp` | port | P2 | devtools block moved from `wsmac_guest_setup_tests` by P1 G1; P2 done X2; P2 done P2SYNC; P2 done FW (registered as wsmac_devtools_host_tests) |
| `tests/wsmac_env_tests.cpp` | port | P2 | P2 done D3 |
| `tests/wsmac_git_credential_tests.cpp` | port | P2 | P2 done D1 (R1: host git run under $TMPDIR, ctest wsmac_git_credential_host_tests); P2 done X3 |
| `tests/wsmac_gpu_choice_tests.cpp` | port | P1 | P1 done K1; P2 done P2-L120 |
| `tests/wsmac_guest_clock_tests.cpp` | port | P1 | P1 done C3 |
| `tests/wsmac_guest_link_tests.cpp` | builds | P1 | new in P1 G1; P1 done G1; P2 done P2-L120 |
| `tests/wsmac_guest_setup_tests.cpp` | port | P1 | P1 done G1; P2 done P2SYNC |
| `tests/wsmac_host_proxy_tests.cpp` | builds | P0 | P1 done G1 |
| `tests/wsmac_http_message_tests.cpp` | builds | P0 | |
| `tests/wsmac_http_server_tests.cpp` | port | P1 | P1 done A4 |
| `tests/wsmac_input_map_tests.cpp` | builds | P3 | P3 W3: registered, evdev and axis_value120 checks; K1 moved its pure `KeyboardMap` checks to `wsmac_keyboard_map_tests.cpp` |
| `tests/wsmac_instance_archive_tests.cpp` | port | P4 | P4 done A1 (registered; hostile-archive cases) |
| `tests/wsmac_instance_snapshot_tests.cpp` | port | P4 | P4 done A2 (registered) |
| `tests/wsmac_integrate_tests.cpp` | port | P2 | P2 done F2 |
| `tests/wsmac_interop_tests.cpp` | port | P2 | P2 done D1 |
| `tests/wsmac_job_runner_tests.cpp` | port | P1 | P1 done C3 |
| `tests/wsmac_keyboard_map_tests.cpp` | builds | P1 | new in P1 K1: the pure `KeyboardMap` checks from `wsmac_input_map_tests.cpp` |
| `tests/wsmac_keychain_tests.cpp` | port | P2 | P2 done X1 |
| `tests/wsmac_lifecycle_tests.cpp` | port | P1 | P1 done C4 |
| `tests/wsmac_log_rotation_tests.cpp` | port | P1 | P1 done C3 |
| `tests/wsmac_macos_profile_tests.cpp` | port | P1 | needs `vm_paths.cpp` (port) to link; P1 done K1; P1 done K5 |
| `tests/wsmac_paths_tests.cpp` | port | P2 | with `guest_paths`; P2 done C1 |
| `tests/wsmac_port_forward_tests.cpp` | builds | P0 | |
| `tests/wsmac_port_forwarder_tests.cpp` | port | P2 | P2 done E2 |
| `tests/wsmac_port_rules_tests.cpp` | port | P3 | P3 done N1 |
| `tests/wsmac_product_tests.cpp` | port | P1 | drop its `updater.hpp` use; P1 done K1; P2 done A1 |
| `tests/wsmac_recovery_robust_tests.cpp` | port | P1 | P1 done C2 |
| `tests/wsmac_reims_args_tests.cpp` | port | P1 | P1 done K1; P1 done K5; P5 done K1 |
| `tests/wsmac_reims_runner_tests.cpp` | port | P1 | P1 done C1; P1 done K5; P2 done P2-L120; P4 done V2 |
| `tests/wsmac_remote_command_tests.cpp` | port | P2 | P2 done B1 |
| `tests/wsmac_resource_change_tests.cpp` | port | P4 | P4 done X1 (registered) |
| `tests/wsmac_runtime_sockets_tests.cpp` | port | P1 | P1 done E4; P5 done K1 |
| `tests/wsmac_secret_tests.cpp` | port | P1 | 0600 secrets; P1 done A3 |
| `tests/wsmac_session_tests.cpp` | port | P2 | forked-child signal tests (F-14); P2 done B2; P2 done P2SYNC (0.2.0 Windows probe dropped, n/a-Windows) |
| `tests/wsmac_setup_payload_tests.cpp` | port | P1 | P1 done C2; P1 done K5; P2 done P2-L120; P2 done P2-L114 |
| `tests/wsmac_share_mount_tests.cpp` | port | P1 | needs `share_policy.cpp` (port) to link; also `window_streamer.hpp` includes `wsm/compositor.hpp` (delete); P1 done G1 |
| `tests/wsmac_sleep_ledger_tests.cpp` | builds | P0 | |
| `tests/wsmac_ssh_tests.cpp` | port | P1 | P1 done E3 |
| `tests/wsmac_storage_move_tests.cpp` | port | P3 | moved from P4 to P3 (P3 ruling 3); P3 done D1 (registered; symlinks, `MoveEnv` fakes, link-step, rollback and L-13 checks) |
| `tests/wsmac_stream_dirty_tests.cpp` | builds | P0 | P5 done D2 (watcher_backs_off) |
| `tests/wsmac_system_keys_tests.cpp` | delete | P0 | tests `wsm-compositor` (`system_keys.hpp` and its test left with the import; the Wayland shortcuts inhibitor, `zwp_keyboard_shortcuts_inhibit_manager_v1`, replaces the Windows hook, P3 W3) |
| `tests/wsmac_updater_tests.cpp` | delete | P0 | updater removed |
| `tests/wsmac_usb_filter_tests.cpp` | port | P3 | USB passthrough device filter; P3 done D2 (registered; the Windows network_adapter_ids block deleted) |
| `tests/wsmac_utf8_paths_tests.cpp` | delete | P0 | tests the Windows UTF-8 code page and long paths (R4), removed (spec 5.2) |
| `tests/wsmac_vm_paths_tests.cpp` | port | P1 | P1 done K1 |
| `tests/wsmac_vm_toml_tests.cpp` | port | P1 | P1 done K1 |
| `tests/wsmac_webdav_tests.cpp` | port | P1 | P1 done E1 |
| `tests/wsmac_window_pixels_tests.cpp` | builds | P0 | |
| `tests/wsmac_wsmd_routes_desktop_tests.cpp` | port | P3 | new in P1 A5a: the desktop group's checks moved from `wsmac_wsmd_routes_tests.cpp`; P3 done W7 (registered; Linux values; import checks deleted; ports block is N1) |
| `tests/wsmac_wsmd_routes_instances_tests.cpp` | port | P4 | new in P1 A5a: the instances group's checks moved from `wsmac_wsmd_routes_tests.cpp` (P3 D1 takes the move-journal checks); P3 done D1 (storage, journal and disk checks moved to `wsmac_wsmd_routes_tests.cpp`; the instance-route move_wait checks stay); P4 done R1 (registered; running, move, free-space, registry and SSH-port checks); P4 done V2 |
| `tests/wsmac_wsmd_routes_interop_tests.cpp` | port | P2 | new in P1 A5a: the interop group's checks moved from `wsmac_wsmd_routes_tests.cpp`; P2 done D1 (fixture, exec and git-credential checks; devtools and keychain checks run against the staged scripts); P2 done X1; P2 done X2; P2 done X3; P2 done P2SYNC |
| `tests/wsmac_wsmd_routes_tests.cpp` | port | P1 | K5 `graphics` checks written, run in A5a; P1 done A5a; P3 done D1 (storage, move-journal, disk and compact checks back from the P4 test) |
| `tests/wsmacpath-tests.sh` | port | P2 | with `wsmacpath.sh`; P2 done C1 |
| `scripts/build-qemu-reims.ps1` | delete | P0 | PowerShell |
| `scripts/cmake-sdl-wrapper.sh` | builds | P8 | new in P8 B1; from .quince-dev/src/patches (L-001 workaround); licence: Apache-2.0 |
| `scripts/build-qemu-reims.sh` | port | P1 | Linux KVM build, reproducible (P8 B2): pinned sources, patches in QEMU-SOURCES.txt order, SHA256SUMS |
| `scripts/build-deps-apt.txt` | builds | P8 | apt packages of the QEMU build (P0 A3 list); CI installs them with `--snapshot $UBUNTU_SNAPSHOT`; added by P8 B2 |
| `scripts/fetch-webview2.ps1` | delete | P0 | PowerShell, WebView2 |
| `scripts/install-msys2-pinned.sh` | delete | P0 | MSYS2 |
| `scripts/msys2-clang64.lock` | delete | P0 | MSYS2 |
| `scripts/p4-acceptance.ps1` | delete | P0 | PowerShell acceptance run (beta.1) |
| `scripts/porting-map-check.sh` | builds | P0 | checks this map |
| `scripts/quince-cleanup.sh` | builds | P0 | added by Task B1 |
| `scripts/bench-disk-chain.sh` | builds | P5 | new in P5 K1: dev script (never packaged), overlay, cache drop, QEMU option probe, K1 measurement rows |
| `scripts/reims-pins.env` | builds | P0 | |
| `scripts/test-qemu-reims.sh` | port | P1 | WHPX checks → KVM. The A3 gate does not use this script; P1 done Q1 |
| `packaging/build-release.ps1` | delete | P0 | PowerShell; P8 AppImage |
| `packaging/copy-licenses.ps1` | delete | P0 | PowerShell; P8 notices |
| `packaging/copy-notices.sh` | builds | P8 | stages the licence bundle into the AppImage; added by P8 N1 |
| `packaging/qemu-gate.sh` | builds | P8 | ship gate: only the pinned QEMU build is packaged; added by P8 B3 |
| `packaging/appimage/AppRun` | builds | P8 | AppImage entry: dispatch, kernel rule, install, uninstall, check; added by P8 A2 |
| `packaging/build-appimage.sh` | builds | P8 | builds the AppImage: gate, stage, library closure, licences, appimagetool; added by P8 A1 |
| `packaging/appimage/quince.desktop` | builds | P8 | the AppImage desktop entry; added by P8 A1 |
| `packaging/appimage/excludelist.local` | builds | P8 | system prerequisites never bundled (decision 3); added by P8 A1 |
| `packaging/verify-release.sh` | builds | P8 | verifies a downloaded draft: SHA256SUMS, gate, runtime, GPL bundle, secrets, version, notices, glibc, no updater; added by P8 V1 |
| `packaging/make-source-bundle.sh` | builds | P8 | makes Quince-<version>-gpl-sources.tar.xz, pinned and deterministic; added by P8 G1 |
| `packaging/lock-ubuntu-sources.sh` | builds | P8 | writes ubuntu-sources.lock from the staged libraries (dpkg -S, apt-get source --print-uris); added by P8 G1 |
| `packaging/ubuntu-sources.lock` | builds | P8 | Ubuntu source package of each bundled library, sha256 of the .dsc; added by P8 G1 |
| `tests/source-bundle-tests.sh` | builds | P8 | tests the source bundle and lock scripts on a fake cache; added by P8 G1 |
| `scripts/check-apt-snapshot.sh` | builds | P8 | qemu-build.yml: fails unless apt used only the Ubuntu snapshot; added by P8 B3 |
| `scripts/clean-ubuntu-vm.sh` | builds | P8 | dev script: throw-away Ubuntu 24.04 cloud-image VM for the clean-system test; new in P8 Z1 |
| `packaging/make-source-bundle.ps1` | delete | P0 | PowerShell; P8 GPL source bundle |
| `packaging/msys2-sources.lock` | delete | P0 | MSYS2 CLANG64 DLL pins of the Windows QEMU bundle (beta.1) |
| `packaging/systemd/quinced.service.in` | builds | P1 | added by Task C4; P1 done C4 |
| `tests/quinced-unit-check.sh` | builds | P1 | added by Task C4; P1 done C4; P1 done A5b |
| `tests/quinced-smoke-tests.sh` | builds | P1 | added by Task A5b; P1 done A5b |
| `tests/quince-debug-tests.sh` | builds | P2 | added by Task F3; P2 done F3 |
| `tests/qemu-scripts-tests.sh` | builds | P1 | added by Task Q1; P1 done Q1 |
| `tests/quinced-display-libs.sh` | builds | P3 | P3 W0: was quinced-no-display-libs.sh (P1 A5b); asserts libwayland-client and no toolkit libs |
| `packaging/patches/QEMU-SOURCES.txt` | port | P1 | drop the WHPX patches from the list; P1 done Q1 |
| `packaging/patches/metal2vulkan-pascal.patch` | port | P0 | keep if it applies to the Linux build (G1) |
| `packaging/patches/metal2vulkan-vk-incomplete.patch` | port | P0 | keep if it applies to the Linux build (G1) |
| `packaging/patches/qemu-display-latency.patch` | port | P0 | keep if it applies to the Linux build (spec 5.2) |
| `packaging/patches/qemu-usb-kbd-1ms.patch` | port | P0 | keep if it applies to the Linux build (spec 5.2) |
| `packaging/patches/qemu-reims-kernel70.patch` | builds | P8 | new in P8 B1; from .quince-dev/src/patches (L-001 workaround); licence: GPL-2.0-or-later |
| `packaging/patches/reims-ctl-kernel70.patch` | builds | P8 | new in P8 B1; from .quince-dev/src/patches (L-001 workaround); licence: GPL-2.0-or-later OR LGPL-3.0-or-later |
| `packaging/patches/reims-ctl-scope-off.patch` | builds | P8 | new in P8 (REIMS_CTL_SCOPE=off: plain QEMU launch for the AppImage); licence: GPL-2.0-or-later OR LGPL-3.0-or-later |
| `packaging/patches/qemu-usbdk-backend.patch` | delete | P0 | Windows usbdk; Linux uses QEMU usb-host |
| `packaging/patches/qemu-vnc-60hz-refresh.patch` | port | P0 | keep if it applies to the Linux build (spec 5.2) |
| `packaging/patches/qemu-whpx-keep-vcpu0.patch` | delete | P0 | WHPX |
| `packaging/patches/qemu-whpx-nested-virt-nonfatal.patch` | delete | P0 | WHPX |
| `packaging/patches/qemu-whpx-win10-compat.patch` | delete | P0 | WHPX |
| `packaging/patches/qemu-whpx-win10-reset-state.patch` | delete | P0 | WHPX |
| `packaging/patches/qemu-whpx-win10-startup-ipis.patch` | delete | P0 | WHPX |
| `packaging/patches/reims-ctl-windows-arm64-tcg.patch` | delete | P0 | Windows arm64 |
| `packaging/patches/reims-vgpu-use-patched-metal2vulkan.patch` | port | P0 | keep if it applies to the Linux build (G1) |
| `packaging/qemu-gate.ps1` | delete | P0 | PowerShell |
| `packaging/qemu-manifest.json` | replace | P8 | pins a Windows `qemu-system-x86_64.exe`; P8 pins the reproducible Linux QEMU build |
| `packaging/qemu/whpx-wsm.patch` | delete | P0 | WHPX |
| `packaging/release-key-pins.psd1` | delete | P0 | PowerShell Windows release signing pins (beta.1) |
| `packaging/release-local.ps1` | delete | P0 | PowerShell Windows release (beta.1); P8 adds a Linux one |
| `packaging/source-map.txt` | replace | P8 | Windows file deleted in P0; Linux file P8 G1: maps every file under usr/lib/quince/ to its source in the GPL bundle |
| `packaging/stage-utils.ps1` | delete | P0 | PowerShell |
| `packaging/tests/` | delete | P0 | PowerShell packaging tests |
| `packaging/user-path.ps1` | delete | P0 | PowerShell |
| `packaging/verify-release.ps1` | delete | P0 | PowerShell |
| `packaging/winget/` | delete | P0 | winget |
| `packaging/wsm-setup.iss` | delete | P0 | Inno Setup; P8 AppImage or user install script |
| `.github/workflows/ci.yml` | port | P0 | `ubuntu-latest`, headless tests; K1: `QUINCE_MIN_TESTS` 41 |
| `.github/workflows/qemu-build.yml` | replace | P8 | Linux QEMU build, owner-dispatched (P8 B3) |
| `.github/workflows/release.yml` | replace | P8 | Windows file deleted in P0; Linux file P8 W1 (draft release only) |
| `.github/actions/build-qemu-reims/` | delete | P0 | Windows QEMU build action |
