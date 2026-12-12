# WSMac sync: release/0.1.0-beta.1 @ 4d55789

Second import of WSMac's `release/0.1.0-beta.1` (CLAUDE.md section 13, "WSMac release sync").
The previous import was 4bdba48 (WSMac eb6b627). This one covers the 16 upstream commits
eb6b627..4d55789 (31 files, +1154/-480).

## Import

- Import commit `2ba1e26`: WSMac's tree for 4d55789 (`45daa734`), committed with
  `git commit-tree <tree> -p 4bdba48`. Only the tree and blob objects were copied
  (`rev-list --objects` of the tree, `pack-objects`, `unpack-objects`); no WSMac commit object.
  Its only parent is 4bdba48, and neither eb6b627 nor 4d55789 is reachable from it.
- The merge into `phase/wsmac-sync-0.1.0-beta.1-4d55789` applies the P0 rules:
  - Windows-only files stay deleted: `packaging/qemu-gate.ps1`, `packaging/tests/*.ps1`,
    `docs/release/0.1.0-beta.1-{checklist,notes}.md`, `docs/roadmap/reports/qemu-usbdk.md`.
  - The new `docs/roadmap/reports/security-review-beta1-final.md` is not carried, like the earlier
    WSMac reports P0 removed. Its findings that matter on Linux are rows below.
  - Quince wins in `docs/roadmap/STATUS.md`, `docs/roadmap/limitation.md`, `docs/settings.md` and
    `packaging/qemu-manifest.json`.
  - Files ported in P1 and files waiting for their port phase keep Quince's version; the upstream
    changes are the backlog below.
- Taken as is: FI4 (`src/wsm-guest/agent/wsmac-sim.sh`, verdict builds, and its test).
- No new file under the porting-map trees, so no new porting-map row.

## Port backlog

Phase: P1-fix-now (a gap in code P1 already ported), P2, P3, P8, n/a-Windows, or taken.

