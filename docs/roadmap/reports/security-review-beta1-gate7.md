# Security review: beta.1 release gate 7 (after `3bfb8fc`)

- Worktree: `H:\Coding\WSMac-secg7`, branch `docs/security-review-beta1-gate7`, from `origin/release/0.1.0-beta.1` `d214c75`.
- Earlier reports, not repeated here:
  - `security-review-beta1.md` (up to `86cacaa`);
  - `security-review-beta1-delta.md` (`86cacaa..3bfb8fc`, findings DL1, DL2, DI1, DI2);
  - `security-review-alpha2-gap.md` (alpha.2 commits not covered before, findings G1-G5).
- Scope: `git log --no-merges 3bfb8fc..origin/release/0.1.0-beta.1` (45 commits). Code: `src/`, `packaging/`, the guest scripts, `tests/t2/`, `.github/`. Docs commits were checked for secrets and control characters only.
- Line numbers are at `d214c75`.
- Method: read-only source review of the code, not only the diff. Nothing was built, run or tested, and no VM was used. QEMU and libslirp behaviour comes from their source design; it was not verified on a VM. Such points are marked "not verified here".

## Summary

| ID | Severity | Topic | Fix |
| --- | --- | --- | --- |
| GL1 | Low | A `[ports]` rule can replace an instance's SSH forward: the per-QEMU sync removes before it checks the port | `20ac740` on `fix/beta1-gate7` |
| GL2 | Low (needs T2) | WPAD lets the network choose the guest's PAC script; the PAC case of the share-token bypass (gap G1) is still untested | Open (T2) |
| GI1 | Info | The docs control-character check misses DEL (0x7F) and the C1 range | `ecca785` on `fix/beta1-gate7` |

There is no High or Medium finding. **Nothing here blocks beta.1.** GL1 is an availability issue that needs a hand-made rule or an unlucky SSH port choice. GL2 needs a hostile WPAD on the network, plus a macOS behaviour that is not verified yet. Its T2 belongs on the beta.1 checklist. The DL1, DL2, DI1 and DI2 fixes are present and correct (see "Earlier findings"). Every other focus item is clean (see "Checked, no finding").

## Low

### GL1. A port rule can take over an instance's SSH forward

- **Where:**
  - `src/wsm-runtime/include/wsm/port_rules.hpp:110-117` (`apply_port_rule`): it runs `hostfwd_remove net0 tcp:127.0.0.1:<host_port>` first, then probes the port (`free(r)`), then runs `hostfwd_add`.
  - `:121-133` (`PortRuleSync::tick`, called from `src/wsm-runtime/src/wsmd.cpp:430`): on every new QEMU pid it applies every rule in `.wsmacconfig`, with only that remove-then-probe check.
  - `src/wsm-runtime/include/wsm/wsmac_config.hpp:184-199`: the parser refuses only 17521 and 17522. The SSH-port and automatic-forward checks of `port_rule_error` (`port_rules.hpp:86-100`) run only in `POST /api/settings/ports/add` (`wsmd_routes.cpp:1486-1520`). That route checks only the active instance's SSH port (`runtime_ssh_port(ctx.root)`), and the rules apply to every instance.
  - The instance's SSH forward is a command-line `hostfwd=tcp:127.0.0.1:<ssh_port>-:22` on the same `net0` netdev (reims-ctl `qemu.rs`; see `docs/wsm-analysis/notes/01-host-runtime.md:145`). libslirp's `slirp_remove_hostfwd` matches any `SS_HOSTFWD` listener with the same address and port, including command-line ones (QEMU and libslirp source; not verified here).
- **Scenario:** while instance A is selected, the user adds `tcp:53222:80` through Settings. This passes, because 53222 is free and is not A's SSH port. Later the user creates instance B. `instance_ssh_port` gives B the first free port of WSMac's range, 53222, because the rule binds it only while a QEMU runs. B starts with its SSH forward on 127.0.0.1:53222. The next supervise tick removes that forward, finds the port free, and adds `127.0.0.1:53222 -> guest :80`. WSMac's own SSH to B now reaches port 80. Sessions, the window streamer, app launch and the port watcher all fail. The host-key pin stops any confusion with another SSH server, so nothing leaks. This repeats at every start of B until the rule is removed. Other ways to reach this state:
  - the default instance moves off 2322 because another program holds that port (`ensure_free_ssh_port`, `runtime_host.cpp:261-270`);
  - a hand-edited rule names the SSH port.
