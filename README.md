<p align="center">
  <img src="docs/media/banner.svg" alt="Quince: macOS apps in their own windows on your Linux desktop" width="100%">
</p>

<p align="center">
  <a href="https://github.com/xzZero/Quince/releases"><img alt="Latest release" src="https://img.shields.io/github/v/release/xzZero/Quince?include_prereleases&label=release&color=E8A33A"></a>
  <a href="LICENSE"><img alt="License: Apache-2.0" src="https://img.shields.io/badge/license-Apache--2.0-5F7012"></a>
  <img alt="Platform: Linux x86_64" src="https://img.shields.io/badge/platform-Linux%20x86__64-26292E">
  <img alt="Guests: macOS Tahoe, Sequoia, Sonoma" src="https://img.shields.io/badge/macOS-Tahoe%20%C2%B7%20Sequoia%20%C2%B7%20Sonoma-3A3E45">
</p>

<p align="center">
  <a href="#install">Install</a> ·
  <a href="#first-start">First start</a> ·
  <a href="#using-quince">Using Quince</a> ·
  <a href="#command-line">Command line</a> ·
  <a href="#troubleshooting">Troubleshooting</a> ·
  <a href="docs/limitations.md">Known limits</a>
</p>

Quince runs macOS in a KVM virtual machine on your Linux desktop and shows each macOS app in **its own Linux
window**, next to your Linux apps. Mac apps get launchers in the GNOME app grid, share your clipboard and folders,
and on macOS Tahoe draw with Metal through the reims GPU. A `quince` command runs anything in macOS from your Linux
terminal, Xcode builds included.

Quince does not include macOS: setup downloads it from Apple. It is **not affiliated with, authorized by or endorsed
by Apple Inc.** Read [docs/LEGAL.md](docs/LEGAL.md) before you install.

## Screenshots

<table>
  <tr>
    <td width="50%"><img src="docs/media/screens/setup.png" alt="Quince setup: the welcome step"><br><sub><b>Setup.</b> A few minutes once, then Mac apps just open.</sub></td>
    <td width="50%"><img src="docs/media/screens/library.png" alt="The Quince Manager library with Safari, TextEdit and App Store"><br><sub><b>Your Mac apps.</b> Click one and it opens in its own window.</sub></td>
  </tr>
  <tr>
    <td width="50%"><img src="docs/media/screens/settings-resources.png" alt="Settings: memory, CPU cores and graphics mode"><br><sub><b>Resources.</b> Memory, cores and graphics for macOS.</sub></td>
    <td width="50%"><img src="docs/media/screens/settings-appearance.png" alt="Settings: theme, style, accent colour and Mac app size"><br><sub><b>Appearance.</b> Light or dark, styles and accent colours.</sub></td>
  </tr>
</table>

## Features

- **Mac apps in Linux windows.** Each Mac app opens in its own GNOME window, with launchers in the app grid you can
  pin to the dash.
- **Metal on Tahoe.** macOS Tahoe 26 draws with Metal through the reims GPU. Sequoia 15 and Sonoma 14 run on a
  simpler display without Metal.
- **The Manager.** A library of your Mac apps, macOS setup, settings and several macOS instances, in one window.
- **The `quince` command.** Runs macOS commands from Linux, like `wsl.exe` on Windows: shells, scripts, `xcodebuild`.
- **Shared folders and clipboard.** Linux folders show up in macOS. Text copies both ways, and you can drag files
  onto a Mac window.
- **Instances.** Snapshots, clones, export and import of whole macOS machines.
- **One file.** A single AppImage, no root after one-time host setup.

## Requirements

- A 64-bit Intel or AMD PC with hardware virtualisation (KVM): `/dev/kvm` exists and you are in the `kvm` group.
- **Ubuntu 24.04 or newer** (glibc 2.39), on a **GNOME Wayland** session for Mac windows. Choose "Ubuntu on Wayland"
  at the login screen; NVIDIA laptops start Xorg by default. On Xorg the Manager and command line still work.
- 16 GB of RAM or more is comfortable, and enough free disk for the macOS download and its disk. Setup checks the
  space first and tells you how much it needs.
