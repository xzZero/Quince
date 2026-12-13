# Installing Quince

This guide takes you from a fresh Ubuntu machine to Mac apps in their own windows. It covers checking what your
computer needs, downloading and verifying Quince, installing it, setting up macOS, everyday maintenance (updates,
uninstalling) and what to do when something goes wrong. The short version is in the [README](../README.md); this
is the long one. Quince is not affiliated with Apple; read [LEGAL.md](LEGAL.md) before you install.

## 1. Check your computer

| You need | How to check |
| --- | --- |
| A 64-bit Intel or AMD PC with hardware virtualisation (KVM) | `ls -l /dev/kvm` shows the device |
| Your user in the `kvm` group | `id -nG` lists `kvm`. If not: `sudo usermod -aG kvm $USER`, then log out and back in |
| Ubuntu 24.04 or newer (glibc 2.39, `GLIBCXX_3.4.32`) | `lsb_release -d` |
| A **GNOME Wayland** session, for Mac windows | `echo $XDG_SESSION_TYPE` prints `wayland`. At the login screen choose "Ubuntu on Wayland" (NVIDIA laptops start Xorg by default). On Xorg the Manager and the command line still work, but Mac apps get no windows. |
| RAM | 16 GB or more is comfortable. Setup chooses the memory and cores for macOS from what your computer has; you can change them later (Settings › Resources). |
| Free disk | Enough for the macOS download and its disk. Setup measures this first and tells you how much it needs. |
| Linux kernel | Below 7.2, the AppImage keeps guest memory on 4 KiB pages; this is tested on 7.0.0-34 and 7.0.0-44 (L-801). **With an AMD GPU you need Linux 7.2 or later** (L-804). `uname -r` shows your kernel. |

Install the libraries Quince uses from your system (they are not bundled, L-803):

```bash
sudo apt install libwebkitgtk-6.0-4 libadwaita-1-0 libvulkan1 libxkbcommon0 libusb-1.0-0 openssh-client
```

**Graphics.** macOS runs with Metal on Tahoe (the reims GPU); Sequoia and Sonoma use a simpler display without Metal
(L-340, L-403). If your computer has both an Intel GPU and an older NVIDIA GPU (GeForce GTX 900, Quadro M), use the
Intel GPU for the iOS Simulator (Settings › Resources › Graphics); see L-343.

## 2. Download and verify

