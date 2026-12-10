# WSMac 0.1.0 alpha: release notes

**Status: alpha.** This is an early test build. Expect bugs, and do not keep data in macOS that you
cannot lose.

## What WSMac is

WSMac runs macOS on a Windows PC and shows each macOS app in its own Windows window, in the
spirit of WSL (Windows Subsystem for Linux). macOS runs in QEMU with Windows Hypervisor Platform
(WHPX) acceleration and the reims-vgpu graphics stack, which gives the guest Metal 3 on a Vulkan
GPU.

WSMac is a fork of [WSM](https://github.com/mxhm11cr/WSM) (Windows Subsystem for macOS) 0.2.6 by
mxhm11cr and the WSM contributors.

- WSMac is an independent project. It is **not affiliated with, authorized by, sponsored by or
  endorsed by Apple Inc.**
- WSMac is **not affiliated with or endorsed by the WSM project** or its author.
- WSMac does not include macOS. During setup, your PC downloads macOS directly from Apple. Apple's
  macOS licence applies to you, and it may not permit macOS on non-Apple hardware. Read
  [docs/LEGAL.md](../LEGAL.md) before you install.

## Requirements

| Item | Requirement |
| --- | --- |
| Windows | Windows 10 22H2 (build 19045) or later, or Windows 11, 64-bit. Earlier Windows 10 builds are not supported. |
| Virtualization | Virtualization (Intel VT-x or AMD-V) on in the PC's firmware, and the Windows feature **Windows Hypervisor Platform** on (Control Panel > Programs > Turn Windows features on or off). |
| Memory | 16 GB RAM recommended. Setup picks the macOS memory for your PC. macOS gets at least 4 GB, and WSMac keeps at least 4 GB for Windows, so 8 GB is the lowest that can work. WSL2, Docker and other virtual machines take memory too; stop them if setup reports too little memory (L-05). |
| Disk | About 60 GB free on the drive you choose for the macOS storage: about 20 GB for the macOS download and about 40 GB for the installed system. The macOS disk grows as you use it, up to its size (128 GB by default). Use an internal NTFS drive; an SSD is much faster. |
| Network | Internet access during setup. The macOS download from Apple is about 20 GB. |
| GPU | A GPU with a current Vulkan driver. Tested: Intel UHD 630 and NVIDIA GeForce GTX 1050 Ti (Pascal, driver 560.94). Other GPUs are not tested yet. If one GPU refuses to start macOS, WSMac tries the next one, and you can pick the GPU in Settings > Resources. |

Setup takes about 1.5 to 2 hours, most of it for the download and the macOS install.

## What's new compared with WSM 0.2.6

### Runs beside WSM

- WSMac uses its own names, folders, ports and files, so it installs and runs beside WSM. Only one
  of the two macOS VMs can run at a time on most PCs, because of memory.

### Security

- Every call to WSMac's local service needs a per-install token, protected with Windows DPAPI.
  Requests from other origins and from inside macOS are refused.
- macOS sees only the folders you share. By default that is one folder, `WSMac-share` (on `H:` if
  you have it, else on the data drive). Whole drives are shared only when you choose them, and a
  read-write drive asks first. `C:` is never shared automatically.
- WSMac's own files, tokens, keys and the Windows Startup folders are never served to macOS, even
  inside a shared drive.
- The macOS password and SSH key are protected with DPAPI. The macOS host key is pinned.
- Clipboard sharing skips content that Windows marks as private, such as copied passwords.
- The updater checks the tag, the download address, a published SHA-256 and the installer's
  signature. Updates stay turned off in this alpha.

### The `wsmac` command line (like `wsl.exe`)

- `wsmac <command>` runs a command in macOS from cmd, PowerShell or Windows Terminal, in the
  matching folder when you start it inside a shared folder. `wsmac --cd <folder>` picks the folder.
- Ports that a program opens in macOS (for example `npm run dev` on port 3000) open on
  `localhost` on Windows.
- `code .` and `explorer.exe .` in macOS open VS Code and Explorer on Windows (interop).
- `wsmac --integrate` adds a "WSMac (macOS)" profile to Windows Terminal and a `wsmac` host for
  VS Code Remote-SSH.
- `wsmac --status`, `--shutdown`, `--terminate`, `--version` and `wsmac --help` for the rest.
- The installer puts `wsmac` on your user PATH.

### macOS instances and versions

- Several macOS instances, as in WSL: `wsmac -l -v` lists them, `--set-default`, `--export`,
  `--import` and `--unregister` manage them. One instance runs at a time.
- An export (`--export`) holds the whole macOS disk, with the account, its files and the
  auto-login password (obfuscated in `/etc/kcpassword`), plus host paths and the MAC address in
  `vm.toml`. Keep exports private.
- `wsmac --install --version <name> --accept-license` installs macOS with no window and no
  questions.
- macOS Tahoe 26, Sequoia 15 and Sonoma 14 are supported (`--version tahoe`, `sequoia` or `sonoma`;
  Tahoe is the default). Sequoia 15.8.3 and Sonoma 14.8.9 were installed end to end on the test PC,
  with Metal 3 on a GeForce GTX 1050 Ti.

### Setup and graphics

- Setup sends its Recovery commands on a small virtual USB stick and checks each step, instead of
  typing long scripts. A stalled step now ends with a clear error within minutes instead of
  hanging.
- The disk for macOS is picked by its exact size before it is erased.
- First-boot setup reaches macOS Recovery reliably, and Try again keeps an already installed macOS.
- NVIDIA GeForce GTX 10-series (Pascal) GPUs now work: the bundled QEMU carries a fix to the
  metal2vulkan graphics translator. Every release ships one exact, reproducible QEMU build
  (SHA-256 `45e34d4a…bddb8c`); packaging refuses any other.
- If a GPU refuses to start macOS, WSMac falls back to the next GPU.

### Settings (like WSL)

- A `%USERPROFILE%\.wsmacconfig` file, like `.wslconfig`, and matching pages in Settings: shared
  folders, localhost forwarding and excluded ports, proxy, interop, the default macOS user.
  Details: [docs/settings.md](../settings.md).
- Proxy: by default `wsmac` sessions and macOS use the Windows proxy.
- Guided file access: right after setup, WSMac offers to open the one macOS switch that lets
  `wsmac` read your shared folders (see L-314 below).

### Storage, disk, memory and CPU

- **Move storage:** Settings > Storage or `wsmac --move-storage <folder>` moves macOS to another
  drive. The copy is hash-checked, can be cancelled, and resumes after a crash. The old copy stays
  until you delete it.
- **Grow the disk:** Settings > Storage or `wsmac --resize-disk <size>`. macOS takes the new space
  at its next sign-in. Disks never shrink; "Free up space" returns unused space to Windows.
- **Memory and CPU:** change them in Settings > Resources and save for the next start, or save and
  restart macOS. If macOS does not start with the new memory, WSMac starts it again with the old
  values.

### A new look

- New Settings pages in a Fluent style (Windows 11 look), with light, dark and follow-Windows
  themes and an accent colour.

## How to install

1. Download `WSMac-Setup-0.1.0-alpha.1.exe` and `SHA256SUMS-0.1.0-alpha.1.txt` from the release
   page. (The exact version in the file names may differ.)
2. Check the download. In PowerShell:
   `Get-FileHash .\WSMac-Setup-0.1.0-alpha.1.exe -Algorithm SHA256`. The hash must equal the line
   for that file in `SHA256SUMS`.
3. Run the installer. It installs for your Windows account only, into
   `%LOCALAPPDATA%\Programs\WSMac`, and needs no administrator rights. The installer is not
   code-signed yet, so Windows SmartScreen may warn: choose "More info", then "Run anyway", only
   if the hash matched.
4. Start WSMac. In the setup window, choose where to store macOS, read the licence notes, and
   select Install. Leave the PC on until it says "macOS is ready".
5. When asked, turn on file access (L-314), or skip it and do it later in Settings > Storage.
6. Open a new console and run `wsmac uname -a` to try the command line.

A portable build (`WSMac-0.1.0-alpha.1-win64.zip`) is also attached. It keeps its data in its own
folder.

To uninstall, use Windows Settings > Apps. Uninstall has not been tested on many PCs yet: export
any macOS instance you want to keep first (`wsmac --export <name> <file.tar>`).

## Known issues

Each issue has its number in the project's limitations list.

- **L-224: macOS can stop during a cold start on Windows 10 and is restarted automatically.**
  QEMU sometimes ends with `WHPX: Unexpected VP exit code 4` while macOS boots. WSMac restarts it
  by itself, so you get macOS, but the start takes longer (seen in about 1 of 9 cold starts on the
  test PC). The fix is ready but ships after the alpha.
- **L-314: `wsmac` cannot read your shared folders until you turn on one macOS switch.** macOS
  privacy protection blocks command-line sessions from the shared folders, Desktop, Documents and
  Downloads. Allow it once in macOS: open System Settings > Privacy & Security > Full Disk
  Access, select +, press Cmd+Shift+G, enter `/usr/libexec/sshd-keygen-wrapper`, select Open,
  and turn its switch on. If your macOS shows "Allow full disk access for remote users" under
  General > Sharing > Remote Login (i), that switch does the same. WSMac opens the Full Disk
  Access page for you (after setup, in
  Settings > Storage, or with `wsmac --enable-file-access`), but it never changes the switch
  itself. With the switch on, any SSH login to that Mac can read all of its files; only this PC
  can log in, with WSMac's key.
- **L-313: on Sequoia 15 and Sonoma 14, clicks on a window's close and other title-bar buttons
  may miss.** WSMac still uses Tahoe's window shape on every version. Use the app's menu or Cmd+W
  in the window instead.
- **L-317: the `wsmac` SSH entry and the Windows Terminal profile work with one instance only.**
  `wsmac --integrate` writes the keys of the default instance. After you change the default with
  `--set-default`, run `wsmac --integrate` again.
- **L-319: all instances share one app list.** A Sequoia or Sonoma instance can list Tahoe's apps
  and versions; an app that does not exist on that version does not open.
- **One macOS at a time (L-05, L-301).** Only one instance runs at a time, and on a 16 GB PC WSM
  and WSMac cannot run their VMs together. If WSMac refuses to start macOS with the message below
  although nothing runs, a file left by a crash is in the way (L-301): start the
  instance it names once, which clears the file.

  The message is: `Stop <name> first: only one macOS runs at a time.`
- **L-20: the first app you open right after setup may close without showing a window.** Open it
  again.
- **L-316: most settings apply the next time macOS starts.** Settings says so next to each one.
  Shut macOS down in Settings, then open an app or run `wsmac`.
- **L-119: Alt+F4 and closing from the taskbar may not close a Mac app window.** Use the red close
  button in the window.
- **L-227: Ctrl+C does not stop `wsmac` when it runs from Git Bash.** Use cmd, PowerShell or
  Windows Terminal.
- **L-231: an `ssh wsmac` session (VS Code Remote-SSH) can hang if macOS drops it.** Close the
  window; VS Code reconnects.
- **L-229: right after macOS starts, the first dev server can take about 2.5 minutes to answer** on
  `localhost`. Later starts are quick.
- **L-110: the "Windows Desktop", "Documents" and "Downloads" links in the Mac home folder are gone
  by default**, because those folders are not shared. Share `C:\Users\<you>` (or a narrower
  folder) in Settings to get them back.
- **L-211: do not share `C:` read-write.** macOS could then change programs that Windows runs, such
  as VS Code. Keep `C:` unshared or read-only.
- **L-111: clipboard privacy is not tested with password managers yet.** If you use one, turn
  clipboard sharing off in Settings.
- **L-113: data folders with very long paths fail** unless Windows long paths are turned on. Keep
  the path under 260 characters.
- **L-315: the proxy setting does not follow "Automatically detect settings" (WPAD)** in Windows.
  Set the proxy by hand in Settings > Network if you need one.
- **L-809: `wsmac` is not found right after install** in consoles that were already open. Open a
  new one. If PowerShell is blocked on your PC, add WSMac's `bin` folder to your PATH by hand; the
  installer shows the folder.
- **L-115: updates are turned off.** Install a new release by hand.
- **L-320: an imported instance keeps its source's macOS account.** Run `wsmac --repair <name>`
  after `--import`, so WSMac can sign in to it; until then the source's key still works in it.
  The repair of an import is not tested yet: if macOS then stops at the login window, sign in
  once with the source instance's password. An instance whose export did not name its macOS
  version shows "unknown" in `wsmac -l -v` and "macOS (version unknown)" in WSMac.
- **New and less tested:** storage move, disk grow, memory and CPU restart, instance export and
  import (L-305), the GPU fallback (L-307) and the new Recovery setup steps (L-306) are covered by automated tests but have had little
  or no testing on a real macOS VM yet.
- **L-14: WSMac and WSM share one GPU cache folder** (`%LOCALAPPDATA%\reims-vgpu`). No problem is
  known.
- **L-12: the only full quit is the tray menu** ("Quit WSMac completely").

Not in this alpha: the iOS Simulator, the macOS developer tools setup, and the performance and
input work planned for later releases.

## How to report a bug

Open an issue at <https://github.com/xzZero/WSMac/issues>. Include:

- your Windows version (`winver`), CPU, RAM and GPU;
- what you did, what you expected, and what happened;
- the diagnostic report from Settings > Developer (check it for anything private first).

Do not report security problems in a public issue; see [SECURITY.md](../../SECURITY.md).

> **Note for the owner:** the repository `xzZero/WSMac` is private for now, so only invited users
> can open issues. Before you publish the alpha, either make the repository public or name another
> place for reports, and remove this note. `.github/ISSUE_TEMPLATE/config.yml` still links WSM's
> Discord (L-17).

## Licences and notices

- WSMac's own code: Apache-2.0 ([LICENSE](../../LICENSE), [NOTICE](../../NOTICE)).
- Third-party parts (QEMU, reims-vgpu, metal2vulkan, EDK2, WebView2 and others) keep their own
  licences: see [THIRD_PARTY_NOTICES.md](../../THIRD_PARTY_NOTICES.md) and
  [LICENSES/](../../LICENSES).
- Some of them are GPL or LGPL. Their source code and WSMac's patches are in
  `WSMac-0.1.0-alpha.1-gpl-sources.zip`, attached to the same release; its `SOURCES.txt` lists
  each part and revision.
- Apple, macOS and other names are trademarks of their owners; see
  [docs/LEGAL.md](../LEGAL.md).