- These packages:

  ```bash
  sudo apt install libwebkitgtk-6.0-4 libadwaita-1-0 libvulkan1 libxkbcommon0 libusb-1.0-0 openssh-client
  ```

- A host with an AMD GPU needs Linux 7.2 or later.

## Install

The step-by-step guide, with troubleshooting, is [docs/INSTALL.md](docs/INSTALL.md). In short:

1. Download `Quince-<version>-x86_64.AppImage`, `SHA256SUMS-<version>.txt` and `SHA256SUMS-<version>.txt.asc`
   from the [latest release](https://github.com/xzZero/Quince/releases).
2. Check the download. From 0.2.0 on, the checksum file is signed with the Quince release key
   ([packaging/release-key.asc](packaging/release-key.asc), fingerprint
   `F3C6 D46E 8E93 50E0 5D8F  7C4C 6E48 0CC9 AD6F DAF8`):

   ```bash
   gpg --import release-key.asc
   gpg --verify SHA256SUMS-<version>.txt.asc SHA256SUMS-<version>.txt
   sha256sum -c SHA256SUMS-<version>.txt --ignore-missing
   ```

   `gpg --verify` must say "Good signature" from that fingerprint. Get `release-key.asc` from this repository
   and compare the fingerprint above with the one in [SECURITY.md](SECURITY.md).

3. Install it for your user:

   ```bash
   chmod +x Quince-<version>-x86_64.AppImage
   ./Quince-<version>-x86_64.AppImage install
   ```

   This copies the AppImage into your home folder, adds the `quince` command to `~/.local/bin`, adds Quince to
   the app grid and sets up the `quinced` background service.

4. Check the host:

   ```bash
   quince check
   ```

   It lists anything still missing, such as a package or the `kvm` group.

No FUSE on your system? Use `./Quince-<version>-x86_64.AppImage --appimage-extract-and-run install`.

## First start

1. Open **Quince** from the app grid.
2. Pick a macOS version (Tahoe is recommended) and accept Apple's licence. Quince downloads macOS from Apple and
   installs it. This takes a while; you can leave it running.
3. When setup finishes, the Manager shows your Mac apps. Click one to open it in its own window.

Prefer the terminal? `quince --install --accept-license` installs macOS Tahoe without the setup window.

## Using Quince

**Open Mac apps.** Click an app in the Manager, or find it in the GNOME app grid and pin it to the dash. The first
app after macOS starts can take up to a minute to appear.

**Install Mac apps.** Click **Install app** in the Manager, or drop a `.dmg`, `.pkg`, `.zip` or `.app` onto it, or
double-click one in Files. The app lands in the app grid and opens in its own window.

**Share files.** Add Linux folders in **Settings › Storage › Shared folders**. They appear in macOS; drag files from Files onto
a Mac window to hand them to the app.

**Clipboard.** Copy text in Linux and paste it in macOS, and the other way round.

**Settings.** Open **Settings** in the Manager for memory, cores, disk size, shared folders, keyboard, mouse (scroll
direction included) and USB devices. Every setting also works from the terminal, see
[docs/settings.md](docs/settings.md):

```bash
quince --config set input.scrollDirection natural
quince --set-resources --memory 12G --cpus 6 --restart
```

**Stop macOS.** macOS keeps running in the background when you close Mac windows. Shut it down with
`quince --shutdown`.

## Command line

```bash
quince                         # a macOS login shell
quince sw_vers                 # run one command in macOS
quince --cd ~/project make     # run in a Linux folder shared with macOS
quince --status                # is macOS running?
quince --list -v               # your macOS instances
quince --devtools --accept-license   # Xcode Command Line Tools and MacPorts
quince xcodebuild -scheme App build  # build with Xcode from Linux
quince --shutdown              # shut macOS down
```

`quince --help` lists everything: instances, snapshots, clones, export and import, disk and storage moves,
keychains for code signing, and Xcode installs.

### A macOS terminal

Quince has no terminal app of its own. There are three ways to get a macOS shell:

- **Your Linux terminal.** Type `quince` in GNOME Terminal or any other terminal. Colours, resizing and Ctrl+C
  work as in a local shell.
- **The Quince shell launcher.** Run `quince --integrate` once. It adds **Quince (macOS shell)** to the app grid,
  which opens your desktop's terminal with a macOS shell, and an ssh entry, so `ssh quince-guest` and tools that use
  ssh (such as VS Code Remote-SSH) reach macOS. `quince --integrate --remove` takes both away. The launcher is
  tested on GNOME only.
- **macOS Terminal.** Open **System Apps › Terminal** in the Manager. It opens in its own window, like any Mac app.

## Update and uninstall

- **Updates:** Quince checks GitHub once a day for a newer release and the Manager shows "Quince X.Y.Z is
  available" with **Update**, **Later** and **What's new**. From a terminal: `quince --update` installs it,
  `quince --update --check` only reports, and `quince --update --rollback` goes back to the version before.
  Quince first downloads the update and checks it: the owner's signature on its `SHA256SUMS` must verify against the
  release key built into Quince, and the AppImage must match its checksum; otherwise nothing changes. It then
  replaces Quince and restarts its service only when no macOS runs and nothing else is busy. While macOS runs, the
  update waits and applies when macOS next shuts down, so open Mac apps are never closed. Your macOS and its data
  are kept. The check is one request to `api.github.com` with the User-Agent `Quince/<version>`, nothing else; turn
  the daily check off in Settings › General or with `quince --config set update.check off` (`quince --update` still
  checks when you run it). The download comes from `github.com/xzZero/Quince/releases/download/`, over https only,
  and follows at most 3 redirects, each checked before it is followed, only to GitHub's file host
  (`*.githubusercontent.com`). You can still update by hand: download the new AppImage, check it as in
  [Install](#install), and run `install` again.
- **If Quince won't start after an update**, the version before it is kept beside it. Go back with that one:

  ```bash
  ~/.local/share/quince/app/Quince.AppImage.prev update --rollback
  systemctl --user restart quinced
  ```

  or by hand: `mv ~/.local/share/quince/app/Quince.AppImage.prev ~/.local/share/quince/app/Quince.AppImage`.
- **Release key expiry.** The release key expires on 2029-12-12. It will be extended, and an update carrying the
  extended key released, before that date, so installed copies keep updating.
- **Uninstall:** `./Quince-<version>-x86_64.AppImage uninstall` removes Quince and keeps your macOS machines.
  `uninstall --purge` deletes them too.

## Troubleshooting

- **`quince check`** names missing packages, permissions and host problems.
- **Save a diagnostic report** with `quince --export-diagnostics`. It writes an archive to `~/Downloads` with the
  logs and setup state. Passwords and keys are never included. Attach it when you report a problem.
- **No Mac windows?** Make sure you are on a GNOME Wayland session (`echo $XDG_SESSION_TYPE` prints `wayland`).
- **The service stops when you log out.** Keep it running with `loginctl enable-linger $USER`.
- Known problems and workarounds: [docs/limitations.md](docs/limitations.md). Release notes:
  [docs/release](docs/release).

## Status

Quince is young. Expect bugs, and keep backups of anything in macOS you cannot lose. The iOS Simulator is
experimental and not usable yet. Experimental features are off by default; the release notes say how to try them.

## Credit

Quince is a port of WSMac to Linux, itself a fork of [WSM](https://github.com/mxhm11cr/WSM) (Windows Subsystem for
macOS) by mxhm11cr and the WSM contributors, licensed under Apache-2.0. Quince is not affiliated with or endorsed by
the WSM or WSMac projects or their authors. It uses QEMU and the reims-vgpu GPU stack. See [NOTICE](NOTICE) and
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

## Contributing, support and security

See [CONTRIBUTING.md](CONTRIBUTING.md), [SUPPORT.md](SUPPORT.md), [SECURITY.md](SECURITY.md) and
[CODE_OF_CONDUCT.md](CODE_OF_CONDUCT.md).

## License

Quince, WSMac and WSM code and documentation: [Apache-2.0](LICENSE), unless a file says otherwise. Third-party
components keep their own licences: see [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md). macOS and Apple are
trademarks of Apple Inc.; see [docs/LEGAL.md](docs/LEGAL.md).
