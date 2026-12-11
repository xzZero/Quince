# WSMac settings

WSMac keeps its settings in two places, like WSL:

- **Settings in the WSMac window** (the gear button). Most of these are also in the file below.
- **`%USERPROFILE%\.wsmacconfig`**, a text file like `.wslconfig`. Use `[section]` lines and
  `key = value` lines. A line starting with `#` or `;` is a comment. When a value is wrong, WSMac
  keeps the default and shows a warning. The Manager changes only the line for the setting you
  change, so your comments and other lines stay.

"Next start" means the change takes effect the next time macOS starts. Use Shut down in
Settings, then open a Mac app or run `wsmac`.

## File management

| Setting | Where | Default | Effect |
| --- | --- | --- | --- |
| File access for the command line | Settings > Storage; `wsmac --enable-file-access` / `--disable-file-access`; offered once after setup | Asked after setup (you can skip it) | Lets `wsmac` sessions read the shared folders (`/Volumes/<share>`) and the Mac's Desktop, Documents and Downloads. In macOS, open System Settings > Privacy & Security > Full Disk Access, select +, press Cmd+Shift+G, enter `/usr/libexec/sshd-keygen-wrapper`, select Open, and turn its switch on. If your macOS shows "Allow full disk access for remote users" under General > Sharing > Remote Login (i), that switch does the same. WSMac opens the Full Disk Access pane, and you turn the switch on there. WSMac never changes macOS privacy settings itself (L-314). **Risk:** any SSH login to the Mac can then read all of its files. Only this PC can log in, with WSMac's key. |
| Shared folders | Settings > Storage | One folder, `WSMac-share`, read and write | The Windows folders and drives that macOS sees, under `~/Windows/<name>` and `/Volumes/<name>`. |
| `[automount] enabled` | Settings > Storage ("Shared folders in macOS"), `.wsmacconfig` | `true` | `false`: the shares are not mounted in macOS, and `wsmac` does not map Windows paths. Next start. |

## Network

| Setting | Where | Default | Effect |
| --- | --- | --- | --- |
| `[network] localhostForwarding` | Settings > Network, `.wsmacconfig` | `true` | A port that a program listens on in macOS opens at `localhost:<port>` on Windows. Next start. |
| `[network] excludePorts` | Settings > Network, `.wsmacconfig` | empty | Comma-separated ports (1-65535) that are never forwarded. Next start. |
| `[ports] rules` | Settings > Ports ("Forwarding rules"), `.wsmacconfig` | empty | Manual port forwarding rules, TCP or UDP, separated by commas: `protocol:windowsPort:macPort`, with `:lan` at the end for a rule that other devices may reach. Example: `tcp:2222:22, udp:5000:5000:lan`. Without `:lan` the port opens on `127.0.0.1` only; with `:lan` on `0.0.0.0` (all IPv4 addresses of this PC). Applies at once while macOS runs, and again at every start. See "Port forwarding rules" below. |
| `[proxy] mode` | Settings > Network ("Proxy"), `.wsmacconfig` | `auto` | `auto`: use the Windows proxy (Internet Options / WinINet, else `netsh winhttp`). `manual`: use `server` and `bypass` below. `off`: no proxy. A proxy on this PC (`127.0.0.1`, `localhost`, `[::1]`) is reached from macOS as `10.0.2.2`. `wsmac` sessions get `http_proxy`, `https_proxy` and `no_proxy` (in lower and upper case) at once. macOS's system proxy (`networksetup`, for every enabled network service) is set at the next start. With no proxy, WSMac turns off only a system proxy that it set itself. A proxy you set in macOS stays. |
| `[proxy] server` | Settings > Network (Manual), `.wsmacconfig` | empty | `host:port`, or per scheme: `http=host:port;https=host:port`. Manual mode only. |
| `[proxy] bypass` | Settings > Network (Manual), `.wsmacconfig` | empty | Hosts that skip the proxy, such as `*.corp; intranet`. `localhost`, `127.0.0.1` and `10.0.2.2` (this PC as macOS sees it: shared folders and `wsmac` interop) always skip it, and macOS's system proxy also keeps its default `*.local` and `169.254/16`. Manual mode only. |

Settings > Ports lists the ports forwarded now (`GET /api/forwards`). Turning a port off adds it to
`excludePorts`, so it stops at the next start.

