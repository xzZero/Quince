# Quince roadmap status

Source of truth for resume. States: todo, in_progress, done, blocked.

| Phase | Task | Title | State | Commit | Updated |
| --- | --- | --- | --- | --- | --- |
| P0 | A1 | Toolchain under `~/Working_2` | done | ledger | 2026-12-10 |
| P0 | A2 | Public GitHub repo with fresh history | done | 5f37f9c | 2026-12-10 |
| P0 | A3 | Feasibility gate | blocked | owner decision: kernel 7.2 (L-001) | 2026-12-10 |
| P0 | B1 | Roadmap files and working method | done | a86e860 | 2026-12-10 |
| P0 | B2 | Porting map | done | dec21b1 | 2026-12-10 |
| P0 | B3 | Remove Windows-only files and rename products | done | 719d160 | 2026-12-10 |
| P0 | B4 | Linux CMake build of the portable core | done | b3c81dc, faecb44 | 2026-12-10 |
| P0 | B5 | CI on GitHub Actions | done | ef3eb10 | 2026-12-10 |
| P0 | B6 | Graphify, phase review and PR | done | 184b71a | 2026-12-10 |
| P0 | beta.1 | Import WSMac 0.1.0-beta.1 tree (PR #3) | in_progress | 145a69f | 2026-12-11 |

## Phase assignments from the beta.1 import

Owner-accepted (PR #3 review, 2026-12-11); the porting map carries them:

- P1: `keyboard_map.hpp` (pure `KeyboardMap`/`MacKey` types split out of `input_map.hpp`, needed by `wsmac_config.hpp` and `wsmd_routes.hpp`), `guest_clock`.
- P2: `keychain`, `devtools`, `git_credential`.
- P3: `wsmac-bench`, `input_map` (VK/`KeyMapper` parts), `port_rules`, USB (`usb_passthrough`, usb filter test).
- P4: `instance_snapshot`.

The P1 and P2 plans are amended for these in the next plan round.

