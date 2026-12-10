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
| `[proxy] mode` | Settings > Network ("Proxy"), `.wsmacconfig` | `auto` | `auto`: use the Windows proxy (Internet Options / WinINet, else `netsh winhttp`). `manual`: use `server` and `bypass` below. `off`: no proxy. A proxy on this PC (`127.0.0.1`, `localhost`, `[::1]`) is reached from macOS as `10.0.2.2`. `wsmac` sessions get `http_proxy`, `https_proxy` and `no_proxy` (in lower and upper case) at once. macOS's system proxy (`networksetup`, for every enabled network service) is set at the next start. With no proxy, WSMac turns off only a system proxy that it set itself. A proxy you set in macOS stays. |
| `[proxy] server` | Settings > Network (Manual), `.wsmacconfig` | empty | `host:port`, or per scheme: `http=host:port;https=host:port`. Manual mode only. |
| `[proxy] bypass` | Settings > Network (Manual), `.wsmacconfig` | empty | Hosts that skip the proxy, such as `*.corp; intranet`. `localhost` and `127.0.0.1` always skip it. Manual mode only. |

Settings > Ports lists the ports forwarded now (`GET /api/forwards`). Turning a port off adds it to
`excludePorts`, so it stops at the next start.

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

## Interop and the command line

| Setting | Where | Default | Effect |
| --- | --- | --- | --- |
| `[interop] enabled` | Settings > Interop, `.wsmacconfig` | `true` | `false`: macOS commands such as `code .` cannot start Windows apps. Applies at once. |
| `[interop] allow` | `.wsmacconfig` only. Settings shows it but cannot change it. | `code, explorer` | The Windows apps that macOS may start. Each name must have a built-in rule. It is a security boundary, so only the file changes it. |
| `[interop] appendWindowsPath` | Settings > Interop, `.wsmacconfig` | `true` | Puts the interop commands (`code`, `explorer.exe`) on the macOS `PATH`. Next start. |
| `[user] default` | Settings > Interop, `.wsmacconfig` | `wsm` | The macOS user that `wsmac` runs as when `-u` is not given. Applies at once. |

## Example `.wsmacconfig`

```ini
# Like .wslconfig: sections and key = value lines.
[network]
localhostForwarding = true
excludePorts = 5432, 6379

[proxy]
mode = manual
server = proxy.corp.example:8080
bypass = *.corp.example; intranet

[interop]
enabled = true
allow = code, explorer
```

## For developers

The Manager reads the file with `GET /api/settings/wsmacconfig` and writes one key at a time with
`POST /api/settings/wsmacconfig {"key", "value"}`. Settings > Developer > Open file calls
`POST /api/settings/wsmacconfig/open`, which opens only your `.wsmacconfig` (creating it with a
comment header when it is missing). Only the keys listed in the tables, except
`interop.allow`, can be written. A value that the parser would warn about, or that has a control
character, gets 400 with the reason. File access uses `GET /api/settings/file-access` (`on`, `off`
or `unknown`, from an ssh probe that lists the folders) and
`POST /api/settings/file-access/open`.
