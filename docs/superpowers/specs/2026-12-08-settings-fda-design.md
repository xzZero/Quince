# Settings and file access for `wsmac` (C0 decision) — short design

**Date:** 2026-12-08. **Branch:** `feature/settings-fda`. **Tier:** T1 only (no VM in this task).

## Intent

The owner's C0 decision: "Turn it on by default, but have something like WSL settings to set
proxy, network and file management and so on." `wsmac` sessions must be able to read the shared
folders (today macOS privacy protection blocks every ssh session, L-09), and the user gets one
place to change WSMac's guest integration, like `.wslconfig` plus WSL Settings.

## Constraints (coordinator, 2026-12-08)

- WSMac never writes `TCC.db` and never clicks privacy consent controls. Full Disk Access for
  remote logins stays a switch the user turns on in macOS; WSMac only opens the pane and explains.
- No new guest port and no new host port. Every settings value is validated at the API.
- `interop.allow` stays file-only (a security boundary, P6 U3); the UI shows it read-only.

## Approaches considered for "on by default"

1. **Write the TCC grant offline from Recovery.** Rejected by the coordinator: no TCC.db editing.
2. **Drive System Settings with the click helpers.** Rejected: automating a privacy consent
   control defeats its purpose, and breaks when Apple moves the switch.
3. **Guided one-time step (chosen).** The setup wizard shows the step once after macOS is ready
   (skippable); Settings and `wsmac --enable-file-access` offer the same flow later. The button
   opens System Settings > General > Sharing in the VM; the user turns on "Allow full disk access
   for remote users" under Remote Login (i). WSMac detects the result with a probe over ssh.

## Design

- **Probe** (`wsm/file_access.hpp`): over a new ssh connection, list each share's
  `/Volumes/<name>` and `~/Desktop`. Any "Operation not permitted" = off; otherwise one success =
  on; anything else (no runtime, ssh failure) = unknown. Pure parse function, host-tested.
- **Routes:** `GET /api/settings/file-access` → `{"state":"on|off|unknown"}`;
  `POST /api/settings/file-access/open` opens the Sharing pane in the VM through
  `x-apple.systempreferences:` (falls back to System Settings itself).
- **CLI:** `wsmac --enable-file-access` / `--disable-file-access` start the runtime, open the pane,
  print the steps and poll the state for up to 3 minutes. Exit 0 when the state is as asked.
- **`.wsmacconfig`:** new `[proxy]` keys `mode = auto|manual|off` (default `auto`), `server`,
  `bypass`. P6 U3's `set_wsmac_config_value` and `GET/POST /api/settings/wsmacconfig` (only the
  listed keys; a value that gives a parser warning, or holds a control character, is a 400).
- **Proxy (P4 E2's design):** `wsm/host_proxy.hpp` reads WinINet's per-user settings through
  WinHTTP (`WinHttpGetIEProxyConfigForCurrentUser`), rewrites a loopback proxy to `10.0.2.2`, and
  produces `http_proxy`/`https_proxy`/`no_proxy` (both cases) for `wsmac` sessions and
  `WSMAC_PROXY_*` for the guest setup script, which sets the system proxy with `networksetup` on
  every enabled service and keeps a marker, so "off" only undoes what WSMac set.
- **Resources:** the existing `/api/settings/resources` (CPU, memory, next start) is kept as is.
- **Manager:** Settings gets Files (file access row, automount), Network (forwarding, excluded
  ports, proxy) and Command line (interop, PATH, default user, read-only allowlist) sections.

## Left to T2

The pane URL and the probe on macOS 14, 15 and 26; the proxy in the guest (`networksetup`,
session environment); the wizard step on a fresh install. Logged as L-314 and following.