### Port forwarding rules

Localhost forwarding above is automatic and TCP only. A rule forwards one port you choose, TCP or
UDP, from Windows to macOS, also for a service that macOS starts before you log in (such as Remote
Login on port 22). Add and remove rules in Settings > Ports, or edit `[ports] rules` in
`.wsmacconfig` (one line, comma separated; the Manager rewrites only that line).

- **How it works:** wsmacd adds each rule to QEMU's user network as a host forward
  (`hostfwd_add` over QMP). A new rule applies at once while macOS runs. QEMU forgets its forwards
  when it exits, so wsmacd applies every rule again each time macOS starts (within about 5 s of
  QEMU answering). Removing a rule closes the port at once. Rules are global: they apply to the
  instance that runs.
- **Addresses:** a rule opens the port on `127.0.0.1` (IPv4) only. Use `127.0.0.1:<port>`, not
  `localhost`, if a client tries `[::1]` first. A `lan` rule opens it on `0.0.0.0`, so other
  devices on your network can reach the macOS service. The Manager asks before it adds a `lan`
  rule.
- **Windows Firewall:** the first time a `lan` rule's port is used, Windows Firewall may ask
  whether WSMac's runtime (`qemu-system-x86_64.exe`) may accept connections on your network. Allow
  it only on networks you trust. WSMac never changes firewall rules itself. Without that
  permission, other devices cannot connect; this PC still can.
- **Checks:** both ports are 1-65535. There is one rule per Windows port and protocol (a TCP and
  a UDP rule may share a port). WSMac refuses a Windows port that is already in use (on
  `127.0.0.1` or `[::1]`, and for `lan` rules on all addresses), its own ports 17521 (API) and
  17522 (file share), and the instance's SSH port (`[network] ssh_port` in its `vm.toml`, 2322 by
  default). It refuses a TCP port that localhost forwarding holds now; add that port to
  `excludePorts` and restart macOS first. Localhost forwarding never takes a port that a TCP rule
  owns. At most 64 rules. A rule to macOS port 22 (SSH) asks first, because anyone who can reach
  the port can try to sign in.
- **A rule that can't be applied at start** (its port was taken in the meantime) is skipped and
  logged in `logs\port-forward.log` under the WSMac data folder; the other rules still apply.

`WSMACENV` wins over the proxy: if it already sends a variable such as `http_proxy`, `wsmac` keeps
that value.

## Resources

| Setting | Where | Default | Effect |
| --- | --- | --- | --- |
| Memory, CPU cores | Settings > Resources (Save for next start, or Save and restart macOS) | Chosen by setup for this PC: memory by its RAM, 4 to 8 cores by its core count | The memory and cores for the selected macOS instance (`reims-ctl set`). Settings checks each value against this PC: at least 4 GB of memory, and Windows keeps at least 4 GB; 2 to 16 cores. Next start. |
| Graphics | Settings > Resources ("Graphics") | Auto | The GPU that draws macOS. Next start. |
| Restart now | `restart:true` on the memory, cores and disk changes; `wsmac --set-resources ... --restart` | Off | WSMac shuts macOS down gracefully (never forced), applies the change, and starts it again. If macOS does not start on new memory, it is started again on the old values. Before every start with changed memory, WSMac checks that Windows has the memory plus 1 GB free (L-05). |
| Disk size | Settings > Storage; `wsmac --resize-disk <size>` | Chosen at setup (128 GB) | Grows the selected instance's disk, never shrinks it ("Free up space" gives space back to Windows). Needs macOS stopped, or a restart. macOS takes the new space at its next sign-in. Warns at 80 % used. |
| `resources.maxDiskSize` | Settings > Storage ("Largest disk size"), `.wsmacconfig` | `2T` | The largest disk size allowed, from `64G` to `64T`. Applies at once. |
| Storage location | Settings > Storage; `wsmac --move-storage <folder>` | Chosen at setup | Moves every instance's files, the installers and temp to `<folder>`, in its `WSMac-Runtime` folder, on an internal NTFS drive, never into a shared folder. Needs every macOS stopped. It can be resumed after a crash, and it can be cancelled until the switch. The old copy is kept until you delete it after macOS has started from the new place. |

## Appearance

