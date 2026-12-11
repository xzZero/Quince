# Security review: beta.1 final (after `d214c75`)

- Worktree: `H:\Coding\WSMac-secfin`, branch `docs/security-review-beta1-final`, from `origin/release/0.1.0-beta.1` `eb6b627`.
- Earlier reports, not repeated here: `security-review-beta1-gate7.md` (`3bfb8fc..d214c75`, findings GL1, GL2, GI1), `security-review-beta1-delta.md`, `security-review-beta1.md`, `security-review-alpha2-gap.md`.
- Scope: `git log --no-merges d214c75..origin/release/0.1.0-beta.1` (24 commits). Code: `src/`, `packaging/`, `scripts/`, the guest scripts, `tests/t2/`. Docs commits were checked for secrets and control characters only.
- Line numbers are at `eb6b627`.
- Method: read-only source review of the code, not only the diff. Nothing was built, run or tested, and no VM was used. QEMU, libusb and UsbDk behaviour comes from their source design and the H11 reports; it was not verified on hardware here. Such points are marked "not verified here". One extra check: the pinned `reims-ctl.exe` (SHA-256 `79a79f52…25f2`, as `release-local.ps1:141` pins it) was searched for the string `usbhost`.

## Summary

| ID | Severity | Topic | Fix |
| --- | --- | --- | --- |
| FL1 | Low | The QEMU gate accepts the runner pin `45e34d4a` with a manifest that lists two patches that build lacks; only the checklist stops it | `c37438e` (`fix/beta1-final-review`): the gate refuses a pin whose recorded patches differ; it now refuses `45e34d4a` |
| FI1 | Info | `Local\WSMac.Quitting` and `ManagerWaiting.<pid>` can be squatted by a same-user process: Manager start waits 90 s, or one Manager survives a quit | Accept |
| FI2 | Info | The USB attach fallback adds a `usb-host` filtered by vendor and product only | `9b9b27c` (`fix/beta1-final-review`): fallback removed |
| FI3 | Info | The USB filter refuses boot-protocol HID only; an Apple-vendor HID device without the boot subclass is listed as "apple" (not verified here) | Open (optional) |
| FI4 | Info | `wsmac-sim delete unavailable` deletes several devices at once | `2e28d4b` (`fix/beta1-final-review`) |

There is no High or Medium finding. **Nothing here blocks beta.1 on security grounds.** FL1 is a release-process gap. The beta.1 checklist (gate 2, `0.1.0-beta.1-checklist.md:55-57`) already forbids shipping the runner pin with this manifest, but no tool enforces it. The local re-pin is still open (`STATUS.md` row QL). So beta.1 cannot honestly pass gate 2 until that re-pin lands. Carried over from gate 7: GL2 (WPAD/PAC T2) is still open; the release notes list it.

The GL1 and GI1 fixes are present and correct (see "Gate 7 findings").

## Low

### FL1. The gate cannot tell that the pinned QEMU lacks two listed patches

- **Where:**
  - `packaging/qemu-manifest.json:3`, `:15-16`, `:25`: `"provenance": "runner"`, `stripped_sha256` `45e34d4a…`, and `patches` now lists `qemu-whpx-win10-reset-state.patch` and `qemu-usbdk-backend.patch` (added by `f5da0af` and `aa273ac`).
  - `scripts/build-qemu-reims.sh:55-56` applies both patches, and `QEMU-SOURCES.txt` lists both as applied.
  - `packaging/qemu-gate.ps1:29-32`: a runner pin is checked only for two `source_runs`. Patch hashes are checked only for a local pin (`:48-54`).
  - `packaging/tests/verify-release-tests.ps1:179`: the test that failed a bundle with the reset-state patch now uses a made-up patch name, because the patch is "built now".
