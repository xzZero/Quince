# WSMac sync: release/0.2.0 @ 37617e6

Third import of WSMac (CLAUDE.md section 13, "WSMac release sync"). The previous import was
2ba1e26 (WSMac release/0.1.0-beta.1 4d55789). 37617e6 is release/0.2.0's head; it contains tag
v0.1.0 (6c7cfd0). This import covers the 23 upstream commits 4d55789..37617e6
(59 files, +12924/-394, most of it the `upstream-offers` patches).

## Import

- Import commit `fac30cf`: WSMac's tree for 37617e6, committed with
  `git commit-tree 37617e6^{tree} -p 2ba1e26`. Its only parent is 2ba1e26; no WSMac commit is
  reachable from it (`git merge-base HEAD upstream/main` fails).
- The merge into `phase/wsmac-sync-0.2.0` applies the P0 rules:
  - Windows-only files stay deleted: `packaging/{build-release,release-local,stage-utils,verify-release}.ps1`,
    `packaging/tests/{packaging,verify-release}-tests.ps1`, `tests/t2/installer-t2.ps1`,
    `src/wsmac-cli/wsmac-version.rc.in`, `docs/release/0.1.0-beta.1-notes.md`,
    `docs/release/0.1.0-{checklist,notes}.md`, `docs/release/0.2.0-{checklist,notes}.md`,
    `docs/roadmap/reports/KB.md`.
  - Not carried: `docs/roadmap/reports/upstream-offers/` (P8-7, WSMac's security patches offered to
    WSM 0.2.6). They are Windows patches against WSM, and every fix in them is already in the
    WSMac code Quince ports (P1). Like the other WSMac reports, it stays out; its `.gitattributes`
    line too.
  - Quince wins in `CMakeLists.txt` (project Quince 0.1.0), `tests/CMakeLists.txt`,
    `tests/wsmac_product_tests.cpp`, `src/wsm-runtime/include/wsm/version.hpp.in`,
    `src/wsmac-cli/CMakeLists.txt`, `tests/fake_ssh.cpp` and `docs/roadmap/limitation.md`.
    The 0.2.0 version bump is WSMac's number, not Quince's; `wsmac_cli_control_tests.cpp` keeps 0.1.0.
- Taken:
  - L-603: choosing `mac-style` turns on `keyboard.captureSystemKeys` in the same write and the
    answer says `capture_turned_on` (`wsmd_routes.cpp`, its route test, `app.js` toast and
    `settings_keyboard_test.js`, `docs/settings.md`).
  - P7-A: guest setup installs `wsmac-sim` as `/usr/local/wsmac/bin/wsmac-sim`
    (`guest_setup.hpp/.cpp`, `wsmac-guest-setup.sh`, both tests).
  - L-405 guest side: `wsmac-devtools.sh` installs MacPorts 2.12.7 instead of Homebrew, and its test.
    Host side (`devtools.hpp`, `cli.hpp`, `cli_control.cpp`, their tests) came in as WSMac source;
    those files are not built until their port.
  - L-805: maclator and rebar notices dropped (`NOTICE`, `THIRD_PARTY_NOTICES.md`, `LICENSES/third-party/`).
  - `wsmac_session_tests.cpp` probe fix (Windows source, port P2).
- No new file under the porting-map trees, so no new porting-map row
  (`scripts/porting-map-check.sh` exits 0).

## Port backlog

| Upstream commit | Files | What changed | Quince target | Phase | Notes | Status |
| --- | --- | --- | --- | --- | --- | --- |
| cc15567, dc290e8 (L-405) | `devtools.hpp`, `wsmd_routes.cpp` (devtools route), `guest_setup.hpp/.cpp` (`kGuestScriptTimedOut`), `cli.hpp`, `cli_control.cpp`, tests | MacPorts 2.12.7 pin (`kPortPin`, team QTA3A3B7F3) replaces Homebrew; job limit 3 h (`kDevtoolsTimeoutMs`); a timed-out script returns `kGuestScriptTimedOut` (258) and the job says softwareupdate may still run; CLI waits 3 h 15 min (`kDevtoolsWaitMs`) | the P2 devtools route and CLI; `run_guest_script` on `guest_exec_lines` needs a distinct timeout code | P2 | `devtools.hpp` and the CLI files here are already the MacPorts version; the P2 branch must take them. Quince's `run_guest_script` returns -1 on timeout: add the 258 code when the devtools route is ported | done: a3dec4e (MacPorts pin, 3 h job limit, `kGuestScriptTimedOut` 258 from `run_guest_script`, CLI waits 3 h 15 min) |
| f468fbb (version label) | `CMakeLists.txt`, `version.hpp.in`, `wsmac-version.rc.in`, `wsmac_product_tests.cpp` | `WSM_VERSION_LABEL` cache variable: the full release version (`0.1.0-beta.1`) in `--version`, `/api/health` and the Manager; file versions stay numeric | Quince `CMakeLists.txt`, `version.hpp.in` | P8 | Set by WSMac's release script; Quince's release build (P8) sets it. Use a Quince name (`QUINCE_VERSION_LABEL`) | done: 7eea4b4 (`QUINCE_VERSION_SUFFIX` cache variable: the full release version, for example `0.1.0-beta.2`, in `--version`, `/api/health` and the Manager; `release.yml` checks the tag against it) |
| 910082b | `tests/fake_ssh.cpp`, `tests/wsmac_session_tests.cpp` | L3 handle probe compares the object, not only the handle value | - | n/a-Windows | Quince's fake ssh is POSIX; fd inheritance is checked differently | n/a on Linux: Windows handle probe; the POSIX fake ssh checks fds differently |
| 3fd7564 (L-603) | `docs/settings.md`, `index.html` text | "Send Windows shortcuts to macOS" | Manager text | P3 | The Linux wording (Super key, the desktop's shortcuts) comes with the P3 input path | done: b67ed18 ("Send desktop shortcuts to macOS", Super key wording in `index.html` and `docs/settings.md`) |
| 3bd7f54 (P8-7) | `docs/roadmap/reports/upstream-offers/` | Patches offered to WSM | - | n/a-Windows | Not carried | n/a on Linux: Windows patches against WSM, not carried |
| 15736f0, c9c28ce, d8fe52b, f7eceb2, 867694d, 2efc0e8, 0e909b0 | `docs/release/*`, `docs/roadmap/limitation.md`, `packaging/*.ps1`, `tests/t2/installer-t2.ps1` | 0.1.0 and 0.2.0 release notes, checklists, provenance, installer test; version 0.2.0 | - | n/a-Windows | WSMac release docs and Windows packaging | n/a on Linux: WSMac release docs and Windows packaging |