- **Impact:** availability of WSMac's guest channel, through the user's own configuration. The guest cannot cause it: `.wsmacconfig` is a protected share path, and the `/api/settings/ports*` routes are not guest-reachable.
- **Fix:**
  1. In `PortRuleSync::tick`, skip (and log) a rule whose host port is the running instance's SSH port (`runtime_ssh_port(root, runtime.current().name)`).
  2. Do not remove before probing there. A fresh QEMU has none of WSMac's rules, so `hostfwd_add` alone is enough. If the remove is kept, probe the port first.
  3. Optionally, have `pick_free_ssh_port` and `instance_ssh_port` skip the host ports of TCP rules.
  4. Add a test: a fake HMP that holds the SSH forward and a rule on its port must see no `hostfwd_remove` for it.

### GL2. WPAD hands a network-chosen PAC script to the guest (needs T2)

- **Where:**
  - `src/wsm-runtime/src/host_proxy.cpp:30-36` and `src/wsm-runtime/include/wsm/host_proxy.hpp:160-165` (`choose_host_proxy`): with no set proxy or script and "Automatically detect settings" on (the Windows default), the URL from `WinHttpDetectAutoProxyConfigUrl` (DHCP option 252 or DNS `wpad.<domain>`) becomes the guest's `pac_url`.
  - `src/wsm-runtime/src/guest_setup.cpp:77` and `src/wsm-guest/agent/wsmac-guest-setup.sh:144`: the guest sets the URL with `networksetup -setautoproxyurl`.
- **Input validation (no finding):** the URL from the network passes `normalize_pac` (`host_proxy.hpp:69-83`). That check requires `http://` or `https://` and a non-empty host, and refuses bytes up to 0x20, 0x7F, `"`, `'`, `\` and `` ` ``. A loopback host becomes `10.0.2.2`. The value is then single-quoted (`guest_shell_quote`) and used as `"$WSMAC_PROXY_PAC"` in the script. So the guest shell gets no injection. A URL that names `127.0.0.1:17521` or `:17522` reaches only the guest-reachable routes, which need the interop token, or WebDAV without the share token.
- **Context:** the alpha.2 gap review's G1 asked for a T2 with a PAC script that proxies every URL. Its question is whether macOS applies the bypass list (10.0.2.2 first) to PAC results. Without that, the WebDAV client's `PROPFIND http://10.0.2.2:<port>/<token>/...` goes to the proxy. No such T2 is recorded (`limitation.md` L-315 WPAD notes; `security-review-A2.md` covers manual proxies only). Before `c57ea56`, only an administrator-set script URL could reach the guest. Now anyone who can answer DHCP or DNS WPAD lookups on the user's network can, for example on a hotel or café network.
- **Scenario:** the laptop joins a network where an attacker serves `wpad.dat` with `function FindProxyForURL(u, h) { return "PROXY 192.0.2.10:8080"; }`. At the next guest start the guest takes that script. If CFNetwork does not apply the bypass list to PAC results (not verified here), the share mount sends its requests to the attacker's proxy. The attacker then gets the share token, the paths, and the content of any file the guest writes before the mount fails. The attacker cannot use the token: the WebDAV server is reachable only through the guest's slirp at 10.0.2.2. So the impact is file data and names in transit, plus a dead mount. Windows itself already sends its own traffic through the same WPAD, so only the share traffic is new exposure.
- **Fix:**
  1. Run the G1 T2 before beta.1 ships, with a PAC file served by WPAD or set as the script URL. The PAC returns `PROXY 127.0.0.1:3999` for every URL. Check that the listener logs 0 requests for `10.0.2.2`, as in the A2-7 M1 T2.
  2. If it logs any request, do not pass a WPAD-found script to the guest (keep the old shortcut), or say in `limitation.md` that PAC mode can expose share traffic.

## Info

### GI1. The docs control-character check is narrower than its comment

`tests/fork_hygiene_check.ps1:75` matches `[\x00-\x08\x0B\x0C\x0E-\x1F]`. It misses DEL (0x7F) and the C1 controls U+0080-U+009F. A `\x7f` or a mis-decoded C1 byte in an evidence path would pass. This has no security impact today, because no doc holds one (the docs diff was checked). Fix: `[\x00-\x08\x0B\x0C\x0E-\x1F\x7F-\x9F]`, plus a fixture line with 0x7F.

