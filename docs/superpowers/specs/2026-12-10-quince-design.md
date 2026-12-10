# Quince: design

**Status:** draft for owner review, 2026-12-10
**Owner:** xzZero
**Upstream:** WSMac (`github.com/xzZero/WSMac`, private), itself a fork of WSM (`github.com/mxhm11cr/WSM`, Apache-2.0)

## 1. What and why

Quince runs macOS in a KVM virtual machine on a Linux desktop, the way WSMac does on Windows:

- macOS app windows show up as separate windows on the Linux desktop, each with its own launcher.
- A `quince` command line works like `wsl.exe`: you run macOS commands from a Linux shell, including Xcode command-line builds.

The owner wants both uses: Xcode builds and Mac app windows. Quince reuses WSMac's architecture, its roadmap method and as much of its code as Linux allows.

## 2. Goals, non-goals, anti-goals

**Goals**

1. A Linux-native macOS desktop experience: each Mac app in its own Wayland window, clipboard both ways, file sharing, launchers.
2. A `quince` CLI with the same behaviour as `wsmac.exe`: run guest commands, exit codes, pipes, PTY, current-folder mapping, port forwarding, interop.
3. Xcode command-line builds (`xcodebuild`) for macOS and iOS targets, and the iOS Simulator running inside the VM (owner, 2026-12-10). The Simulator window shows on the Linux desktop like any other Mac app; WSMac's `wsm-sim-tune.sh` lightens it. Signing with a real Apple Developer identity is not required for v1.
4. The same quality bar as WSMac: P1 security fixes kept, tests carried over, CI, a clear license bundle.
5. The same working method as WSMac (section 8).

**Non-goals (v1)**

- Shipping macOS. It is always downloaded from Apple during setup, as in WSMac.
- macOS newer than Tahoe 26 (the last x86_64 release), Arm64-only apps, GPU compute.
- X11 sessions. Wayland only; the owner's desktop is Ubuntu 24.04 GNOME on Wayland.
- System tray icon. GNOME has no tray by default.
- Self-updater. Updates come through the package (section 7, P8).
- Running side by side with WSML (WSM-Linux) is not tested.

**Anti-goals (a failure even if it works)**

- Any Apple asset in Quince: no Apple logo, Finder face, Apple fonts or macOS image. Same rule as WSMac `docs/LEGAL.md`.
- Copying code from WSM-Linux. It has no license; it may be read for ideas only.
- A control API any local web page can reach. WSMac P1 closed this (TD-01) and Quince must not reopen it.
- Needing root to run day to day. Root, or `sudo`, is only for one-time setup such as joining the `kvm` group.

## 3. Constraints and known facts

- **Host tested first:** the owner's Dell Precision 7520. Ubuntu 24.04.4, kernel 7.0, GNOME Wayland, 8 threads, 46 GB RAM, `/dev/kvm` and `/dev/udmabuf` present, nested KVM on. GPUs: Intel HD Graphics 630 and NVIDIA Quadro M2200 (Maxwell).
- **GPU stack:** reims-vgpu (`steelbrain/reims-vgpu`) runs on a Linux host with KVM. Its `metal2vulkan` layer turns Metal into Vulkan on the host GPU. Public reports name Vulkan 1.2 or 1.3+ and NVIDIA or AMD RADV. Intel and Maxwell are **not confirmed**. One report says a display path needs Linux 7.2+ (`udmabuf`); this host runs 7.0. WSMac had to patch `metal2vulkan` for a Pascal GPU (`metal2vulkan-pascal.patch`); Maxwell is older.
- **reims-ctl is portable.** It already reads XDG paths (`docs/reims-ctl-contract.md`), so WSMac's `reims_args`, `reims_runner`, `vm_toml` and `reims_registry` code should work with small path changes.
- **QEMU:** a QEMU with the `reims-graphics-pci` device is needed. Ubuntu's QEMU does not have it. `qemus/qemu-macos` (MIT) builds one for Linux; WSMac builds its own (`scripts/build-qemu-reims.sh`, pinned).
- **License:** Apache-2.0, keeping WSM's and WSMac's NOTICE and credits. QEMU, reims-vgpu, metal2vulkan and EDK2 keep their own licenses. GPL source bundle per release, as WSMac P8.2.
- **Legal:** copy WSMac `docs/LEGAL.md` and adapt it: Linux instead of Windows, Quince instead of WSMac. Apple's license allows macOS on Apple hardware only; each user decides.
- **Porting:** Only 7 of 44 host sources compile on Linux unchanged (porting map); P1-P3 port the rest.