From the [latest release](https://github.com/xzZero/Quince/releases/latest), download into one folder:

- `Quince-<version>-x86_64.AppImage`
- `SHA256SUMS-<version>.txt`
- `SHA256SUMS-<version>.txt.asc`

and the release key [`packaging/release-key.asc`](../packaging/release-key.asc) from this repository.

Verify the signature, then the checksum:

```bash
gpg --import release-key.asc
gpg --verify SHA256SUMS-<version>.txt.asc SHA256SUMS-<version>.txt
sha256sum -c SHA256SUMS-<version>.txt --ignore-missing
```

- `gpg --verify` must print **Good signature** and the key's fingerprint must be
  `F3C6 D46E 8E93 50E0 5D8F  7C4C 6E48 0CC9 AD6F DAF8`, the same one listed in [SECURITY.md](../SECURITY.md).
  A warning that the key "is not certified with a trusted signature" is normal unless you have signed the key
  yourself; the fingerprint is what you compare.
- `sha256sum -c` must print `Quince-<version>-x86_64.AppImage: OK`.

If either check fails, do not run the download; report it as [SECURITY.md](../SECURITY.md) describes.

## 3. Install

```bash
chmod +x Quince-<version>-x86_64.AppImage
./Quince-<version>-x86_64.AppImage install
```

Install works for your user only and needs no `sudo`. It creates:

| What | Where |
| --- | --- |
| The installed AppImage | `~/.local/share/quince/app/Quince.AppImage` |
| Commands `quince`, `quince-launch`, `quince-manager`, `quince-debug` | `~/.local/bin/` (links to the AppImage) |
| The background service `quinced` | `~/.config/systemd/user/quinced.service`, started for you |
| The app-grid entry **Quince** | `~/.local/share/applications/` |

Your macOS machines, logs and caches live under `~/.local/share/quince/`; settings in
`~/.config/quince/quince.conf` (see [settings.md](settings.md)).

**No FUSE?** Use `./Quince-<version>-x86_64.AppImage --appimage-extract-and-run install`. The installed service then
also extracts itself at each start.

Check the host:

```bash
quince check
```

It names anything still missing: a package, the `kvm` group, the session type. Fix what it lists and run it again
until it is clean. (If `quince` is not found, `~/.local/bin` is not on your `PATH` yet: log out and back in.)

## 4. Set up macOS

1. Open **Quince** from the app grid. The Manager opens on setup.
2. Pick a macOS version. **Tahoe** is recommended (Metal graphics). Accept Apple's licence.
3. Quince downloads macOS from Apple and installs it. This takes a while; you can leave it running.
4. When setup finishes, the Manager shows your Mac apps. Click one to open it in its own window. The first app after
   macOS starts can take up to a minute to appear.

From a terminal instead: `quince --install --accept-license` installs macOS Tahoe without the setup window.

## 5. Recommended after setup

- **Keep the service running after you log out** (otherwise `quinced` stops with your last session, L-102):

  ```bash
  loginctl enable-linger $USER
  ```

- **Let the command line read your Mac files and shared folders** (L-201). Run `quince --enable-file-access`. It
  opens System Settings in macOS; there, in **Privacy & Security › Full Disk Access**, click **+**, press
  **Cmd+Shift+G**, enter `/usr/libexec/sshd-keygen-wrapper`, click **Open** and switch it on. On macOS versions that
  show it, **General › Sharing › Remote Login (i) › Allow full disk access for remote users** does the same. macOS
  asks for the Mac password. The command waits for the change; if it gives up first, run it again and it reports
  `on`. No restart is needed.
- **Resources:** Settings › Resources, or `quince --set-resources --memory 12G --cpus 6 --restart`.
- **Developer tools:** `quince --devtools --accept-license` installs the Xcode Command Line Tools and MacPorts.
- **Mac shell in the app grid and `ssh quince-guest`:** `quince --integrate` (`--integrate --remove` undoes it).
- **Display scaling:** Mac windows are sharp at 100 %. At 125–200 % GNOME scaling they look soft (L-813).

## 6. Updates

Quince checks GitHub once a day and the Manager shows **"Quince X.Y.Z is available"** with **Update**, **Later** and
**What's new**. From a terminal:

```bash
quince --update --check     # only report
quince --update             # download, verify, install
quince --update --rollback  # go back to the version before
```

- Every update is verified before anything changes: the owner's signature on its `SHA256SUMS` must match the release
  key built into Quince, and the AppImage must match its checksum.
- It applies only when no macOS runs and nothing else is busy. While macOS runs it waits and applies when macOS
  next shuts down, so open Mac apps are never closed. Your macOS and its data are kept.
- After an update, close and reopen the Manager to get its new interface; it keeps working in the meantime.
- Turn the daily check off with `quince --config set update.check off` (Settings › General). `quince --update` still
  works. Pre-releases are offered only with `quince --config set update.channel prerelease`.
- If Quince does not start after an update, the version before is kept beside it:

  ```bash
  ~/.local/share/quince/app/Quince.AppImage.prev update --rollback
  systemctl --user restart quinced
  ```

- Updating by hand works too: download and verify the new AppImage (step 2) and run `install` again.

## 7. Uninstall

```bash
./Quince-<version>-x86_64.AppImage uninstall          # removes Quince, keeps your macOS machines
./Quince-<version>-x86_64.AppImage uninstall --purge  # also deletes them (asks you to type DELETE)
```

`--purge --yes` skips the question, for scripts. Uninstall also removes the `quince-guest` ssh entry and any update
files waiting to be applied.

## 8. Troubleshooting

| Problem | What to do |
| --- | --- |
| Something is missing or wrong on the host | `quince check` |
| You want help | `quince --export-diagnostics` writes an archive to `~/Downloads` (logs and setup state; never passwords or keys). Attach it, with `quince check` output, to an issue. |
| No Mac windows | Check `echo $XDG_SESSION_TYPE` is `wayland`; log in with "Ubuntu on Wayland". |
| Quince stops when you log out | `loginctl enable-linger $USER` |
| Mac windows show garbage, the Manager says "The graphics device stopped working" | Click **Restart macOS** (or `quince --shutdown`, then open an app). On an older NVIDIA GPU, use the Intel GPU (L-343). |
| Is macOS running? | `quince --status` |
| Service logs | `journalctl --user -u quinced`, and `~/.local/share/quince/logs/` |

All known limits, with workarounds: [limitations.md](limitations.md). Release notes: [release/](release/).
