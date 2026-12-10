# Quince known limitations

This file lists limits found during development and testing that are not fixed yet. Each entry gives what fails, the evidence, the workaround, and where a fix is planned. When a limit is fixed, move its entry to "Resolved" with the commit. Entries are numbered `L-<phase><nn>`.

Agents: add new entries under your phase heading only, to avoid merge conflicts between phase branches.

WSMac history: see upstream.

## Open

### P0

- **L-001 reims GPU VM refused on kernel 7.0.** `reims-ctl doctor`: "a VM on reims-vgpu's GPU needs Linux 7.2 or later: before 7.2 a udmabuf over large pages is malformed, and an AMD GPU is bound to the wrong pages". Host runs 7.0 (owner: no kernel upgrade). Workaround: none yet; owner decision pending (7.0 workaround without large pages, side-by-side 7.2 kernel, or CLI-only). Fix: P0 gate A3.
- **L-002 reims QEMU not built.** `make qemu` stops building SDL3: no XTEST dev package. Workaround: none. Fix: owner-approved apt X11 dev packages, then A3 G1.
- **L-003 Quadro M2200 not usable.** No nvidia or nouveau module loaded; `reims-ctl gpus` lists only the HD 630. Workaround: use the HD 630. Fix: owner driver install (HUMAN-QUEUE), A3 G4.
- **L-004 /dev/udmabuf not openable by the user.** Permission denied; guest can crash at high resolutions without it. Workaround: none. Fix: owner adds user to the `kvm` group.
- **L-005 Most host sources not built on Linux.** 7 of 44 host sources build; the rest are `port` rows in `docs/quince-analysis/porting-map.md`. Fix: P1-P3.

## Resolved