| Setting | Where | Default | Effect |
| --- | --- | --- | --- |
| Theme | Settings > Appearance | Follow Windows | Light, Dark or Follow Windows (the Windows app mode). Stored in `runtime\config\theme`, not in `.wsmacconfig`. Applies at once. |
| Style | Settings > Appearance | Fluent | Fluent (like Windows 11) or Orchard (a softer, Mac-inspired look: grouped lists and coloured page icons). Same pages and keys either way. Stored with the theme in `runtime\config\theme`. Applies at once. |
| Accent colour | Settings > Appearance | Windows accent | The Windows accent or a preset, for switches, main buttons and the selected page. Applies at once. |

## Keyboard

The keyboard settings are in Settings > Keyboard and in the `[keyboard]` section of
`.wsmacconfig`. They are the same for every macOS instance, because they describe your keyboard,
not the Mac. A change from Settings applies at once, without a macOS restart. A change made in the
file applies when a Mac app window next gets focus.

| Setting | Where | Default | Effect |
| --- | --- | --- | --- |
| `[keyboard] preset` | Settings > Keyboard ("Layout"), `.wsmacconfig` | `windows-style` | `windows-style`: Ctrl sends Command, the Windows key sends Control and Alt sends Option, so Ctrl+C copies as on Windows. `mac-style`: the Mac layout. Ctrl sends Control, the Windows key sends Command and Alt sends Option, so Ctrl+C is Control+C and copy is Win+C. Choosing `mac-style` in Settings also turns on `captureSystemKeys` (if it was off), so Win+V and other Win+letter shortcuts reach macOS; you can turn it off again. Going back to `windows-style` does not turn it off. A `.wsmacconfig` edited by hand is left as it is. |
| `[keyboard] leftCtrl`, `rightCtrl`, `leftWin`, `rightWin`, `leftAlt`, `rightAlt`, `capsLock` | Settings > Keyboard ("Keys"), `.wsmacconfig` | `default` | What this key sends to macOS instead of the preset's choice: `command`, `control`, `option`, `capsLock`, `escape` or `none` (nothing). `default` follows the preset. At least one key must send Command. A change that leaves none is refused, and a file that leaves none gets a warning and uses the preset. |
| `[keyboard] translateShortcuts` | Settings > Keyboard ("Ctrl shortcuts as Command"), `.wsmacconfig` | `false` | `true`: when a Ctrl key sends Control (as in `mac-style`), Ctrl plus C, V, X, Z, A, S, F, W, T, N or Q sends Command instead, so Windows habits keep working. Other Ctrl shortcuts, such as Ctrl+arrow for Spaces, stay Control. AltGr is never translated. |
| `[keyboard] captureSystemKeys` | Settings > Keyboard ("Send Windows shortcuts to macOS"), `.wsmacconfig` | `false` | `true`: while a Mac app window has focus, Alt+Tab, Alt+Esc, the Windows key alone and Windows key shortcuts such as Win+Tab and Win+D go to macOS, not to Windows. WSMac uses a keyboard hook that is active only while a Mac app window has focus and is removed when focus leaves. Win+L always locks Windows, Ctrl+Alt+Del always reaches Windows, and Alt+F4 still closes the window. |

The setup and Recovery steps type with their own fixed key map, so these settings never change
what setup types (L-18, L-19).

### Mouse

| Setting | Where | Default | Effect |
| --- | --- | --- | --- |
| `[input] scrollDirection` | Settings > Keyboard ("Mouse", "Scroll direction"), `.wsmacconfig` | `windows` | `windows`: the mouse wheel scrolls Mac apps as it does on Windows (wheel down moves the page down). `natural`: the macOS default direction, the other way round (WSMac before beta.1 B-6). WSMac reverses the wheel on Windows' side, so it applies at once and macOS's own "Natural scrolling" setting is never changed. Shift+wheel (sideways scrolling in macOS) follows the same choice. A tilt wheel does not scroll macOS sideways yet (L-601). Same for every instance. A change from Settings applies at once; a change in the file applies when a Mac app window next gets focus. |

Setup and Recovery never use the mouse wheel, so this setting does not change them.

Settings > Keyboard also has a "Press a key" box that shows what macOS gets for a key or shortcut
with the current settings. Keys that Windows keeps for itself, such as the Windows key alone, may
not reach the box.

