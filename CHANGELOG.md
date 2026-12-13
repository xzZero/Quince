# Changelog

## 1.0.0

The first stable release: 0.3.3 promoted after the owner's desktop checks. No code changes from 0.3.3.

- Version `1.0.0`; SECURITY.md supports 1.0.x. Notes: [docs/release/1.0.0-notes.md](docs/release/1.0.0-notes.md).

## 0.3.3

Patch release after 0.3.2. Theme: fixes to the passwordless-sudo switch.

- Setup applies the switch shortly after macOS starts (usually within a minute); with the sudoers file missing and no
  restore mark (e.g. after a purge and reinstall with the switch on) it retries once with the saved password; setup and
  ssh errors reach `runtime.log` (L-812, PR #76).
- Tests: the Setup Assistant tests draw synthetic frames instead of shipping macOS screenshots (PR #78).
- Version `0.3.3`. Notes: [docs/release/0.3.3-notes.md](docs/release/0.3.3-notes.md).

## 0.3.2

Patch release after 0.3.1. Theme: a passwordless-sudo switch for macOS.

- Settings › Interop: passwordless sudo in macOS can be turned off (`user.passwordlessSudo`, on by default); Quince
  answers its own sudo prompts with the password it keeps (L-812, PR #71).
- Tests: the title-bar tests draw synthetic frames instead of shipping macOS screenshots (PR #73).
- Version `0.3.2`. Notes: [docs/release/0.3.2-notes.md](docs/release/0.3.2-notes.md).

## 0.3.1

Patch release after 0.3.0. Theme: the iOS Simulator on older NVIDIA GPUs.

- On pre-Turing NVIDIA GPUs (no `VK_EXT_mesh_shader`), QEMU's metal2vulkan holds a Metal kernel to 8 KiB of private
  memory per thread and refuses one that needs more, instead of faulting the GPU (`NVRM: Xid 13`); the Simulator's
  `astc` decoder no longer makes reims lose the device (L-343, PR #66). New QEMU pin.
- Version `0.3.1`. Notes: [docs/release/0.3.1-notes.md](docs/release/0.3.1-notes.md).

## 0.3.0

Minor release after 0.2.1. Theme: automatic updates.

- Automatic updates: a daily check, the Manager's update bar and `quince --update [--check|--rollback]`; an update is
  verified against the release key and its checksum, and applies only when no macOS runs (L-811, PR #62).
- Installing an app right after a first start waits for the built-in app sync instead of failing (PR #63).
- Version `0.3.0` (release candidates `0.3.0-rc.N`). Notes: [docs/release/0.3.0-notes.md](docs/release/0.3.0-notes.md).

## 0.2.1

Patch release after 0.2.0. Theme: the iOS Simulator on the reims GPU.

- iOS Simulator on the reims GPU: the Simulator works on an Intel GPU (HD 630, 15 min stable); on Maxwell NVIDIA GPUs Apple's ASTC decoder triggers NVRM Xid 13 and reims loses the device: use the integrated GPU (Settings › Resources › Graphics).
- "Graphics device lost" notice: the Manager and `quince --status` say when reims lost the graphics device, with Restart macOS (L-343, PR #61).
- Release signing: `SHA256SUMS-<version>.txt` is signed with the Quince release key (`packaging/release-key.asc`,
  fingerprint `F3C6 D46E 8E93 50E0 5D8F  7C4C 6E48 0CC9 AD6F DAF8`); README and SECURITY.md say how to verify it.
  L-802 resolved (PR #59).
- Release CI fetches appimagetool and the AppImage runtime from the `appimage-tools-20261106` pin release instead of
  upstream "continuous" URLs (L-805, PR #57).
- `quince-bench` (dev tool): `--settle` really waits, and the guest load survives the CLI's shared-folder notice
  (PR #58).
- Version `0.2.1`. Notes: [docs/release/0.2.1-notes.md](docs/release/0.2.1-notes.md).

## 0.2.0

First stable release: 0.1.0-beta.3 promoted, with no new features and one fix.

- Fixed: `quince check` runs the host check (it ran `check` in macOS before; PR #56).
- Version `0.2.0` with no pre-release suffix (`QUINCE_VERSION_SUFFIX` is empty).
- The public repository keeps only user and community documents; the open limits are in
  [docs/limitations.md](docs/limitations.md) (PR #51).
- Measured on beta.3 (Terminal redraw on Tahoe): `quinced` CPU per frame 2.15 to 1.44 ms (−33 %), capture CPU per
  frame 1.94 to 1.22 ms (−37 %). `[experimental] dirtyWindowsOnly` measured no gain and stays off by default. The default `writeback` disk cache stays (direct was slower on a hard disk).
- Notes: [docs/release/0.2.0-notes.md](docs/release/0.2.0-notes.md).

## Unreleased

- Fork of WSM 0.2.6 as WSMac. Roadmap, analysis and agent instructions added.
- Quince P1 (headless core on Linux), breaking against the WSMac beta.1 import:
  - The daemon is `quinced` (systemd user unit, one instance per root), Linux only. Data lives under the
    XDG data root (`$XDG_DATA_HOME/quince`, override `QUINCE_ROOT`), not a per-user Windows folder.
  - Secrets (API token, share token, guest key and password) are plain files with mode `0600` in `0700`
    folders, replacing DPAPI; loose files are tightened or regenerated.
  - macOS runs in QEMU/KVM through `reims-ctl`; with no usable GPU path the daemon falls back to CLI-only
    (`vmware-svga`).
  - Hardened system `ssh` with a pinned guest host key; WebDAV share `~/Quince-share` with `openat2`
    containment; sockets under `$XDG_RUNTIME_DIR/quince`; headless app library and install
    (`.dmg`, `.pkg`, `.app`); no system proxy (L-101).
  - Open limits: L-101 to L-113 in [docs/limitations.md](docs/limitations.md).
- Quince P2, the `quince` command line:
  - Status and power verbs; guest commands over the system `ssh` with exact exit codes, pipes, a PTY and
    Ctrl+C that stops the guest command (130); keep-alive while a command runs.
  - The share at `/Volumes/Quince-share`, the current folder mapped automatically, `--cd`, `quincepath`
    and `quince --path`; `QUINCEENV`.
  - Guest-to-Linux interop: `xdg-open <folder>` shows a shared folder (`FileManager1.ShowFolders`),
    `code` opens shared files in VS Code; automatic localhost port forwarding (one `ssh -N -L` per port,
    at most 64).
  - `quince --integrate` (an `Include` block in `~/.ssh/config`, a `.desktop` shell launcher),
    `--ssh-proxy`; `quince-debug` (`doctor` with the NVIDIA check, `vm-cmd`, `apps`).
  - The beta.1 developer verbs on Linux: `--keychain-import`/`--keychain-unlock`, `--devtools` (CLT and
    MacPorts), guest Git credentials from the host's `git credential`.
  - Setup from an online (recovery) installer alone: Recovery's own `startosinstall` downloads macOS from
    Apple inside the guest (~16-20 GB, Apple's current release; L-114).
  - P4 verbs print "available in a later Quince release (P4)" and exit 2.
  - Open limits: L-201 to L-210 in [docs/limitations.md](docs/limitations.md).
- Quince P4, instances and macOS versions on Linux:
  - Instances on Linux: list, make default, unregister, export, import (`--import-in-place`), clone,
    offline snapshots (`--snapshot`, `--restore`, `--snapshot-delete`), resource changes, and a
    new-instance form in Settings. Exports stay WSMac format 1 (interchangeable both ways) with
    optional SHA-256 checksums, GNU-tar member checks and size caps.
  - Sequoia 15 and Sonoma 14 run on the fallback display (`vmware-svga`); `graphics` is shown per
    instance and in `quince -l -v`. Sequoia is verified on a real VM (15.8.3); Sonoma and the T2
    suites are pending.
  - One running macOS per `quinced`; no `quince -d`. T2 lanes `b` and `c` run their own `quinced`.
  - Open limits: L-401 to L-404 in [docs/limitations.md](docs/limitations.md).
- Quince P8, the release (0.1.0-alpha.1):
  - An AppImage (`Quince-<v>-x86_64.AppImage`): `AppRun` dispatches `quince`, `quinced`, `quince-manager`,
    `quince-launch` and `quince-debug`, sets the kernel-7.0 rule (L-801, L-804), and has `install` (a user unit,
    links in `~/.local/bin`, a desktop entry), `uninstall [--purge]` and `check`. It bundles the pinned patched QEMU
    (a matching pair of runner builds, L-807; `packaging/qemu-manifest.json`, `qemu-gate.sh`), run through a
    library wrapper and as a child of quinced (`REIMS_CTL_SCOPE=off`), and its libraries; WebKitGTK, libadwaita, Vulkan and OpenSSH come from the host (L-803).
  - A GPL source bundle (`Quince-<v>-gpl-sources.tar.xz`): the pinned sources and patches of QEMU and its parts,
    the firmware sources, the Rust crates, the Ubuntu source packages of the bundled libraries and the AppImage
    runtime's sources; notices and licences in the AppImage.
  - `release.yml` downloads the pinned QEMU build, builds and tests Quince, verifies (`packaging/verify-release.sh`) and makes a draft release only; the
    release is unsigned, checked by `SHA256SUMS` (L-802).
  - Open limits: L-801 to L-809 in [docs/limitations.md](docs/limitations.md). Notes:
    [docs/release/0.1.0-alpha.1-notes.md](docs/release/0.1.0-alpha.1-notes.md).

The sections below are WSMac's (Windows) changelog up to the import, kept as history. Their limitation numbers
(L-...) are WSMac's and are marked (WSMac): they are not the numbers of
[docs/limitations.md](docs/limitations.md). Quince's own notes:
[docs/release/0.1.0-alpha.1-notes.md](docs/release/0.1.0-alpha.1-notes.md).

### Security (WSMac)

- Every local API route needs a per-install bearer token, stored with DPAPI; JSON bodies only;
  cross-origin requests are refused (P1, TD-01).
- macOS is kept off the host API: connections owned by a QEMU process get 403 (P1 H5, L-08).
- Share policy: one shared folder (`WSMac-share`) by default; whole drives by opt-in, with a
  prompt before read-write; `C:` never shared automatically (P1 SH, L-110).
- WebDAV never serves WSMac's root, tokens, keys, runtime folders, the install folder or the
  Startup folders, also through junctions; file operations are checked on their handles (P1, L-109).
- WebDAV uploads go through a temporary file and a rename (TD-22).
- DPAPI-protected runtime password, pinned guest host key, short socket folder and VNC on a unix
  socket (P1 E2, E3, E4).
- Clipboard privacy: content marked private by Windows is not synced (P1 E6).
- Fixed search paths for the tools WSMac starts (P1 E5, TD-33).
- Updater: tag validation, URL prefix, required SHA-256 and signature checks, private download
  folder; still turned off (P1 R1, L-115).
- Interop runs only a Microsoft-signed VS Code from its install folders and Explorer on a held,
  link-free folder; unsafe characters refused (P2 security review H1-H4).
- Setup erases only the disk whose exact size matches the macOS disk (P3 R2).
- `.wsmacconfig`: only listed keys can be written from Settings; `[interop] allow` changes only in
  the file (settings work).
- File access for `wsmac` is a switch the user turns on in macOS; WSMac never writes the macOS
  privacy database (L-314).
- `packaging/build-release.ps1` no longer follows junctions when it deletes the old stage (L-13).

### Features (WSMac)

- Fork hygiene: own product names, folders, ports and files, so WSMac runs beside WSM: API port
  17521, WebDAV 17522, SSH 2322, VM `wsmac-default`, `WSMAC_*` variables, `wsmacd.exe`,
  `WsmacManager.exe`, `wsmacdbg.exe`, `wsmaclaunch.exe` (P0). Verified on Windows 10 19045 with
  macOS Tahoe 26.7.3, leaving WSM 0.2.6 untouched (P0 report).
- Removed the legacy guest agent, the provisioning and template routes and unused services (P0).
- `wsmac.exe`, a WSL-style command line: run macOS commands in the matching folder, `--cd`,
  `--status`, `--shutdown`, `--terminate`, `--version`; the CLI keeps macOS awake while it runs
  (P2).
- Path mapping (`wsmacpath`), `/Volumes/<share>` links and guest helper deployment (P2 C1, C2).
- Localhost port forwarding from macOS to Windows, with `excludePorts` (P2 E1, E2).
- Interop from macOS: `code` and `explorer.exe`; `WSMACENV` and the Windows PATH append (P2 D1-D3).
- `wsmac --integrate`: Windows Terminal profile and a VS Code Remote-SSH host; `--ssh-proxy` (P2 F2).
- `.wsmacconfig` and `/etc/wsmac.conf` (P2 F1).
- macOS instances: `-l`, `-v`, `--set-default`, `--export`, `--import`, `--import-in-place`,
  `--unregister` (P3 I1-I3, L1, L2).
- Headless install: `wsmac --install --version <name> --accept-license` (P3 H2).
- Per-version macOS profiles; macOS Sequoia 15 and Sonoma 14 supported beside Tahoe 26 (tested
  15.8.3 and 14.8.9, Metal 3 on GTX 1050 Ti; P3 V1, V2).
- Setup robustness: Recovery script from a payload USB stick, per-command acknowledgement, stall
  watchdog, waits scaled to the drive (P3 R1, R2).
- GPU fallback to the next GPU when one is refused, and a GPU choice in Settings (P3 R3).
- NVIDIA Pascal (GTX 10-series) support: `metal2vulkan-pascal.patch`; QEMU built reproducibly on
  the runner and pinned at stripped SHA-256 `45e34d4a…bddb8c`; packaging refuses any other QEMU
  (P3 M3.6, P8a QB, L-01, L-808).
- reims-ctl and reims-util from pinned sources with hashes; documented reims-ctl contract (P3 B1,
  B2).
- WSL-style settings: Settings pages and `.wsmacconfig` for shares, automount, localhost
  forwarding, excluded ports, proxy, interop and the default user (settings work, P6 U3).
- Proxy: `[proxy]` auto, manual or off; the Windows proxy for `wsmac` sessions and the macOS system
  proxy (L-315).
- Guided file access: a setup step, Settings > Storage and `wsmac --enable-file-access` open the
  macOS switch (P2 C0 decision, L-314).
- Storage move: `wsmac --move-storage` and Settings; journaled, hash-checked, resumable and
  cancellable (dynamic resources M1-M4).
- Disk grow: `wsmac --resize-disk` and Settings; offline grow and guest APFS grow; largest size
  in `resources.maxDiskSize` (dynamic resources D1, D2).
- Memory and CPU: save for the next start or restart now, with a memory check and a fallback to
  the old values (`wsmac --set-resources`, dynamic resources R1).
- Progress and cancel for long jobs (dynamic resources J1).
- Fluent settings redesign (option A): new pages, light, dark and system themes, accent colour,
  Ports page, Open `.wsmacconfig` (UI-1 to UI-7).
- Force quit for apps that did not confirm their quit (P6 U5, L-117).
- Release basics: GPL source bundle, third-party notices and GPL-2.0 text, `release.yml` that
  builds, gates, checksums and drafts the release; `wsmac.exe` in the package and on the user PATH
  (P8a).

### Fixes (WSMac)

- First-boot setup reaches macOS Recovery: Cmd+R held and re-sent; typing only into Recovery; a
  retry keeps an installed macOS disk (L-19).
- Setup no longer hangs when typed Recovery characters are lost (L-18, by P3 R1; T2 pending, L-306).
- Install works right after choosing a new storage folder (TD-51, L-04).
- Stream frame temp file no longer shared with WSM (L-15).
- The Inno script has no version default of its own (L-16).
- Cancellable setup; long operations as async jobs; single instance; cooperative shutdown (P1 C1-C4).
- Graceful app quit that never kills (P1 R3, L-112).
- UTF-8 code page and long-path awareness (P1 R4, L-113).
- Log rotation and leak fixes (P1 R5).
- CLI: waits for the guest's SSH; VP-exit restart reads the right log; PTY and pipe sessions end
  with their connection; `--cd ~/dir`; share wait; restart when paused (L-219 to L-228).
- `wsmac` reports "cannot reach the macOS guest" instead of exit 127 when the guest goes away
  (L-230, partial).
- Sequoia: the setup stick is mounted in Sequoia Recovery; its Terminal and first boot (grey
  card, idle disk growth, dark Terminal) are recognised; `wsmac` uses the chosen instance's port
  (P3 V2).

### Known issues (WSMac)

- L-224: a cold start on Windows 10 can stop with `WHPX: Unexpected VP exit code 4`; WSMac
  restarts it. Fix deferred to after the alpha.
- L-314: `wsmac` needs one manual macOS switch to read shared folders.
- L-313: on Sequoia and Sonoma, window title-bar button clicks use Tahoe's geometry.
- L-317, L-319: the `wsmac` SSH entry follows one instance's keys; one app list for all
  instances.
- L-05, L-301: one macOS at a time; a stale `qemu.pid` can block other instances.
- L-20: the first app launch after setup can exit without a window.
- L-316: most settings apply at the next macOS start.
- L-119: Alt+F4 may not close a streamed window.
- L-227, L-231, L-229: Ctrl+C from Git Bash, `ssh wsmac` hang on a dropped session, slow first
  dev server after boot.
- L-211: a read-write `C:` share lets macOS reach VS Code's folder.
- L-111, L-113, L-115, L-315, L-809: clipboard privacy not tested with password managers; long
  paths; updates off; no WPAD; PATH only in new consoles.
- Storage move, disk grow, resource restart, export and import, GPU fallback and setup robustness
  are T1 only (L-303 to L-308).
- L-802: the GPL source bundle lacks QEMU's firmware submodules and the MSYS2 DLL sources; owner
  decision open.
- L-807: `release.yml` has never run.
- Not in the alpha: the WHPX exit-4 fix (L-224), the iOS Simulator (P7), and P4 to P6 except the
  parts listed above.