| Upstream commit | Files | What changed | Quince target | Phase | Notes | Status |
| --- | --- | --- | --- | --- | --- | --- |
| 4874536 (L-120, cancel) | `reims_runner.cpp`, `provisioner.cpp`, `tests/fake_reims_ctl.cpp`, `tests/wsmac_reims_runner_tests.cpp` | A cancel or timeout returns only once every process of reims-ctl's tree has ended (at most 10 min); setup detail shows "Stopping. This can take a few minutes." | `src/wsm-runtime/src/reims_runner.cpp` (cancel path, `kill_owned`), `src/wsm-runtime/src/provisioner.cpp` (`cancel`), `src/wsm-core/include/wsm/child_processes.hpp` | P1-fix-now | `kill_owned` waits for reims-ctl, then SIGKILLs its group but does not wait for the group's other members (reims-util), so setup can report "cancelled" while a download still writes. Fix: after the group SIGKILL, wait (bounded) until `kill(-pgid, 0)` gives ESRCH; add the "Stopping" detail. Low on Linux: no NTFS zero-fill, SIGKILL ends a writer fast. Test as upstream: a fake reims-ctl whose grandchild keeps writing | done: 223f18f (cancel waits until `kill(-pgid, 0)` fails, at most 10 min; "Stopping. This can take a few minutes."; fake reims-ctl grandchild test) |
| 4874536 (L-120, config) | `wsmd_routes.cpp`, `tests/wsmac_wsmd_routes_tests.cpp` | `.wsmacconfig` replace retries `MoveFileExW` 10 times on a sharing violation | - | n/a-Windows | Quince writes with `rename(2)`, which an open reader does not block | n/a on Linux: `rename(2)` is not blocked by an open reader |
| 9b9b27c (FI2) | `wsmd_routes.hpp`, `wsmd_routes.cpp`, `tests/wsmac_wsmd_routes_tests.cpp` | USB attach no longer retries with a vendor/product-only `usb-host` filter; a failed `device_add` is a 409. `WsmdContext::usb_devices` test hook; route test sends exactly one `device_add` with hostbus and hostport | `src/wsm-runtime/src/wsmd_routes_desktop.cpp` (USB route), `wsmd_routes.hpp`, `tests/wsmac_wsmd_routes_desktop_tests.cpp` | P3 | The retry block is still in `wsmd_routes_desktop.cpp` (not built until P3). Remove it before that group is built (security fix) | done: 904063d (USB goes through `reims-ctl usb`, by port; the QMP retry with a vendor/product-only filter was never built; `usb_host_add_command` always sets hostbus and hostport or hostaddr) |
| security review (FI3, open) | `usb_passthrough.hpp` | USB filter refuses boot-protocol HID only; an Apple-vendor HID without the boot subclass is listed | `src/wsm-runtime/include/wsm/usb_passthrough.hpp` | P3 | Open upstream (optional); check when USB passthrough is ported | done: d29e92e (any HID interface is refused, boot or not, whatever the vendor) |
| dd75d5c (B-6) | `wsmac_config.hpp`, `wsmd_routes.hpp/.cpp`, `wsmd.cpp`, `input_map.hpp`, `window_streamer.hpp/.cpp`, `app.js`, `index.html`, `docs/settings.md`, tests (`wsmac_config_tests`, `wsmac_input_map_tests`, `wsmac_wsmd_routes_tests`, `settings_keyboard_test.js`) | Mouse scroll direction setting `[input] scrollDirection` (`windows` default, `natural`); saved from Settings > Keyboard "Mouse", applied to the wheel path at once (`apply_scroll`); Shift+wheel follows it | config and route: `wsmac_config.hpp`, `wsmd_routes.cpp`; wheel: P3 Wayland input → QMP; UI: `src/wsm-manager/` | P3 | Lands with the P3 input path (config key alone does nothing). Quince names win: the value `windows` needs a Linux name (for example `traditional`); docs/settings.md section comes with it | done: 05c56a1 (`[input] scrollDirection = traditional` or `natural`, Settings > Keyboard > Mouse, applied at once) |
| 2e28d4b (FI4) | `src/wsm-guest/agent/wsmac-sim.sh`, `tests/wsmac-sim-tests.sh` | `wsmac-sim delete unavailable` is refused like `delete all` | same files | taken | Merged here; the test keeps Quince's `$TMPDIR` path | done: 2ba1e26 (taken in the import) |
| c37438e (FL1) | `packaging/qemu-gate.ps1`, `packaging/qemu-manifest.json`, `packaging/tests/*.ps1` | QEMU gate refuses a pin whose recorded patches differ from the manifest's list | the P8 Linux QEMU pin gate (replaces `qemu-manifest.json`) | P8 | Rule to keep: the Linux gate compares the patch list (and patch SHA-256s) of the build with the manifest | done: f039ba3 (`packaging/qemu-gate.sh` checks the manifest patch list, order and SHA-256s against `QEMU-SOURCES.txt` and the patch files) |
| 952e466, 8c83a20 (L-224, L-1104) | `packaging/qemu-manifest.json`, `packaging/tests/qemu-gate-tests.ps1`, `docs/roadmap/*` | Windows QEMU re-pinned to two identical local builds with the WHPX reset-state and UsbDk patches | - | n/a-Windows | WHPX and UsbDk patches do not apply to KVM/libusb on Linux. The "two identical local builds, patch SHA-256s" pin method is an input for P8 | n/a on Linux (Windows-only, see Notes) |
| 4d55789 | `packaging/tests/qemu-gate-tests.ps1` | Test flake on held temp files | - | n/a-Windows | | n/a on Linux (Windows-only, see Notes) |
| a16d248, bdf3330 | `docs/roadmap/reports/security-review-beta1-final.md` | Final beta.1 security review (FL1, FI1-FI4) | - | n/a-Windows | Report not carried; FI1 (named-event squatting) is Windows-only; FL1, FI2, FI3, FI4 are rows above | n/a on Linux (Windows-only, see Notes) |
| 702a4dc, de5136a | `docs/release/0.1.0-beta.1-*.md`, `docs/roadmap/limitation.md` | beta.1 RC1 installer results (R-1, L-120), final notes and checklist | - | n/a-Windows | WSMac release docs; L-120's Linux part is the first row | n/a on Linux (Windows-only, see Notes) |