- **Scenario:** the release is built with `release-local.ps1 -QemuArtifact <run 48134125829>` before the local re-pin lands. Every gate passes. The shipped QEMU is `45e34d4a`, built without either patch. The GPL source bundle (`Get-BundlePatchFiles` takes every patch in `patches`) and `SOURCES.txt` then say the binary contains two patches it does not contain. The corresponding source is then wrong. Also, a runner rebuild of this commit cannot reproduce the pin, which the manifest's comment claims it does. No exploit follows: the shipped binary is still the reviewed, pinned build. The risk is licence accuracy and provenance.
- **Existing control:** `0.1.0-beta.1-checklist.md:55-57` (gate 2): "The release must ship on the local pin with the patches; the runner pin `45e34d4a` must not ship with this manifest." `0.1.0-notes.md:187-190` has the same TODO. `:53` of the checklist still says "pin `45e34d4a…bddb8c` unless a re-pin landed", which reads as if the old pin were fine.
- **Fix:**
  1. Do not run gate 2 until the local re-pin lands (`provenance: local`, two builds, patch SHA-256s). That pin is then checked against the patch files (`qemu-gate.ps1:48-54`).
  2. Make the tool enforce it: a runner pin records the patch list it was built with (for example `runner_patches`), and `qemu-gate.ps1` refuses a runner pin whose list differs from `patches`. Or, until the re-pin, move both patches to the "Pending" part of `QEMU-SOURCES.txt` and out of `patches` and `build-qemu-reims.sh` on the release branch.
  3. Reword checklist line 53 so it does not offer `45e34d4a` as an option for beta.1.

## Info

### FI1. The L-326 named events can be squatted by a same-user process