## macOS instances

| Setting | Where | Default | Effect |
| --- | --- | --- | --- |
| Default instance | Settings > macOS instances ("Make default"); `wsmac --set-default <name>` | `wsmac-default` | The instance that WSMac runs, with its own app list. Each row shows the instance's macOS name and version, its state (Running, Stopped, Not set up) and a Default badge. Needs every macOS shut down. Applies at once. Create, import, export and remove instances with `wsmac` (`--install`, `--import`, `--export`, `--unregister`). |

## Interop and the command line

| Setting | Where | Default | Effect |
| --- | --- | --- | --- |
| `[interop] enabled` | Settings > Interop, `.wsmacconfig` | `true` | `false`: macOS commands such as `code .` cannot start Windows apps. Applies at once. |
| `[interop] allow` | `.wsmacconfig` only. Settings shows it but cannot change it. | `code, explorer` | The Windows apps that macOS may start. Each name must have a built-in rule. It is a security boundary, so only the file changes it. |
| `[interop] appendWindowsPath` | Settings > Interop, `.wsmacconfig` | `true` | Puts the interop commands (`code`, `explorer.exe`) on the macOS `PATH`. Next start. |
| `[interop] gitCredentials` | `.wsmacconfig` only. A security boundary, like `allow`. | `false` | `true`: `git` in macOS asks your Windows Git (Git for Windows and its Git Credential Manager) for `https` credentials, so you sign in once on Windows. Needs `[interop] enabled`. macOS gets the helper and a marked block in `~/.gitconfig` at the next start; the host refuses at once when it is `false`. The credential is never in a command line, a log or a file. |
| `[interop] gitCredentialHosts` | `.wsmacconfig` only. A security boundary, like `allow`. | empty | The only hosts `gitCredentials` answers for: a comma list of exact host names, each with an optional `:port` (`github.com, dev.azure.com`). No wildcards; case does not matter. Empty means no host, so nothing is shared even with `gitCredentials = true`. For a listed host, macOS may also store (`approve`) and erase (`reject`) the Windows credential, so a renewed or revoked token reaches Windows. Only `username`, `password` and `password_expiry_utc` go back to macOS. A refused host is logged by name. Applies at once. |
| `[user] default` | Settings > Interop, `.wsmacconfig` | `wsm` | The macOS user that `wsmac` runs as when `-u` is not given. Applies at once. |

## Example `.wsmacconfig`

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
allow = code, explorer

[keyboard]
preset = mac-style
capsLock = escape
translateShortcuts = true

[input]
scrollDirection = windows
```

## For developers

The Manager reads the file with `GET /api/settings/wsmacconfig` and writes one key at a time with
`POST /api/settings/wsmacconfig {"key", "value"}`. Settings > Developer > Open file calls
`POST /api/settings/wsmacconfig/open`, which opens only your `.wsmacconfig` (creating it with a
comment header when it is missing). Only the keys listed in the tables, except
`interop.allow`, can be written. A value that the parser would warn about, or that has a control
character, gets 400 with the reason. A `keyboard.*` change that would leave no Command key gets
400 too. A switch of `keyboard.preset` to `mac-style` also writes `keyboard.captureSystemKeys = true`
when it was off, and the answer then has `"capture_turned_on": true`. The GET answer also has `keyboard_map`, what each of the seven keys sends now (after
the preset and the overrides), for the Keyboard page's test box. File access uses `GET /api/settings/file-access` (`on`, `off`
or `unknown`, from an ssh probe that lists the folders) and
`POST /api/settings/file-access/open`.
Port rules use `GET /api/settings/ports` (`{"rules": [{"protocol", "host_port", "guest_port",
"lan"}]}`), `POST /api/settings/ports/add` (`{"protocol": "tcp"|"udp", "host_port", "guest_port",
"lan", "confirm"}`) and `POST /api/settings/ports/remove` (`{"protocol", "host_port"}`). A rule
to macOS port 22 or a `lan` rule without `"confirm": true` gets 409 with `"needs_confirm": true`;
a rule that fails a check gets 400 with the reason, and one that QEMU refuses gets 500 with QEMU's
message (nothing is saved then). The add answer's `applies` is `now` (macOS runs) or
`next-start`. `ports.rules` is not writable through `POST /api/settings/wsmacconfig`.