## 4. Approaches considered

| | Approach | Trade-off | Decision |
| --- | --- | --- | --- |
| A | Fork WSMac (tree only, fresh public history). Keep the guest side and host logic, and replace the Windows-only layers with Linux ones. | All code owned and Apache-2.0. Reuses P1 security work, tests and roadmap. The window, secret and packaging layers are new work. | **Picked by owner, 2026-12-10.** |
| B | Fork WSM-Linux (WSML), which already shows Mac apps as Wayland windows. | Fastest start. Blocked: no license. One week old, tested on Hyprland only. | Rejected. Read only. |
| C | Thin CLI over `qemus/qemu-macos` (MIT, Docker). | Smallest. Full desktop only, no single app windows, so it misses half the goal. | Rejected. |

## 5. Architecture

### 5.1 Repository

- Public repo `xzZero/Quince`. Its `main` is an orphan branch started from the WSMac tree at c24d37e, with no WSMac history (WSMac is private). WSMac is added as the `upstream` remote for fetching only, never pushed; upstream fixes arrive by `git cherry-pick`.
- Windows-only files are **deleted, not hidden behind a platform layer** (owner's ponytail rule: no abstraction nobody asked for). Linux files take their place, under the same module names where the role is the same.
- Names: binaries `quince` (CLI), `quinced` (daemon), `quince-manager` (UI window), `quince-launch` (per-app launcher). Data in `$XDG_DATA_HOME/quince`, config in `$XDG_CONFIG_HOME/quince`, runtime sockets in `$XDG_RUNTIME_DIR/quince`. Guest user and guest paths keep WSMac's names until a rename is needed, so guest scripts without host-path logic stay shared with WSMac (section 9).

### 5.2 What stays, what changes

Keep as is, or with path and name changes only:

| Area | WSMac files |
| --- | --- |
| Guest scripts | `src/wsm-guest/agent/*`, `src/wsm-guest/provision/*` |
| reims-ctl use | `reims_args`, `reims_runner`, `reims_contract`, `reims_registry`, `vm_toml`, `vm_paths`, `macos_profile`, `gpu_choice` |
| Guest channels | `guest_ssh`, `ssh_port`, `ssh_private_key`, `qmp_unix` (AF_UNIX works natively on Linux), JXA watcher protocol in `window_streamer` |
| Control plane | `http_message`, `http_server`, `api_router`, `wsmd_routes`, `job_runner`, `cancel_token`, `api_client` |
| Setup | `provisioner`, `setup_assistant` (pure pixel recogniser), `setup_resume`, `setup_memory`, `recovery_script`, `setup_payload`, `guest_setup` |
| CLI | `src/wsmac-cli/*` (`cli_args`, `session`, `remote_command`, `cwd`, `wsmacenv`, `integrate`, `cli_control`) |
| Sharing and forwarding | `webdav_server`, `share_policy`, `port_forward`, `port_forwarder`, `interop`, `host_proxy` |
| Instances | `instance_archive`, `storage_move`, `resource_change` |
| UI | `src/wsm-manager/*` (HTML/JS/CSS, Orchard theme) |
| Tests | every `tests/wsmac_*` and `tests/*.sh` test that covers the code above |

Replace:

| WSMac (Windows) | Quince (Linux) | Notes |
| --- | --- | --- |
| WHPX, QEMU WHPX patches | KVM (`-accel kvm`) | Drop `qemu-whpx-*.patch`. Keep the display, VNC and USB keyboard patches if they still apply. |
| `RootlessCompositor` (DirectComposition, DXGI) | Wayland client: one `xdg_toplevel` per Mac window, `wl_shm` buffers | Pixels still come from the guest as today (VNC over a socket, cropped per window). GPU-shared buffers can come later. |
| Win32 input and focus in `window_streamer` | Wayland keyboard and pointer events turned into QMP `input-send-event` | `input_batches` and `window_focus` logic stay. |
| Win32 clipboard (`ClipboardBridge`) | `wl-clipboard` (`wl-copy` / `wl-paste`) as child processes | No new library. GNOME's Wayland clipboard needs a focused window; the manager or a Mac window will be focused. |
| DPAPI (`runtime_password`, `secret`, API token) | Files with mode `0600` in `$XDG_DATA_HOME/quince` | My call: this is how SSH keys and similar secrets are stored on Linux. libsecret was considered and skipped as an extra dependency with no clear gain on a single-user machine. |
| WebView2 Manager window | WebKitGTK 6 window that loads the daemon's UI | Keeps WSMac's token-injection design (no token in a URL). |
| `.lnk` shortcuts, HKCU file associations, `.icns`→`.ico` | `.desktop` files in `~/.local/share/applications`, PNG icons in the hicolor theme, `xdg-mime` | |
| Tray icon | none in v1 | Non-goal. |
| `ssh.exe` / `scp.exe` from System32 | system `ssh` / `scp` (OpenSSH) | `ssh_tools` keeps fixed search paths (TD-33). |
| WASAPI audio | PipeWire, later phase | Not in P1 or P2. |
| Inno Setup installer, winget, PowerShell packaging | AppImage, or a user-level install script for alpha | Section 7, P8. |
| Updater | removed | Non-goal. |
| UTF-8 code page and long-path work (R4) | removed | Linux paths are already UTF-8 bytes. |

### 5.3 Process and channel diagram

```
 Linux host (user session, Wayland)                                macOS Tahoe guest (QEMU + KVM)
 --------------------------------------------------------         --------------------------------
 GNOME launcher (.desktop) -> quince-launch <bundle-id>
 quince (CLI) ---------------+
 quince-manager (WebKitGTK) -+-- HTTP over loopback, per-install token --> quinced
                                                                          | main: HTTP router
                                                                          | provisioner thread
                                                                          | window streamer threads
                                                                          | Wayland client (1 toplevel per Mac window)
                                                                          | WebDAV share server
                  reims-ctl <-----------------------------------------------+ spawn with timeout and cancel
                      |
                      v
                  qemu-system-x86_64 (-accel kvm, reims-graphics-pci) --- Vulkan --> host GPU
                     qmp sockets in $XDG_RUNTIME_DIR/quince  <--- QMP (status, input, screendump)
                     VNC on a unix socket                     <--- pixels for app windows
                     hostfwd 127.0.0.1:<ssh_port> -> :22      <--- ssh (CLI sessions, JXA watcher) --> sshd
                     user-net 10.0.2.2:<webdav_port>          <--- guest mounts the shared folder
```

Same shape as WSMac's diagram in `docs/wsm-analysis/WSM-architecture.md` section 2.4. The control API stays authenticated and loopback-only.

### 5.4 Branding

- Name: **Quince**. A quince is a fruit related to the apple: a nod with no Apple trademark.
- Icon: a flat quince (lumpy, pear-like, not an apple shape) in quince yellow `#E8C547`, with the leaf in WSMac's Orchard blue `#005fb8` and a small `>_` mark. One SVG source, PNG exports at 16, 32, 48, 128, 256 and 512 px.
- The UI keeps WSMac's Orchard theme, with GNOME's system font (Cantarell or Adwaita Sans) in place of Segoe UI Variable.

## 6. Feasibility gate (P0, before any porting)

Quince is only worth building if macOS Tahoe boots with reims GPU acceleration on this host. P0 answers that first, as WSMac P0-A3 did. Record each result in `docs/roadmap/reports/P0-feasibility.md`.

| Check | Pass means |
| --- | --- |
| G1. Build or fetch a reims-enabled QEMU and `reims-ctl` for Linux | `reims-ctl --version` matches `kReimsCtlVersion`, and QEMU lists `reims-graphics-pci` |
| G2. `reims-ctl gpus` lists both GPUs | Index and name shown for the HD 630 and the M2200 |
| G3. Create a VM and install Tahoe on the HD 630 | Setup finishes, and the desktop shows Metal acceleration (System Information) |
| G4. Same on the M2200 | Same; if it fails, record the error as WSMac did for Pascal (M3.6-D) |
| G5. Kernel 7.0 | G3 or G4 passes on the stock Ubuntu 24.04 kernel 7.0. The owner will **not** upgrade the kernel (2026-12-10), so a pass that needs 7.2+ (`udmabuf` display path) does not count. Test the path without it explicitly. |
| G6. SSH into the guest and run `xcodebuild -version` after the owner installs Xcode by hand (HUMAN-QUEUE) | Prints a version |
| G7. iOS Simulator spike: boot one simulated iPhone | It boots and draws with reims Metal. Record speed and CPU use. A fail does not stop Quince; it moves the Simulator to P7 as WSMac did. |

Decision rule:
- G3 or G4 passes: go on to P1.
- Both fail: the owner decides whether Quince continues as a CLI and build box only (no app windows) or stops.

## 7. Roadmap

Same method as WSMac (section 8). Phase numbers follow WSMac's where the work matches, so reports can be compared.

| Phase | Content | Done when |
| --- | --- | --- |
| P0 | Public repo with orphan `main` from the WSMac tree c24d37e (no WSMac history; upstream fixes by cherry-pick), rename, remove Windows-only code and packaging, Linux CMake build (GCC or Clang), CI on `ubuntu-latest` running the headless tests, feasibility gate (section 6) | Tests green on Linux CI; feasibility report written; owner go/no-go |
| P1 | Headless core on Linux: `quinced` with the authenticated API, `reims-ctl` runner, provisioner and setup end to end, `0600` secrets, WebDAV share, SSH host-key pinning | `quince --install` sets up Tahoe from nothing on the test host |
| P2 | CLI: `quince <cmd>`, shell, pipes, PTY, path mapping, port forwarding, interop (`quince` shim in the guest opens Linux programs), Xcode path | WSMac's M2.2 conformance cases pass; `xcodebuild` builds a sample macOS app through `quince` |
| P3 | Desktop: Wayland window per Mac app, input, focus, clipboard, `.desktop` launchers with icons, Manager window | Safari and TextEdit open as their own windows on GNOME; copy and paste work both ways |
| P4 | Instances: several VMs, export and import (WSMac P3 code) | WSMac's P3 instance tests pass on Linux |
| P7 | iOS: Simulator window on the Linux desktop, `wsm-sim-tune.sh` applied, `xcodebuild test` against a simulated device through `quince` | A sample iOS app builds, installs and runs in the Simulator, launched from Linux |
| P8 | Release: AppImage, pinned and reproducible QEMU build, GPL source bundle, notices, `LEGAL.md` | A downloaded alpha installs and runs on a clean Ubuntu 24.04 |

The CLI comes before the desktop because it needs no new window code and proves the VM is usable.

## 8. Working method (copied from WSMac, owner 2026-12-10)

- `CLAUDE.md` and `AGENTS.md`: **WSMac's files copied as they are**, including section 3, the skill integration: Superpowers for the workflow, Caveman for communication, Ponytail for minimum code, Graphify for repo discovery. Only section 13 changes, filled in with Quince's Linux build and test commands.
- Stage plan: one plan per phase in `docs/superpowers/plans/`, tasks as `### Task <ID>: <title>` with checkbox steps, as WSMac.
- Default flow from WSMac `docs/roadmap/RESTART.md`: the main session works one task at a time, commits, sets the `STATUS.md` row to `done` with the hash, pushes the `phase/*` branch, one review per phase before the PR.
- Multi-agent loop: `docs/roadmap/quince-roadmap-loop.workflow.js`, adapted from WSMac's `wsmac-roadmap-loop.workflow.js` (Resume, Plan, Build, Ship). Run only on explicit request, as in WSMac, because it uses many more tokens. Its `CONTEXT` block is rewritten for this host: Linux paths, CMake with GCC or Clang, `gh` logged in as xzZero, the T2 VM on this machine. The hard rules stay: no push to main, no merging PRs, no force-push, no Apple credentials, no new toolchains without HUMAN-QUEUE.
- Graphify: build the repo graph once after P0's rename (`graphify-out/` is gitignored, never committed).
- `docs/superpowers/specs/` for designs and `docs/superpowers/plans/` for phase plans, one plan per phase, written with `superpowers:writing-plans`.
- `docs/roadmap/STATUS.md` is the single source of truth for the state of each task, with commit hashes. Resume rules from WSMac `docs/roadmap/RESTART.md`.
- `docs/roadmap/HUMAN-QUEUE.md` for anything only the owner can do (Apple ID sign-in, Xcode download, GPU tests on the physical machine).
- `docs/roadmap/limitation.md` for known limitations, numbered `L-<phase><nn>`.
- An architecture analysis like `docs/wsm-analysis/WSM-architecture.md`, written in P0 as `docs/quince-analysis/porting-map.md`: what each WSMac file becomes on Linux.
- One `phase/*` branch per phase, one commit per task, a review at the end of each phase before the PR.
- Test levels as in WSMac: T1 host-only (CI), T2 on the real VM (owner's machine).

## 9. Decisions from the design review (my calls, owner to check)

- **Daemon start.** `quinced` runs as a systemd user unit (`quinced.service`), started by `quince` on first use if it is not running. It always runs headless. It connects to Wayland only when `WAYLAND_DISPLAY` is set and the first Mac app window is needed, so the CLI works from a TTY or SSH login to the Linux host. If no display is available, an app launch fails with a clear error; CLI and setup still work.
- **Shared folders.** Same policy the owner chose for WSMac (P1-SH, 2026-12-07): one folder shared read-write by default, `~/Quince-share`, seen in the guest at `/Volumes/Quince-share`. `$HOME` or other folders only by opt-in. Never `/`.
- **Guest scripts split.** Scripts that know Windows paths (`wsmacpath.sh`: drive letters, backslashes; `wsmac-interop.sh`: `.exe` allowlist) get Linux versions in Quince. Guest scripts with no host-path logic stay identical to WSMac and can still be cherry-picked. Section 5.1's "shared with WSMac" applies only to those.
- **Interop allowlist.** Same design as WSMac P2-D1: the host decides. Default allowlist `xdg-open` and `code`, nothing else.

## 10. Left to the builder

- Exact Wayland client library use (plain `libwayland-client` with `xdg-shell`, or a thin toolkit). Prefer plain libwayland; no GUI toolkit for Mac windows.
- Whether to reuse WSMac's QEMU patch set or `qemus/qemu-macos`'s build. Pick whichever passes G1 with fewer patches; pin it either way.
- How WSMac's HTTP and VNC socket paths map to `$XDG_RUNTIME_DIR`, within the 108-byte AF_UNIX limit (WSMac TD-20 has the same problem).
- Which `tests/*` files are Windows-only and are deleted in P0, and which are ported.
