# Quince settings

Quince keeps its settings in three places, like WSL:

- **Settings in the Quince window** (the gear button). Most of these are also in the file below.
- **`$XDG_CONFIG_HOME/quince/quince.conf`** (`~/.config/quince/quince.conf` when `XDG_CONFIG_HOME`
  is unset), a text file like `.wslconfig`. Use `[section]` lines and `key = value` lines. A line
  starting with `#` or `;` is a comment. When a value is wrong, Quince keeps the default and shows a
  warning (Settings > Developer, and on the setting's page). Settings and `quince --config` change
  only the line for the setting you change, so your comments and other lines stay. The file is read
  on each use; there is no reload step.
- **State files** under `<data root>/runtime/config/` for settings that are not in the file (theme,
  idle shutdown, clipboard, shared folders), and **reims-ctl** for the settings of a macOS instance
  (memory, cores, GPU, disk, SSH port).

Each setting applies at one of these times:

- **Now**: at once.
- **Next start**: the next time macOS starts. When macOS runs, Settings shows a banner with
  "Restart macOS". You can also use Shut down in Settings, then open a Mac app or run `quince`.
- **Job**: a background job with progress and Cancel.

Every Settings route needs Quince's API token (the Manager window adds it; the page never sees it),
is never reachable from macOS, and refuses a body that is not JSON (415). Each value is checked:
types, ranges and lists of allowed values. A refused value gets 400 with the reason. A `POST`
answers `{"ok": true, "applies": "now" | "next-start"}`, or `{"ok": false, "error": "..."}`; the
badge next to a setting comes from that answer.

## General

| Setting | Where | Default | Effect |
| --- | --- | --- | --- |
| Start Quince at login | Settings > General | Off | Turns the systemd user unit on or off (`systemctl --user enable` or `disable quinced.service`). The unit's enabled state is the setting; there is no other file. Now. |
| Share the clipboard with Mac apps | Settings > General | On | Copy in Linux, paste in Mac apps, and back. Stored as the state file `clipboard-off`. Now. |
| Free memory when idle | Settings > General | Off | Shuts macOS down 10 minutes after the last Mac app closes, instead of pausing it. This gives its memory back to Linux; the next app takes longer to open. Settings recommends it on a computer with 8 GB or less. Stored as the state file `idle-shutdown`. Now. |
| Open .dmg and .pkg files with Quince | Settings > General | Off | The `xdg-mime default` lines that Quince owns, plus the state file `file-associations`. Now. If quinced cannot change them, the switch shows the error and goes back to the real state. |

Quince keeps running in the background while Mac apps are open. Use Quit Quince in the library
header (or `quince --quit`) to shut macOS down and stop `quinced`.

## Appearance

| Setting | Where | Default | Effect |
| --- | --- | --- | --- |
| Theme | Settings > Appearance | Follow GNOME | Light, Dark or Follow GNOME (the desktop's light or dark style). Stored in the state file `theme`. Now. |
| Style | Settings > Appearance | Orchard | The Manager's colours: Orchard, Pear, Graphite, Evergreen or High contrast (black and white, 2 px borders), each in light and dark. Independent of the theme; Mac app windows keep their own look. Stored with the theme (`style=`); an unknown value reads as Orchard. Now. |
| Accent colour | Settings > Appearance | GNOME accent | The GNOME accent (GNOME 47 and later), or a preset `#rrggbb`, for switches, main buttons and the selected page. With a style other than Orchard, GNOME accent keeps the style's own accent; a preset still replaces it. Quince lightens or darkens it until it is readable. Stored with the theme. Now. |
| Mac app size | Settings > Appearance | Auto | Auto follows GNOME's scale; a fixed value (100 % to 250 % in 25 % steps) multiplies it (the API also takes 275 % and 300 %). Stored in the state file `ui-scale`. Now. |

## Keyboard

The keyboard settings are in Settings > Keyboard and in the `[keyboard]` section of `quince.conf`.
They are the same for every macOS instance, because they describe your keyboard, not the Mac. A
change from Settings applies at once, without a macOS restart. A change made in the file applies
when a Mac app window next gets focus.

| Setting | Where | Default | Effect |
| --- | --- | --- | --- |
| `[keyboard] preset` | Settings > Keyboard ("Layout"), `quince.conf` | `pc-style` | `pc-style`: Ctrl sends Command, the Super key sends Control and Alt sends Option, so Ctrl+C copies as on a PC. `mac-style`: the Mac layout. Ctrl sends Control, the Super key sends Command and Alt sends Option, so Ctrl+C is Control+C and copy is Super+C. Choosing `mac-style` in Settings also turns on `captureSystemKeys` (if it was off), so Super+V and other Super+letter shortcuts reach macOS; you can turn it off again. Going back to `pc-style` does not turn it off. A file edited by hand is left as it is. |
| `[keyboard] leftCtrl`, `rightCtrl`, `leftSuper`, `rightSuper`, `leftAlt`, `rightAlt`, `capsLock` | Settings > Keyboard ("Keys"), `quince.conf` | `default` | What this key sends to macOS instead of the preset's choice: `command`, `control`, `option`, `capsLock`, `escape` or `none` (nothing). `default` follows the preset. At least one key must send Command. A change that leaves none is refused (400), and a file that leaves none gets a warning and uses the preset. |
| `[keyboard] translateShortcuts` | Settings > Keyboard ("Ctrl shortcuts as Command"), `quince.conf` | `false` | `true`: when a Ctrl key sends Control (as in `mac-style`), Ctrl plus C, V, X, Z, A, S, F, W, T, N or Q sends Command instead, so PC habits keep working. Other Ctrl shortcuts, such as Ctrl+arrow for Spaces, stay Control. AltGr is never translated. |
| `[keyboard] captureSystemKeys` | Settings > Keyboard ("Send desktop shortcuts to macOS"), `quince.conf` | `false` | `true`: while a Mac app window has focus, desktop shortcuts such as Alt+Tab and Super+Tab go to macOS, not to GNOME. Quince asks the compositor to stop its shortcuts for every Mac window (the Wayland keyboard-shortcuts-inhibit protocol); GNOME shows a one-time prompt, and the compositor may keep some keys, such as its own restore-shortcuts key. Off, Quince removes the request. |

The setup and Recovery steps type with their own fixed key map, so these settings never change
what setup types (L-18, L-19). Settings > Keyboard also has a "Press a key" box that shows what
macOS gets for a key or shortcut with the current settings. Keys that GNOME keeps for itself may not
reach the box.

### Mouse

| Setting | Where | Default | Effect |
| --- | --- | --- | --- |
| `[input] scrollDirection` | Settings > Keyboard ("Mouse", "Scroll direction"), `quince.conf` | `traditional` | `traditional`: the mouse wheel scrolls Mac apps as on most Linux desktops (wheel down moves the page down). `natural`: the macOS default direction, the other way round. Quince reverses the wheel on the Linux side, so macOS's own "Natural scrolling" setting is never changed. With `[experimental] horizontalScroll` on, sideways scrolling follows the same choice. Same for every instance. A change from Settings applies at once; a change in the file applies the next time Quince connects to the desktop. |

Setup and Recovery never use the mouse wheel, so this setting does not change them.

### Updates

| Setting | Where | Default | Effect |
| --- | --- | --- | --- |
| `[update] check` | Settings > General ("Check for updates"), `quince.conf`, `quince --config set update.check off` | `daily` | `daily`: quinced asks GitHub (`api.github.com`, one unauthenticated request with the User-Agent `Quince/<version>`, nothing else) at most once a day whether a newer Quince is out, and the Manager shows it. `off`: no automatic check; Quince asks only when you do (`quince --update`, `quince --update --check`). Applies at once. |
| `[update] channel` | Settings > General ("Include pre-releases"), `quince.conf` | `stable` | `stable`: only releases. `prerelease`: betas and release candidates too. Applies at the next check. |

## Network and ports

| Setting | Where | Default | Effect |
| --- | --- | --- | --- |
| Networking mode | Settings > Network (read only) | NAT | NAT (QEMU user network), like WSL's NAT mode. Mirrored mode is not available. |
| `[network] localhostForwarding` | Settings > Network, `quince.conf` | `true` | A port that a program listens on in macOS opens at `localhost:<port>` on Linux. Next start. |
| `[network] excludePorts` | Settings > Network, Settings > Ports (a switch per forwarded port), `quince.conf` | empty | Comma-separated ports (1-65535) that are never forwarded. Next start. |
| `[ports] rules` | Settings > Ports ("Forwarding rules"), `quince.conf` | empty | Manual rules, TCP or UDP: `protocol:hostPort:macPort`, with `:lan` at the end for a rule that other devices may reach (`tcp:2222:22, udp:5000:5000:lan`). Without `:lan` the port opens on `127.0.0.1`; with it on `0.0.0.0`. Settings asks first for a `lan` rule and for macOS port 22. Applies at once while macOS runs, and again at every start. Not writable through `quince --config` or `POST /api/settings/wsmacconfig`: it has its own routes (below). |
| `[proxy] mode` | Settings > Network ("Proxy"), `quince.conf` | `auto` | `auto`: follow the Linux proxy. `manual`: use `server` and `bypass`. `off`: no proxy. A proxy on this computer (`127.0.0.1`, `localhost`, `[::1]`) is reached from macOS as `10.0.2.2`. `quince` sessions get the proxy variables at once; macOS's system proxy is set at the next start. Settings also shows the proxy in effect. Automatic reads the proxy variables of `quinced` first, then GNOME's proxy settings (Settings > Network in GNOME, manual mode); a GNOME proxy script (PAC) is not read (L-337). Credentials in a proxy URL are dropped. Only the HTTP and HTTPS proxies are read (HTTPS is a separate setting in GNOME); SOCKS and GNOME's proxy authentication are not. When the proxy comes from GNOME, `no_proxy` in the environment is ignored and GNOME's ignore-hosts list is used. |
| `[proxy] server` | Settings > Network (Manual), `quince.conf` | empty | `host:port`, or per scheme: `http=host:port;https=host:port`. Manual mode only. |
| `[proxy] bypass` | Settings > Network (Manual), `quince.conf` | empty | Hosts that skip the proxy, such as `*.corp; intranet`. `localhost`, `127.0.0.1` and `10.0.2.2` always skip it. Manual mode only. |

Settings > Ports lists the ports forwarded now (`GET /api/forwards`). Turning a port off adds it to
`excludePorts`, so it stops at the next start.

A `lan` rule opens the port to your network; check your firewall (ufw). A rule is refused when its host
port is outside 1-65535, is reserved (17621 and 17622, the instance's SSH port and 54222-54321), is held
by localhost forwarding now, is already used by another program on this computer (a port below 1024
needs the right to bind it), repeats a rule for the same protocol and port, or would be the 65th rule.
A rule saved by hand on a reserved port is skipped at start, with a line in `logs/runtime.log`. Rules
are put into macOS again within 5 seconds after QEMU answers at each start.

## SSH

| Setting | Where | Default | Effect |
| --- | --- | --- | --- |
| SSH from this computer | Settings > SSH; `quince --integrate [--remove]` | Off | The `Host quince-guest` entry in `~/.ssh/config` (an Include block that Quince owns), so `ssh quince-guest` works. Now. |
| SSH port | Settings > SSH | Chosen at setup | The macOS SSH port on `127.0.0.1` (reims-ctl `--ssh-port`): 1024-65535, not one of Quince's own ports or a `ports.rules` host port, and free on `127.0.0.1` and `::1`. Next start. |
| Key and host key | Settings > SSH (read only) | | The key path, the fingerprints, and the command `ssh quince-guest`. |

The switch only controls access from this computer. Remote Login in macOS always stays on, because Quince itself runs over SSH. Key rotation is not offered in P3.

## Storage and shared folders

| Setting | Where | Default | Effect |
| --- | --- | --- | --- |
| Storage location | Settings > Storage; `quince --move-storage <folder>` | Chosen at setup (in `<folder>/Quince-Runtime`) | Moves every instance's files to `<folder>/Quince-Runtime`. Needs every macOS stopped. Quince copies the files, checks each copy (SHA-256), then switches its storage links one by one; the original files are never changed. It can be resumed after a crash (`--resume`), cancelled until the switch, and undone (`--rollback`) until it has finished switching; the old copy is kept until you delete it (`--delete-old`) after macOS has started from the new place. The folder must be yours (a new one is made private, `0700`) on an internal ext4, XFS or Btrfs drive, with free space for the storage plus 10 %. No macOS may start while a move is unfinished, and a file that changes under the move is copied again. Quince refuses system folders (`/tmp` and `/var/tmp` too), protected paths, its own data and current storage, shared folders, a symbolic link, and a `Quince-Runtime` that isn't empty (400, with the reason). Job. An older install whose setup made a `WSMac-Runtime` folder keeps it: Quince uses the recorded path and never renames it; the next move makes `Quince-Runtime`. |
| Disk size | Settings > Storage; `quince --resize-disk <size>` | Chosen at setup | Grows the selected instance's disk, never shrinks it. Needs macOS stopped, or a restart. Next start, or a restart. |
| `[resources] maxDiskSize` | Settings > Storage ("Largest disk size"), `quince.conf` | `2T` | The largest disk size allowed, from `64G` to `64T`. Now. |
| Free up space | Settings > Storage | | Gives unused space inside macOS back to Linux. Job, when no Mac app is open (the request is saved now; the idle compact that carries it out arrives in a later release). |
| Shared folders | Settings > Storage ("Add folder…" opens the desktop's folder picker) | `~/Quince-share`, read and write | The Linux folders that macOS sees, under `~/Linux/<name>` and `/Volumes/<name>`. A folder you add is read only until you change it. Quince refuses `/`, `/proc`, `/sys`, `/dev`, `/run`, and any folder inside a protected path, such as `~/.ssh`, `~/.gnupg`, Quince's own data and config, and the autostart folders (400, with the reason). Your whole home folder is shared only after you confirm it, whether you add it with "Add folder…" or in the list (the routes answer `needs_confirm` first: 409 from `POST /api/shares`, a job result from `add-folder`), and read and write there shows a warning: macOS could change programs and settings. Next start. |
| `[automount] enabled` | Settings > Storage ("Shared folders in macOS"), `quince.conf` | `true` | `false`: the shares are not mounted in macOS, and `quince` does not map Linux paths. Next start. |
| `[automount] allowHardLinks` | Settings > Storage ("Allow hard links in shared folders"), `quince.conf`, `quince --config set automount.allowHardLinks true` | `false` | `false`: a regular file with more than one hard link is never read, copied or listed through a shared folder, because it may be a private file from outside the share (L-106). `true`: such files work as any other; tools like git, pnpm and backup tools create them, but a hard link can then expose a private file to macOS. Whatever this says, installing an app refuses a hard-linked file, or a `.app` holding one, that it sees when it checks the source (a link made after that check is the race L-104 notes). Now; the Settings switch applies at once; a hand edit of `quince.conf` is picked up within a few seconds while the port forwarder runs, otherwise at the next start. |
| File access for the command line | Settings > Storage; `quince --enable-file-access` / `--disable-file-access` | Asked after setup | Lets `quince` sessions read the shared folders and the Mac's Desktop, Documents and Downloads. In macOS, open System Settings > Privacy & Security > Full Disk Access, select +, press Cmd+Shift+G, enter `/usr/libexec/sshd-keygen-wrapper`, select Open, and turn its switch on. Quince opens the pane; it never changes macOS privacy settings itself (WSMac L-314). **Risk:** any SSH login to the Mac can then read all of its files. Only this computer can log in, with Quince's key. Now, in macOS. |

## Resources

| Setting | Where | Default | Effect |
| --- | --- | --- | --- |
| Memory, CPU cores | Settings > Resources (Save for next start, or Save and restart macOS); `quince --set-resources [--memory <size>] [--cpus <n>] [--restart]` | Chosen by setup for this computer | The selected instance's memory and cores (reims-ctl `--memory`, `--cpus`). Memory: at least 4 GB (4096 MiB), and Linux keeps 4 GB, so at most the computer's memory minus 4096 MiB. Cores: 2 to 16, and no more than the computer has. Next start; "Save and restart macOS" (`restart: true`) applies it now: Quince shuts macOS down gracefully, applies the change and starts it again, and goes back to the old values if macOS does not start. Before every start with changed memory, Quince checks that Linux has the memory plus 1 GB free (L-05). On a computer with less than 8 GB, no memory size is allowed. |
| Graphics (GPU) | Settings > Resources ("Graphics", shown with two or more GPUs) | Automatic | The GPU that draws macOS (reims-ctl `--gpu`): Automatic, or one from reims-ctl's list, in its order (NVIDIA first on a hybrid laptop). If the GPU is refused at start, Quince falls back to the next one by itself. Needs that instance stopped (409 otherwise). Next start. |
| `[runtime] graphics` | Settings > Resources ("Graphics mode"), `quince.conf` | `reims-vgpu` | `reims-vgpu`: accelerated, with Metal. `vmware-svga`: a basic display for the command line and for a GPU that reims can't use; Mac apps open but draw slowly, and apps that need Metal may not start. reims-ctl's own values. Next start. |
| `[runtime] diskCache` | `quince.conf` only (benchmark key) | `writeback` | How QEMU caches the VM disk. `writeback`: QEMU's default, the host page cache (VMs on overlays of one image share its pages). `direct`: O_DIRECT for the disk and every image it is built on (`-set drive.disk.cache.direct=on`). Kept for the P5 K1 measurements; the default changes only with measured numbers. Next start. |

## Interop and the command line

| Setting | Where | Default | Effect |
| --- | --- | --- | --- |
| `[interop] enabled` | Settings > Interop, `quince.conf` | `true` | `false`: macOS commands such as `code .` cannot start Linux apps. Now. |
| `[interop] allow` | `quince.conf` only. Settings shows it but cannot change it. | `xdg-open, code` | The Linux apps that macOS may start. `explorer` has no rule on Linux and is ignored with a warning. Each name must have a built-in rule. It is a security boundary, so only the file changes it: Settings and `quince --config set` get "file only". |
| `[interop] appendHostPath` | Settings > Interop, `quince.conf` | `true` | Puts the interop commands (`code`, `xdg-open`) on the macOS `PATH`. Renamed from `appendWindowsPath`, which is now an unknown key. Next start. |
| `[interop] gitCredentials` | `quince.conf` only. A security boundary, like `allow`. | `false` | `true`: `git` in macOS asks your Linux Git (`git credential fill`, with the credential helper you configured) for `https` credentials, so you sign in once on Linux. Needs `[interop] enabled`. macOS gets the helper and a marked block in `~/.gitconfig` at the next start; the host refuses at once when it is `false`. The credential is never in a command line, a log or a file. |
| `[interop] gitCredentialHosts` | `quince.conf` only. A security boundary, like `allow`. | empty | The only hosts `gitCredentials` answers for: a comma list of exact host names, each with an optional `:port` (`github.com, gitlab.example.com:8443`). No wildcards; case does not matter. Empty means no host, so nothing is shared even with `gitCredentials = true`. For a listed host, macOS may also store (`approve`) and erase (`reject`) the Linux credential, so a renewed or revoked token reaches Linux. Only `username`, `password` and `password_expiry_utc` go back to macOS. A refused host is logged by name. Now. |
| `[user] default` | Settings > Interop, `quince.conf` | `wsm` | The macOS user that `quince` runs as when `-u` is not given. Now. |
| `[user] passwordlessSudo` | Settings > Interop, `quince.conf`, `quince --config` | `true` | `true`: `sudo` in macOS needs no password for `wsm` (`/etc/sudoers.d/wsm`, as every install has it). `false`: the file is removed and `sudo` asks for your Mac password; Quince's own tasks keep working with its saved password, and the file goes only once that password is proven. A file changed by hand is left as it is. Next start, once guest setup has run after macOS answers (`runtime.log`: "Guest setup ... exited with 0"): usually within a minute, up to about 2½ minutes when setup has to run again with the saved password. A check right after start can still see the old state. See L-812. |
| Guest `/etc/wsmac.conf` `boot.command` | In the macOS guest only | empty | A command macOS runs at boot (`com.wsmac.boot`). |
| Guest `/etc/wsmac.conf` `interop.enabled` | In the macOS guest only | `true` | `false`: the guest shims refuse to call the host. |

## Devices

| Setting | Where | Default | Effect |
| --- | --- | --- | --- |
| USB devices | Settings > Devices (refreshed every 2 s while shown); `quince -l --usb` lists them | None | Gives a USB device to macOS: an iPhone or iPad, a camera, audio device, smart card reader, printer, USB serial board or any other device the rules allow (U-1; reims-ctl `usb <vm> --add` / `--remove`, by Linux port name such as `3-2`, else `vvvv:pppp`; kept for the next start, and a re-plug on the same port comes back). Quince reads the devices from `/sys/bus/usb/devices` and offers every device except these, checked on the device class and every interface (so one refused interface refuses a composite device): hubs, any device with a HID interface, any device behind a current `/sys/class/input` device, Bluetooth adapters (L-328), devices without a readable configuration, disks (mass storage), network-interface devices and any USB device behind a host network adapter (`/sys/class/net/*/device`). Refused devices are listed greyed out with the reason (`"refused"` in `GET /api/usb/devices`, `refused: <reason>` in `quince -l --usb`) and can't be attached (409 with the reason). Every choice reims-ctl saved is listed too (also unplugged or no longer offered) and can be disconnected; a failed attach takes its choice back. Now while macOS runs, else next start. Needs reims-ctl's udev rule, the `kvm` group and the host's `libusb-1.0-0`, which the shipped QEMU needs to start at all (L-338). |

## macOS instances

| Setting | Where | Default | Effect |
| --- | --- | --- | --- |
| Version and graphics | Every page header, the library and About (read only); each row in Settings > macOS instances and the version list | | The macOS version and its graphics mode: "macOS Tahoe 26 · reims Metal" (Tahoe, with reims Metal) or "macOS Sequoia 15 · fallback display, no Metal" (Sequoia and Sonoma). Picking a version without Metal for a new instance shows the no-Metal note (L-340) before setup starts. |
| Default instance | Settings > macOS instances ("Make default"); `quince --set-default <name>` | `wsmac-default` | The instance that Quince runs. The page is hidden until Quince has the instances API. |

## Developer and About

| Setting | Where | Effect |
| --- | --- | --- |
| Diagnostic report | Settings > Developer | Saves logs with your user name and file paths removed (job), then "Show in folder" opens the report's folder. |
| Repair | Settings > Developer | Reinstalls the macOS runtime. Files in the shared folders are kept. |
| Open quince.conf | Settings > Developer | Opens your `quince.conf` in the default editor (creating it with a comment header when it is missing). Settings also shows the file's path and its warnings. |
| About | Settings > About | Quince's version (from `GET /api/health`), its licences, "Quince is not affiliated with Apple", and "Quince checks for updates daily (Settings › General)". |

## Experimental

Features that are not tested on a real VM yet. All are off by default; turn one on in `quince.conf` or with `quince --config set experimental.<key> true`. `textInput`, `horizontalScroll`, `fractionalScale` and `dirtyWindowsOnly` are read each time Quince connects to the desktop (the first Mac window after `quinced` starts, and again after the GNOME session comes back), so a change applies the next time `quinced` starts. `quietWatcher` applies the next time macOS starts.

| Setting | Where | Default | Effect |
| --- | --- | --- | --- |
| `[experimental] textInput` | `quince.conf`, `quince --config` | `false` | Typed text follows your Linux keyboard layout and input method (IBus). Characters a US key cannot type are pasted into the Mac app (L-603). |
| `[experimental] horizontalScroll` | `quince.conf`, `quince --config` | `false` | Sideways scrolling reaches macOS (sent as Shift + scroll). Not tested on a real VM yet. |
| `[experimental] quietWatcher` | `quince.conf`, `quince --config` | `false` | A quieter guest window watcher that uses less CPU when idle. Not tested on a real VM yet. |
| `[experimental] fractionalScale` | `quince.conf`, `quince --config` | `false` | With GNOME's fractional or 200 % scaling, the pointer over Mac windows is drawn sharp, and diagnostics (`/api/stream/windows` `host_scale`) show GNOME's scale per window. Mac windows themselves look the same either way. Not tested on a real VM yet. |
| `[experimental] dirtyWindowsOnly` | `quince.conf`, `quince --config` | `false` | Quince redraws only the Mac windows whose pixels changed, instead of every window near a change, which uses less CPU while one window is busy. Mac windows look the same either way. Not tested on a real VM yet. |

## `quince --config`

Like `wsl --manage` for settings: the same keys and checks as Settings, over the same routes.

```sh
quince --config list                                   # "# <file>", then "key = value" for every settable key
quince --config get user.default                       # prints the value; exit 1 for an unknown key
quince --config set network.localhostForwarding false  # prints "applies: now" or "applies: next start"
```

`set` sends `true` and `false` as JSON booleans, like Settings. A refused value prints quinced's
reason and exits 1 (for example `interop.allow: file only: this setting cannot be changed here, only in quince.conf`). Wrong
usage exits 2. The settable keys are `automount.enabled`, `automount.allowHardLinks`, `interop.enabled`,
`interop.appendHostPath`, `network.localhostForwarding`, `network.excludePorts`, `user.default`, `user.passwordlessSudo`,
`proxy.mode`, `proxy.server`, `proxy.bypass`, `resources.maxDiskSize`, `runtime.graphics` and the
`keyboard.*` keys above and the `experimental.*` keys.

## Example `quince.conf`

```ini
# Like .wslconfig: sections and key = value lines.
[network]
localhostForwarding = true
excludePorts = 5432, 6379

[ports]
rules = tcp:2222:22, udp:5000:5000:lan

[proxy]
mode = manual
server = proxy.corp.example:8080
bypass = *.corp.example; intranet

[interop]
enabled = true
allow = xdg-open, code

[runtime]
graphics = reims-vgpu

[resources]
maxDiskSize = 2T

[keyboard]
preset = mac-style
capsLock = escape
translateShortcuts = true

[input]
scrollDirection = traditional

# Not tested on a real VM yet; all off by default.
# [experimental]
# textInput = false
# horizontalScroll = false
# quietWatcher = false
# fractionalScale = false
# dirtyWindowsOnly = false
```

## For developers

| Route | Body | Checks |
| --- | --- | --- |
| `GET`/`POST /api/settings/wsmacconfig` | `{"key", "value"}` | Only the settable keys; the value goes through the same parser as the file (`wsmac_config_value_error`), no control characters, at most 1024 bytes; a `keyboard.*` change must leave a Command key. A switch of `keyboard.preset` to `mac-style` also writes `keyboard.captureSystemKeys = true` when it was off, and the answer then has `"capture_turned_on": true`. The file is rewritten through a temporary file and one rename, so a crash never leaves half a file. `GET` adds `path`, `warnings`, `interop_allow`, `keyboard_map` and `applies` per key. |
| `POST /api/settings/wsmacconfig/open` | none | Opens only your own `quince.conf`. |
| `GET`/`POST /api/settings/auto-start` | `{"enabled": bool}` | A JSON bool only. Now. |
| `GET`/`POST /api/settings/idle-shutdown` | `{"enabled": bool}` | A JSON bool only. Now. |
| `GET`/`POST /api/settings/clipboard` | `{"enabled": bool}` | Now. |
| `GET`/`POST /api/settings/file-associations` | `{"enabled": bool}` | Now. |
| `GET`/`POST /api/settings/theme` | `{"theme": "system"\|"light"\|"dark", "accent": "system"\|"#rrggbb", "style": "orchard"\|"pear"\|"graphite"\|"evergreen"\|"high-contrast"}` | Accent `^#[0-9a-f]{6}$`; style one of the five (else 400); a missing field is kept. `GET` adds `accent_system` (GNOME's accent, else `#3584e4`); `POST` answers `{"ok": true}` only. Now. |
| `GET`/`POST /api/settings/ui-scale` | `{"setting": "auto" \| 100..300}` | A whole number in steps of 25, or `"auto"`. `GET` answers `{"setting", "scale"}` (the percentage in use); `POST` answers `{"ok": true}` only. Now. |
| `POST /api/apps/pin` | `{"id", "pinned": bool}` | An app in the library; GNOME's `favorite-apps` through gsettings (500 with the reason when it can't). Answers `{"ok": true}` only. Now. |
| `GET`/`POST /api/settings/resources` | `{"memory_mib", "cpus", "restart"}` | Whole numbers; 4096 ≤ memory ≤ host − 4096 MiB; 2 ≤ cores ≤ min(16, host); `restart` a bool. Checked before the job starts (400 at once); then a job whose result has `applies`. |
| `GET`/`POST /api/settings/gpu` | `{"gpu": "auto" \| index}` | An index from reims-ctl's list (from 1); 409 while that instance runs or is set up. Next start. |
| `GET`/`POST /api/shares`, `POST /api/shares/add-folder` | `{"shares": [{"path", "mode": "off"\|"ro"\|"rw"}], "confirm_home": bool}` | At most 32 existing absolute folders, each allowed by the share policy (400 with the reason); a newly added home folder needs `confirm_home` (409 `needs_confirm` with its `path`; add-folder's job result says the same and takes `confirm_home` too), and the reply then has `warning`. Next start. |
| `GET /api/settings/file-access`, `POST .../open` | `{"enable": bool}` | Opens the macOS pane; never changes it. |
| `GET /api/settings/ports`, `POST .../add`, `POST .../remove` | `{"protocol", "host_port", "guest_port", "lan", "confirm"}`, `{"protocol", "host_port"}` | `port_rule_error` (400 with the reason); 409 `needs_confirm` for macOS port 22 or `lan`; 500 with QEMU's message when QEMU refuses (nothing is saved). |
| `GET /api/settings/storage`, `POST .../move`, `/move/resume`, `/move/rollback`, `/cleanup`; `GET`/`POST /api/settings/disk` | `{"path"}`, `{"size_gib", "restart"}` | `check_move_destination`, `disk_grow_error`. |
| `GET`/`POST /api/settings/ssh` | `{"enabled": bool}`, `{"port"}` | See SSH above. |
| `GET /api/usb/devices`, `POST /api/usb/attach`, `/detach` | `{"id"}` | The id must be in the list made at request time (else 404; a non-string id is 400). A refused device's id answers 409 `Quince doesn't offer this device: <reason>.` both ways. 409 with reims-ctl's reason when it fails, this user can't open the device or QEMU refused it now (an attach then removes the saved choice); 502 when reims-ctl's list can't be read. `{"ok", "devices": [{id, kind, vendor, product, attached, offered, bus, address, port}]}`; a saved choice not offered has `offered: false`, a `reason` and an id `chosen-vvvv:pppp[-port]`, for detach only; a plugged-in device the rules refuse comes last with `offered: false` and `refused: "<reason>"` (U-1). Before listing, and before every start of macOS, a saved choice that matches a refused plugged-in device is taken back (`reims-ctl usb <vm> --remove <bus-port>`, by row only for a device without a short port; logged in `runtime.log`; a start that can't take it back fails). A start also fails while a saved choice can't be judged (reims-ctl's list or the host's USB devices unreadable). A choice saved outside Quince for a device plugged in later while macOS runs can be grabbed until Quince next checks (L-342): remove unwanted choices in Settings > Devices. `applies` `now` or `next-start`. |
| `POST /api/diagnostics/export`, `POST /api/diagnostics/show` | `{"dir"}` (optional, export only; `quince --export-diagnostics [<dir>]`) | `dir` must be an existing absolute folder; without it `~/Downloads`, else `$HOME`. A job whose result is `{ok, path}` (`quince-diagnostics-<UTC time>.tar.gz`, 0600) or `{ok: false, error}`. The archive holds `version.txt` (Quince, kernel), `system.json` (distro, CPU, RAM, GPU), `setup.json` (setup state and error), `quince.conf` (proxy credentials redacted), the instance's `vm.toml`, `logs/*.log*`, its `qemu.log` and quinced's journal; every text has tokens and password values redacted. Nothing under `runtime/config` (API token, guest key, guest password) is read. Show opens the folder of the report saved last; never a path from the request. |
| `GET /api/health` | | `version` for About. |
