# Quince known limitations

This file lists limits found during development and testing that are not fixed yet. Each entry gives what fails, the evidence, the workaround, and where a fix is planned. When a limit is fixed, move its entry to "Resolved" with the commit. Entries are numbered `L-<phase><nn>`.

Agents: add new entries under your phase heading only, to avoid merge conflicts between phase branches.

WSMac history: see upstream.

## Open

### P0

- **L-001 reims GPU VM refused on kernel 7.0.** `reims-ctl doctor`: "a VM on reims-vgpu's GPU needs Linux 7.2 or later: before 7.2 a udmabuf over large pages is malformed, and an AMD GPU is bound to the wrong pages". Host runs 7.0 (owner: no kernel upgrade). Workaround: none yet; owner decision pending (7.0 workaround without large pages, side-by-side 7.2 kernel, or CLI-only). Fix: P0 gate A3.
- **L-002 reims QEMU not built.** `make qemu` stops building SDL3: no XTEST dev package. Workaround: none. Fix: owner-approved apt X11 dev packages, then A3 G1.
- **L-005 Most host sources not built on Linux.** P1 part resolved (see Resolved); the P2 and P3 sources are still `port` rows in `docs/quince-analysis/porting-map.md`. Fix: P2-P3.

### P1

- **L-101 GNOME proxy settings are not read.** The daemon takes a proxy only from the environment (`HTTP_PROXY`, `HTTPS_PROXY`, `NO_PROXY`) or `[proxy]` in `quince.conf`; GNOME's network settings (gsettings) are ignored. Workaround: set the variables or `[proxy]`. Fix: P8 if wanted.
- **L-102 The user unit stops with the last login session.** `quinced` runs as a systemd user unit; without `loginctl enable-linger <user>` it stops at logout and the VM with it. Workaround: enable linger (owner action, needs the owner's sudo). Fix: P8 installer documents it.
- **L-103 Guest-side install trust.** An installer (`.dmg`, `.pkg`, `.app`) the user picks runs inside the guest with the guest account's rights; the host checks only the source (inside the share, or `chosen_by_user`) and the type, not the content. Workaround: install only what you trust. Fix: none planned (same as WSMac).
- **L-104 `.app` pack race.** A `.app` folder is checked, then packed by path with `tar`; an entry swapped in between is packed unchecked. The guest still runs it as in L-103. Workaround: do not install from a folder another user can write. Fix: pack from a held directory fd (P3 if wanted).
- **L-105 App-sync registry re-add race.** The guest app sync rebuilds the library from the guest's `/Applications`; an app removed through the API while a sync tick is in flight can come back once. Workaround: remove it again. Fix: serialize remove and sync under one lock (P3).
- **L-106 Hard links are not refused.** The installer source check and WebDAV compare dev/ino and refuse symlinks, but a hard link to a protected file inside the share (same filesystem) is not detected. Workaround: keep the share on its own filesystem and do not share `$HOME` read-write. Fix: `st_nlink` check, P3.
- **L-107 WebDAV limits.** Request headers are capped, at most 32 connections are served at once, and the only caller check beyond the share token is the guest-peer test (`/proc` ownership); another local process that learns the token can use the share. The token file is `0600`. Fix: none planned.
- **L-108 Daemon environment versus session `XDG_CONFIG_HOME`.** The daemon's protected-path list uses its own `XDG_CONFIG_HOME`/`XDG_DATA_HOME`; a session that sets different values leaves its real autostart and unit folders outside the list when the daemon starts from systemd with the default environment. Workaround: set the same variables in the user manager (`systemctl --user import-environment`). Fix: read them from the session at start (P3).
- **L-109 vfat trailing dot.** On a vfat or exFAT share a name such as `x.desktop.` reaches the file system as `x.desktop`, so the `*.desktop` write refusal can be bypassed on those file systems. Workaround: keep the share on ext4, btrfs or xfs. Fix: normalise trailing dots and spaces (P3).
- **L-110 reims-vgpu on the Intel HD 630 host (G3).** Tahoe's Setup Assistant restarts at the country screen after Data & Privacy (seen twice), and after the first login the display freezes with a spinner and the guest spins at ~430% CPU (SSH never answers). With `vmware-svga` setup works but takes minutes per input. Evidence: `~/Working_2/.quince-dev/tmp/vmctl/install-log.md`. Workaround: create the account in Recovery with `dscl` and set `.AppleSetupDone`. Fix: retest after the reboot into 7.0.0-44 with the NVIDIA GPU (G4); report to upstream reims.
- **L-111 No Vulkan check before the installer download.** WSMac refused to download the installer when the host had no usable Vulkan device; C2 removed that check on Linux (the host GPU list is K4's, and the choice falls back to `vmware-svga`). A host with no Vulkan at all learns this at the first start. Fix: restore it with the K4 GPU probe (P2).
- **L-112 `.app` tar timeout of 10 minutes.** Packing a `.app` into the guest stops after 10 minutes while a `.dmg` copy gets 2 hours. A very large `.app` fails with a timeout. Workaround: install it as a `.dmg`. Fix: one timeout setting (P3).
- **L-113 `drive_kind` advice on btrfs, zfs and device-mapper.** The "faster drive" advice maps a mount to NVMe/SSD/HDD through `/sys/block`; on btrfs, zfs, overlay and `dm-*` volumes the underlying device may not be resolved, so the advice can say nothing or be wrong. Setup works either way. Fix: resolve through mountinfo and slaves (P4 storage move).
- **L-114 Online (recovery) installer route fails in the guest.** T2 Step 4 with the K5 route (`macOS-Tahoe-online-installer.dmg` + sidecar, `reims-ctl create --installer ... --network true`) reached "Copying the installer", then the guest printed `Missing installer package: /Volumes/Installer/InstallAssistant.pkg` and setup failed with "The macOS installer couldn't be copied to the disk." (`provision.log`: `installer copy verdict: command failed`). `wsm-stage-installer.sh` only stages an offline `InstallAssistant.pkg`; nothing drives Recovery's own online install. Workaround: no online DMG in `runtime/reims-ctl/installers`, so `reims-ctl create --macos tahoe --offline` downloads the 19.7 GB offline image from Apple (T2 passed this way). Fix: P2 (guest-side online install, HUMAN-QUEUE V1-4).

### P2

- **L-202 Interop folder fallback race.** `xdg-open <folder>` from the guest shows the folder over D-Bus (`org.freedesktop.FileManager1.ShowFolders`), which cannot run a file. Without a FileManager1 service on the session bus, `quinced` falls back to `/usr/bin/xdg-open <dir>`; between the directory check and that launch the guest can replace the folder with a file over WebDAV, and `xdg-open` then opens the file with its default handler. Workaround: a desktop with a FileManager1 service (GNOME Files, Dolphin, Nemo), or `[interop] allow = code` in `quince.conf`. Fix: open by a held directory fd if a portal API allows it (P8 if wanted).
- **L-203 VS Code Workspace Trust and thumbnailers.** `code <folder>` on a guest-writable share folder can run the folder's `.vscode/tasks.json` once the user grants Workspace Trust, and the file manager runs thumbnailers on files in a folder it shows. Both run on the host with the user's rights. Workaround: do not trust share folders in VS Code; turn off thumbnails for remote or untrusted folders. Fix: none planned (same trust model as opening a downloaded folder).
- **L-204 At most 64 localhost forwards.** `quinced` forwards each guest listener with its own `ssh -N -L 127.0.0.1:p:localhost:p`, at most 64 at once and at most 4 new ones per guest report (every 2 s, under sshd's `MaxStartups`); a port over the cap is logged once as `skip p: limit` in `logs/runtime.log` and not forwarded. Privileged ports, Quince's API/WebDAV ports, the guest SSH ports and 17521/17421 are never forwarded (`skip p: reserved`), nor a port already in use on the host's loopback (`skip p: host port in use`). Workaround: stop unused guest servers, or list ports in `network.excludePorts`. Fix: none planned (the cap bounds the `ssh` children a guest can make `quinced` start).
- **L-206 The shell launcher is tested on GNOME only.** `quince --integrate` writes `$XDG_DATA_HOME/applications/quince-shell.desktop` with `Terminal=true`, so the desktop picks the terminal. GNOME (`gio launch`, the app grid) opens one; other desktops differ on which terminal `Terminal=true` starts, and some start none. The launcher uses the stock `utilities-terminal` icon until P3 installs Quince's own. Workaround: run `quince` from a terminal. Fix: check KDE, Xfce and Cinnamon in P3 with the packaged icon.

## Resolved

- **L-003** resolved 2026-12-11 by the owner's NVIDIA driver install (580.196.07): the Quadro M2200 is reims GPU 1; G4 passed (Metal 3) and P1 T2 ran on it.
- **L-004** resolved 2026-12-11: the user is in `kvm`; `/dev/udmabuf` opens (`reims-ctl doctor`: usable).
- **L-115** resolved by P2-L120: a guest-link down edge logs the probe's ssh stderr (last 2 KiB, redacted) to `runtime.log`, so `REMOTE HOST IDENTIFICATION HAS CHANGED` is visible.
- **L-116** resolved by P2-L120: `provision.log` names the GPU reims-vgpu uses (the VM's `--gpu`, else reims-ctl's automatic choice, discrete first), from `reims-ctl gpus`.
- **L-120 (WSMac)** resolved on Linux by P2-L120: a cancelled or timed-out reims-ctl call returns only once every process of reims-ctl's group has ended (at most 10 min, then logged); setup shows "Stopping. This can take a few minutes." meanwhile.

- **L-005 (P1 part)** resolved by `phase/P1-core`: the headless core builds as `quince-core` and `quinced` on Linux (see `docs/roadmap/reports/P1.md`).