## Earlier findings: status at `d214c75`

| ID | Fix | Status |
| --- | --- | --- |
| DL1 | `602f49d` | Present and correct. `setup_busy` (`wsmd_routes.cpp:375-378`): the provisioner is busy, or the instance's `setup-running` exists. Checked in the request of unregister, export, snapshot and clone (`:942`, `:977`, `:1081`, `:1119`) and again in the job (`start_instance_job`, `:396`). |
| DL2 | `602f49d` | Present and correct. `RuntimeHost::set_maintenance` writes and removes the marker under `mu_`. `ensure_running` checks the marker again after it takes `mu_` (`runtime_host.cpp:196-200`), so a mark and a start cannot interleave. |
| DI1 | `489817b` | Present and correct. `append_guest_output` caps `quick` and the shell session at 4 MiB and ends the ssh process when output is cut. The reporter's `acc` is cleared after 4 MiB without a newline, and `on_line` goes through `GuestLines` (64 KiB lines). |
| DI2 | `602f49d` | Present. Unregister and export take the maintenance mark and re-check in the job (`:912`, `:951`). |
| G2 | `bac3134` | Present. A failed `-setproxybypassdomains` skips that service's proxy commands (`wsmac-guest-setup.sh:136-137`). A proxy that WSMac set at an earlier start stays as it was, with that start's bypass list, which always held 10.0.2.2. Test `ba59563`. |
| G3 | `24b6dc0` | Present. `group: wsmac-ci-${{ github.event.pull_request.number \|\| github.ref }}` (`ci.yml:18`), in the concurrency key only. |
| G4 | `1dc5d0d` | Present. `Api` (`installer-t2.ps1:100-107`) checks before every call that every listener on 17521 (IPv4 and IPv6) is the installed `wsmacd.exe`, and throws otherwise. |
| G5 | `1dc5d0d` | Present. The Update step kills the paused `wsmac.exe` in `finally`. |

## Checked, no finding

- **B-5 port forwarding (`d214c75`):**
  - HMP strings: `hostfwd_add_command` and `hostfwd_remove_command` (`port_rules.hpp:31-39`) are built only from `bool udp`, `bool lan`, `uint16_t` ports through `std::to_string`, and the constant `net0`. No text from the config or the request reaches them, so a rule field cannot inject a command. The QMP JSON comes from `nlohmann::json` (`:42-44`).
  - Parsing: `parse_port_rule` (`wsmac_config.hpp:87-106`) takes exactly `tcp|udp:host:guest[:lan]`, digits only, at most 5 digits, 1-65535. The route takes the ports from JSON integers, range-checked, and the protocol must be the exact string `tcp` or `udp`; `lan` must be a boolean (`wsmd_routes.cpp:1488-1497`).
  - Refused ports: 17521 and 17522 in the parser and the route, the active instance's SSH port, the ports the automatic forwarder holds (TCP), and duplicates by protocol and host port. The cap of 64 applies in the parser (`:197`) and the route (`port_rules.hpp:95`). The automatic forwarder skips TCP rule ports (`port_forwarder.cpp:150-152`). Gap: GL1.
  - `port_free` probes 127.0.0.1 and `[::1]`, and also the wildcard addresses for LAN rules, for UDP as well as TCP, with `SO_EXCLUSIVEADDRUSE`.
  - LAN exposure: a LAN rule or a rule to guest port 22 gets 409 `needs_confirm` unless the request has `confirm: true`. The Manager asks first. A hand-edited LAN rule in the file applies without a prompt: that is the user's own file, and the guest cannot write it. The `wsm` account's password is 20 random characters (`provisioner.cpp:1121-1126`), so a LAN rule to port 22 does not expose a guessable password.
  - Auth: all three `/api/settings/ports*` routes are `is_public = false` and `guest_reachable = false` (`kDefault, true, false`, `wsmd_routes.cpp:1481-1537`). So they need the API token, and the guest gets 403. `ports.rules` is not in `kWsmacSettableKeys`, so the generic Settings route cannot write it.
  - Every rule change and the per-QEMU sync hold `port_rules_mutex()`. `runtime_hmp` refuses while setup's marker exists, because setup shares the QMP socket.