- **Where:** `src/wsm-runtime/src/wsmd.cpp:80-88` (`Local\WSMac.Quitting`, created at the Quit request and never closed), `:704-716` (the quit skips a Manager whose `ManagerWaiting.<pid>` event exists); `src/wsm-core/include/wsm/single_instance.hpp:34-52`; `src/wsm-runtime/src/wsm_manager_launcher.cpp:176-213`.
- **Analysis:** `Local\` names live in the user's session namespace. Any process that runs in that session can create them first.
  - It creates `Local\WSMac.Quitting` and keeps it. Every Manager start then waits 90 s with the notice and gives up with "WSMac is still closing". This is a DoS of the Manager start.
  - It creates `Local\WSMac.ManagerWaiting.<pid>` for the running Manager's pid (the pid is visible to the same user). A later Quit then leaves that Manager running after wsmacd exits. It stays as a window with no daemon.
  - It creates either name as another object type (a mutex), or with a DACL that refuses `SYNCHRONIZE`. Then `OpenEventW` fails and `event_exists` returns false. wsmacd's `CreateEventW` of the Quitting name also fails (a `NULL` handle, ignored). The result is the old L-326 behaviour, not a new failure. This degrades safely.
  - Nothing reads data from the events, and they gate no privilege. A process that can squat them can already hold `kManagerMutex`, or `kDaemonMutex`, which has the same DoS effect, or simply end WSMac's processes. So this adds no new capability. AppContainer processes have their own namespace and cannot reach these names. Whether a Low-integrity process can create them was not checked here.
- **Fix:** none needed for beta.1. If it matters later, give both events an explicit DACL for the user's SID only, and check `GetLastError() == ERROR_ALREADY_EXISTS` in wsmacd. wsmacd should own the Quitting event from its start, not from the Quit, so that a pre-existing name is detected and logged.

### FI2. The USB attach fallback uses a vendor and product filter only

- **Where:** `src/wsm-runtime/src/wsmd_routes.cpp:471-481`.
- **Analysis:** when the first `device_add` (hostbus plus hostport or hostaddr, plus vendor and product) fails, the route adds a second `usb-host` with only `vendorid` and `productid`, if exactly one listed device has that pair. QEMU's auto-check (every 2 s, `hw/usb/host-libusb.c`) then opens any device with that pair, on any port, for the life of that QEMU process. That includes a second identical device plugged in later, without WSMac's filter or a click. The filter still applies indirectly: a refused network adapter's pair is refused for every device (`usb_passthrough.hpp:44`), and the pair must belong to a listed device. QEMU's `usb_host_realize` normally succeeds with any well-formed filter and waits for the device, so this branch is probably reached rarely (for example a duplicate QOM id after a wsmacd restart, where the retry fails too). Not verified here.
- **Fix (optional):** drop the fallback. With the port-keyed filter and the shared UsbDk backend (`aa273ac`, once the local pin ships) it has no remaining purpose.

### FI3. Only boot-protocol HID devices are refused

- **Where:** `src/wsm-runtime/include/wsm/usb_passthrough.hpp:46` refuses class 0x03 only with subclass 0x01. `:53` lists every other device with vendor 0x05AC as "apple".
- **Analysis:** an Apple input device whose HID interfaces do not use the boot subclass would be listed. A wired Magic Trackpad might be one; no Apple device descriptor was checked here. A click on Connect then gives it to macOS, and Windows loses that pointer until Disconnect. That is the user's own action, with the keyboard still working, so the impact is small.
- **Fix (optional):** refuse a device whose interfaces are all HID (class 0x03), whatever the subclass. iPhones and iPads have no HID interface.

### FI4. `wsmac-sim delete` refuses `all` but not `unavailable`

- **Where:** `src/wsm-guest/agent/wsmac-sim.sh:99-105`.
- **Analysis:** `simctl delete unavailable` deletes every device whose runtime is missing, with its data. Those devices cannot boot, so the loss is small. The helper is not installed or shipped in beta.1: nothing in `src/`, `packaging/` or `scripts/` references it, only `tests/CMakeLists.txt:187`.
- **Fix (optional):** refuse `unavailable` with `all` (`case $1 in all|unavailable)`).

## Gate 7 findings: status at `eb6b627`

| ID | Fix | Status |
| --- | --- | --- |
| GL1 | `20ac740` | Present and correct. See below. |
| GI1 | `ecca785` | Present and correct. `tests/fork_hygiene_check.ps1:73-84` decodes each file with a strict UTF-8 decoder (`UTF8Encoding($false, $true)`). A file that is not valid UTF-8 is reported. The pattern adds `\x7F-\x9F` and uses `-cmatch` on decoded code points, so the bytes 0x80-0x9F inside multibyte sequences do not match. A BOM decodes to U+FEFF, which is outside the range. Fixtures cover DEL, C1, non-UTF-8 and clean UTF-8 (`tests/CMakeLists.txt`). |
| GL2 | - | Open, as in gate 7. The beta.1 and 0.1.0 notes list it as a known issue with a TODO for the PAC T2. |

**GL1 detail (`port_rules.hpp:102-174`, `ssh_port.hpp:104-129`, `wsmd.cpp:440`, `wsmd_routes.cpp:1512-1540`):**

- `AppliedForwards` records the forwards WSMac added to one QEMU pid. `of(p)` clears the list on a new pid. `remove_port_rule` removes only a recorded forward. So a command-line SSH forward is never removed. Every access holds `port_rules_mutex()`: tick, add and delete.
- `tick` skips a TCP rule on the running instance's SSH port and logs it (`:163-166`). It no longer removes before it probes. `find_forward` skips rules already in this QEMU, so an add made by the route before the tick is not applied twice.
- The pid comes from `RuntimeHost::pid()`, which reads the selected instance's `qemu.pid` and checks that the process runs the runtime's QEMU. The route and the tick use the same source. The selected instance changes only while no macOS runs (`/api/instances/default`, `wsmd_routes.cpp:833-834`), so the recorded list cannot belong to another running QEMU.
- `instance_ssh_port` skips TCP rule ports, also for the default 2322. `ensure_free_ssh_port` (`runtime_host.cpp:261-271`) can still move the SSH port onto a rule's port when another program holds the configured one. The tick then skips the rule instead of taking SSH. So the result is a rule that is not applied, never a lost SSH channel.
- The tick now runs with the pid even while QMP is not reachable yet. The HMP call then fails, `apply_port_rule` returns `nullopt`, and `applied_pid_` stays unset, so the next tick tries again. Nothing is recorded as applied.

## Checked, no finding

- **H11 USB filter (`59d6157`, `usb_passthrough.hpp:40-62`):**
  - Refusals come first and win over every allow rule. They are checked on the device triple and on every interface altsetting of the active (else first) configuration. Refused: hubs, mass storage, boot HID, the CDC network subclasses (ECM, ATM, MDLM, EEM, NCM, MBIM), RNDIS in both encodings, and any vid:pid behind a present Windows network adapter.
  - Allowed: Apple vendor, Bluetooth (E0/01/01), the listed USB-serial vendors, and CDC-ACM. Everything else is refused, so the filter is an allowlist.
  - The network-adapter check (`:98-130`) walks each Net-class device's instance ID and up to 8 parents. A composite child's `USB\VID_xxxx&PID_yyyy&MI_nn` parses (`%4x&PID_%4x`). Bluetooth PAN (`BTH...`) is skipped, so a Bluetooth radio is not refused for its PAN adapter. The Wi-Fi function of a combo chip (RTL8851BU) refuses the whole vid:pid, including its Bluetooth interface.
  - **Fail closed:** if the Net list cannot be read (`SetupDiGetClassDevsW` fails, or enumeration ends with any error other than `ERROR_NO_MORE_ITEMS`), `enumerate_usb` returns false. The GET then answers 503, and attach and detach answer 503 too, because the route enumerates before every action (`wsmd_routes.cpp:433-435`). The same happens if libusb is missing or an export is missing.
  - The descriptor layouts (`:140-148`) match libusb.h on x64. The device list and config descriptors are libusb's cached copies; nothing calls `libusb_open` or reads a string descriptor. `libusb_get_port_numbers` with a 7-byte buffer returns an error on overflow, and `usb_port_path` then gives an empty string. A path longer than 15 characters also gives an empty string (falls back to hostaddr).
- **Attach (`wsmd_routes.cpp:424-493`):**
  - The guest cannot attach. `/api/usb/devices`, `/attach` and `/detach` are registered with `is_public = false` and `guest_reachable = false` (`:491-493`). So they need the API token, and `api_router.cpp:156` answers a guest connection 403.
  - The body is range-checked (bus and address 0-255, vendor and product 0-65535). Attach needs exactly one listed device with all four values; a refused device is never in the list.
  - Commands: `usb_host_add_command` builds the QMP JSON with `nlohmann::json`. The port is digits and dots from `usb_port_path`. The QOM id is `wsmusb_` plus digits, `p`, dots and underscores, which is a well-formed QEMU id, so the concatenated `device_del` string cannot be injected. The filter always includes vendor and product. So a bus or address that differs between WSMac's list and QEMU's backend (UsbDk against WinUSB, L-1104) can at worst match another unit of the same model, never another model. Fallback: FI2.
  - Attach is refused while setup runs (`setup-running`), and the attached set resets when the QEMU pid changes.
- **`--list --usb` (`cli_control.cpp:191-208`, `cli_args.cpp`):** vendor and product are masked and printed with `%04x` into a 16-byte buffer. The bus and address are printed as numbers. `kind` and `port` are printed as received. wsmacd sends only its fixed kind strings and a digits-and-dots port. The CLI talks only to the authenticated local API. A fake listener on 17521 could print terminal escapes, but that listener problem was already covered (gap G4). `--usb` is refused with `--online`, outside `--list`, and with the verbs that take no options. The Manager renders the new `kind` and `port` with `textContent` (`app.js`).
- **UsbDk and Reims-Go #111:** WSMac never sends HMP `info usbhost`. The only HMP command lines it builds are `hostfwd_add` and `hostfwd_remove` (`port_rules.hpp:33-43`, the only `human-monitor-command` in `src/`). `src/`, `packaging/`, `scripts/` and `tests/` contain no `usbhost` command. In the pinned `reims-ctl.exe`, `usbhost` appears only as two adjacent config keys (`usb`, `host_disk`), not as a command. wsmd's lister uses UsbDk where it is installed, but it opens no device (see above). #111's resets come from `libusb_open` on every device. Under UsbDk, QEMU opens only the devices that match a `usb-host` filter that wsmd added, and that is intended. With the pinned `45e34d4a`, QEMU does not use UsbDk at all (L-1104).
- **`qemu-usbdk-backend.patch`:** `libusb_set_option(ctx, LIBUSB_OPTION_USE_USBDK)` runs right after `libusb_init`, before any other call on that context, which libusb requires. It is guarded by `CONFIG_WIN32` and API version `0x01000106` (the option exists from 1.0.22; the build uses 1.0.30). A failure logs one warning and keeps WinUSB. `rc` is reused and not returned, so a missing UsbDk does not fail `usb_host_init`. Correct.
- **`qemu-whpx-win10-reset-state.patch`:**
  - The register array has 10 names and 10 values. Index 8 is DR6 = `0xffff0ff0` and index 9 is DR7 = `0x400`, which are the SDM reset values. The others are zero.
  - The registers are set one at a time, only at `WHPX_LEVEL_RESET_STATE` and only without `WHvResetPartition`. QEMU's own event flags are cleared at every reset.
  - The APIC base write now also runs at reset level. Its value is QEMU's reset APIC state, not a guest-chosen value.
  - The extra `error_report` on an unexpected VP exit uses matching format types (`PRIx64` for 64-bit values, `%u` for promoted bitfields). It writes the guest's RIP, CR3 and IDT to the QEMU log, which can reach a diagnostic report. That gives guest kernel addresses only, and the user checks the report before sharing it.
  - Nothing here widens what the guest can reach. The patch compiled in the local and runner builds recorded in `STATUS.md` and L-224; it was not built here.
- **Local pin gate and `-QemuDir` (`4e96810`, `68e9db6`):**
  - `Select-ReleaseQemu` (`stage-utils.ps1:48-86`) takes exactly one source, chosen by the manifest in the archived source of `-Commit`. A local pin refuses `-QemuArtifact`, and a runner pin refuses `-QemuDir`.
  - The stripped `qemu-system-x86_64.exe` must equal `stripped_sha256`. A local folder must match `files` exactly: nothing extra and nothing missing.
  - `build-release.ps1:93`, `:113` gates the staged copy again, before and after strip. So a folder changed between the first check and the copy is still caught.
  - Neither `qemu-gate.ps1` nor its callers have a skip switch or an environment override. `-Manifest` and `-PatchDir` exist, but `Select-ReleaseQemu` and `build-release.ps1` never pass them. An empty or unknown `provenance` is refused, except `''`, which is treated as runner. A placeholder SHA-256 fails closed.
  - `WSM_STRIP` or `-Strip` selects the strip tool, but its output must still hash to the pin.
  - Limit (by design, owner 2026-12-10): a local pin's builds are recorded by the person who edits the manifest. The gate checks that the record is consistent, not that the builds happened. The trust therefore rests on the reviewed manifest commit, as it does for the runner run ids. Gap: FL1.
- **`wsmac-sim.sh` (`7bdc24f`):**
  - Every argument is double-quoted and passed to `xcrun` or `xcodebuild` as one word. Nothing goes through `eval` or `sh -c`.
  - `word` refuses empty values and leading `-`, so no simctl option can be injected. Arguments after a bundle id go to the app, as simctl defines.
  - `delete all` is refused (`:103`). `install` needs an existing `*.app` directory.
  - The helper handles no credentials, token or password. It is not installed in beta.1. Gap: FI4.
- **L-326 Manager wait:**
  - The waiting Manager closes its own mutex handle before each retry, so it never blocks itself. It closes its waiting marker when it starts normally, so the next quit closes it as usual.
  - The 90 s limit bounds the wait.
  - wsmacd checks the marker before posting `WM_CLOSE` and again before terminating, and it still checks `process_runs_executable` before `TerminateProcess`. Squatting: FI1.
- **`c486dad` (Close target):** `own_title_buttons` accepts measured minimize and zoom centres only within 9 points of a profile layout spot. That narrows which window's buttons are learned. Clicks still go only into the guest (as gate 7 found for `close_plan`). A front window offset by exactly the difference between the two layouts could still pass. That is a guest-side misclick, not a security issue.
- **`ba3ab56` ("In use"):** the Manager redraws the instance list when wsmacd's instance changes. Display only; it uses the existing `textContent` rendering.
- **`cd8632d` (Alt+F4 Alt release):** on the first Alt+F4 press only (bit 30 clear), the compositor sends two key releases (`pressed = 0`) for VK_LMENU and VK_RMENU, to the focused WSMac window's id, then posts `WM_CLOSE` to that same window. Nothing is injected into Windows. A release without a press is harmless in macOS. No other modifier state changes.
- **`installer-t2.ps1` `@()` fixes (`a7702c7`):** `:89`, `:161`, `:327` wrap pipeline results in `@()` before `.Count`. This fixes PS 5.1 counting one process as none. Before, `StopDist` could report "not running" and skip the stop. The G4 listener check and the G5 `finally` are unchanged.
- **Docs commits:** no token, password, private key or `Bearer` value in the added lines of the range. The added docs lines hold no C0 control other than tab, LF and CR, no DEL and no C1 control.

## Coverage

### Reviewed here

| Commit | Item |
| --- | --- |
| `59d6157` | H11-1, H11-2 host: USB filter, network-adapter refusal, port-keyed attach, `--list --usb` |
| `aa273ac` | `qemu-usbdk-backend.patch`, manifest and build script (FL1) |
| `f5da0af`, `d424eeb` | `qemu-whpx-win10-reset-state.patch` and its listing (FL1) |
| `4e96810` | QEMU gate local pin |
| `68e9db6` | `release-local.ps1 -QemuDir`, `Select-ReleaseQemu` |
| `7bdc24f` | `wsmac-sim.sh` and its test (FI4) |
| `a7702c7` | L-326 named events (FI1); `installer-t2.ps1` `@()` fixes |
| `20ac740` | GL1 fix |
| `ecca785` | GI1 fix |
| `c486dad` | Close target: own title buttons |
| `ba3ab56` | "In use" follows wsmacd's instance |
| `cd8632d` | Alt+F4 releases Alt in macOS |
| `929630d`, `9fb850e`, `048c120`, `1f6d14a`, `08233f6`, `614c7eb`, `43b6136`, `c459b60`, `a14829d`, `4f6e561`, `eb6b627` | Docs only: checked for secrets and control characters; `929630d`, `a14829d` and `eb6b627` also read for the H11, L-1104 and GPL-pin context |

### Skipped

None. Every commit in `d214c75..eb6b627` is listed above. Pre-existing code is cited only where the new code depends on it.

## Release verdict

Nothing in `d214c75..eb6b627` blocks `0.1.0-beta.1` on security grounds. There is no High or Medium finding.

- **FL1:** a condition on gate 2, not on the code. Ship only on the local re-pin that contains both patches, as the checklist says. Better, make `qemu-gate.ps1` refuse the mismatch. Until then, the GPL bundle would misstate the shipped QEMU.
- **GL2 (gate 7):** still open. Run the PAC T2, or keep the known-issue entry.
- **FI1-FI4:** optional hardening.