- **B-1 multi-instance (`c76b401`, `cc95e42`):**
  - `--integrate` (`integrate.cpp:177-195`, `:213-225`): only directories whose names pass `valid_instance_name` (a-z, 0-9, `-`) become `Host wsmac-<name>` blocks. Paths are written inside quotes with `ssh_escape`. So an instance name cannot inject ssh_config directives. Each host has its own `known_hosts`. The `HostKeyAlias` is shared, which is safe because the known_hosts files are separate.
  - `--ssh-proxy <name>` (`cli_args.cpp:73-78`) validates the name. `ssh_proxy_port` refuses when wsmacd runs another instance. The port comes from wsmacd's status, range-checked to 1-65535.
  - Key copies: `ssh_private_key_path_impl(vm)` restricts the instance's key in place, or makes a per-instance profile copy (`<root id>-<name>`) under a restricted folder (`ssh_private_key.hpp:69-97`). `set_active_instance` refuses invalid names (`vm_paths.cpp:104-107`), including the name wsmacd reports.
  - apps.json migration (`app_registry.cpp`): a one-time `MoveFileExW` inside `runtime\config`, used only for the default instance when the legacy instance has no `vm.toml`. A failure leaves the file in place. All paths are WSMac's own, under protected share paths.
- **B-2:**
  - The relay (`integrate.cpp:303-307`) calls `CancelIoEx(in, nullptr)` only on its own stdin handle, in a loop that ends when the reader thread does.
  - `guest_still_running` (`cli_control.cpp:530-538`) only reads the status. The exit-code mapping (`session.cpp:192`) turns a cut session into 255 and passes every other code through. `code` is a `DWORD`, so `code > 255` covers -1.
  - The `/Volumes` checks (`wsmac-interop.sh:39-53`, `wsmacpath.sh:24`) run in the guest with quoted `readlink`. They only narrow what the host maps; a guest that skips them gains nothing beyond its share.
  - `plan_drop` (`window_streamer.hpp:60-67`) keeps `[A-Za-z0-9._-]`, maps every other byte (UTF-8 bytes too) to `_`, and refuses empty and dots-only names. So `..` cannot leave `Downloads/WSM`. Paths reach the guest through `dq_home`, which escapes `"`, `\`, `$` and `` ` ``. `drop_open_command` uses a bundle id only when it is `[A-Za-z0-9._-]`.
  - WPAD URL validation: see GL2.
- **U2 instances page (`6ab03cf`):** rows, badges, labels and toasts use `textContent` and `setAttribute`. The new Manager code adds no `innerHTML`. The four existing `innerHTML` uses interpolate only built-in constants. `macos_name` and `macos_version` come from WSMac's profile table. `/api/instances/default` validates the name.
- **G1 pixel parsing (`e4fe5a8`, `window_pixels.hpp`):**
  - `find_title_buttons` bounds its scan by `min(h, 56*scale)` and `min(w, 110*scale)`.
  - `caption_is_plain` checks each neighbour against `0..w-1` and `0..h-1`.
  - `background_fill` reads rows from `min(h-1, 60)`, and the caller guarantees `pw, ph > 0` (`window_streamer.cpp:1597`).
  - Buffers are exactly `pw*ph*4` (`:1638`).
  - `hit_caption` limits x and y to the frame before it indexes.
- **The Tahoe second button layout and `close_plan` (`3d28c9d`, `39a3c3d`, `5a9232c`, `1a0cc00`):** the code is pure geometry over compiled-in profile values (`macos_profile.hpp:47-59`). The click goes only into the guest, at a spot that comes from that window's own pixels or the profile. A guest app that draws fake buttons can at worst move the click within the guest. The raise uses `gui_open_command` with a shell-quoted bundle id.
- **KB keyboard hook (`f45385b`, `compositor.cpp:164-197`, `system_keys.hpp`):**
  - **Lifetime:** the hook exists only while `captureSystemKeys` is on and an app window has focus. It is removed on focus loss, when the setting goes off, and at stop (`:1010-1013`), all on the pump thread that installed it. Windows removes the hook if the thread or process ends. `captureSystemKeys` defaults to false.
  - **Never outside focus:** a key is taken only when `GetForegroundWindow()` is the focused WSMac window. Otherwise `take` resets its state and returns false.
  - **Releases:** only a release whose press was taken is swallowed. Win+L is never taken, and Ctrl+Alt+Del cannot be hooked, so the user can always lock or leave.
  - **Injected keys:** `LLKHF_INJECTED` events pass to Windows untouched, so no other program's synthetic input is redirected.
  - **Posted keys:** posted messages go only to WSMac's own `focus_hwnd`, with `vk < 256` (checked in `take`) and an `lParam` built from masked bits.
  - **`[keyboard]` validation:** values are closed enumerations (`mac_key_from_name`, `preset`, booleans). Unknown values become parser warnings, which the Settings route refuses (`wsmac_config_value_error`). A mapping with no Command key is refused. `KeyMapper::translated_` is indexed only for `vk < 256`.
- **L-230 (`326c510`, `21d3567`):** "stopping" is a read-only state derived from running jobs (`wsmd_routes.cpp:1152`). The exit code mapping is covered under B-2.
- **`[UninstallDelete]` (`a216b2d`):** the section has exactly one entry, `{app}\cache\webview2` (`wsm-setup.iss:44-47`), and `packaging-tests.ps1` enforces that. The installer is per-user (`PrivilegesRequired=lowest`, `{localappdata}\Programs\WSMac`), so the uninstaller runs with the user's own rights and crosses no privilege boundary. The WebDAV server makes no reparse points, so the guest cannot plant a junction there.
- **Docs control-character check (`53d7c92`):** it reads each `docs/**/*.md` as UTF-8 and reports line numbers. Gap: GI1. `d058057` repairs the BEL and BS bytes it found.
- **Docs commits:** no token, password, private key or `Bearer` value in the docs diff of the range.

## Coverage

### Reviewed here

| Commit | Item |
| --- | --- |
| `d214c75` | B-5 port forwarding (GL1) |
| `53d7c92`, `d058057` | Docs control-character check and repair (GI1) |
| `5a9232c`, `39a3c3d`, `3d28c9d`, `1a0cc00` | Close, red-button spot, both Tahoe title-bar layouts |
| `21d3567`, `326c510`, `be146f7` | L-230, L-231: exit codes, "stopping", relay `CancelIoEx`, `guest_still_running` |
| `f45385b` | KB-1, KB-2 keyboard bindings and system-key hook |
| `ba59563`, `bac3134` | G2 fail closed |
| `1dc5d0d` | installer-t2 listener check and `finally` (G4, G5) |
| `a216b2d` | `[UninstallDelete]` WebView2 cache |
| `24b6dc0` | CI concurrency key (G3) |
| `e4fe5a8` | G1 (P6) title-bar pixel heuristics |
| `6ab03cf` | P6 U2 instances page |
| `c57ea56` | WPAD (GL2) |
| `953c6c4` | `/Volumes` checks, `plan_drop` |
| `602f49d`, `489817b` | DL1, DL2, DI2 and DI1 fixes |
| `c76b401`, `cc95e42` | B-1: wsmacd's instance, per-instance ssh entries and keys, per-instance apps.json |
| `0b52ee1`, `0d9014b`, `77ee437`, `345c860`, `992df52`, `59cd6aa`, `82427ae`, `45164e1`, `c173ed7`, `0c9ff76`, `0da97d7`, `76f2186`, `0eb1dc8`, `65e6e41`, `2992ce0` | Docs only: checked for secrets and control characters |

### Skipped: already covered

| Commit | Item | Covered by |
| --- | --- | --- |
| `e094b9f` | Guest proxy bypass list before proxy | `security-review-alpha2-gap.md` |
| `15aa420` | Tahoe Recovery ack colour | `security-review-alpha2-gap.md` |
| `bf374a4` | Alt+F4 closes a streamed window | `security-review-alpha2-gap.md` |
| `85927e0` | Per-version window button geometry | `security-review-alpha2-gap.md` |
| `2fa7fcf` | T2 conformance pgrep probe | `security-review-alpha2-gap.md` |
| `c1f9211` | `installer-t2.ps1` first version | `security-review-alpha2-gap.md` (its G4 and G5 fixes are reviewed above) |

## Release verdict

Nothing in `3bfb8fc..d214c75` blocks `0.1.0-beta.1`. There is no High or Medium finding.

- **GL1:** worth fixing before the next release. It is small, and it needs the user's own rule to trigger.
- **GL2:** run the PAC T2 (the alpha.2 gap's G1, now also reachable by WPAD) for beta.1, or record the risk in `limitation.md`.
- **GI1:** optional hardening.
