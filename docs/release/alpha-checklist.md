# Quince alpha: go/no-go checklist

The alpha is P3 (desktop) + P4 (instances) + P8 (release). P5 (performance) comes after it (owner, 2026-12-11).
The owner ticks a gate before publishing the draft release that `release.yml` creates. A gate is ticked
only with its evidence linked or recorded here. "Owner" is the repository owner; "Agent" is a coding agent
whose result the owner checks. Agents never tag, publish or dispatch workflows.

**Release commit:** `<fill in>` · **Version:** `0.1.0-alpha.<n>` · **Decision:** go / no-go · **Date:**

## Entry

- [ ] **The alpha scope is on the default branch.** Owner (merges), Agent (conflicts).
  - Evidence: the release commit contains P3, P4 and P8 (the P8 PR merged).
  - `workflow_dispatch` runs only once `qemu-build.yml` is on the default branch. That happens when the P8
    PR is merged, or earlier through a PR that carries only `.github/workflows/qemu-build.yml` (and
    `scripts/reims-pins.env`, `scripts/build-qemu-reims.sh`, `scripts/check-apt-snapshot.sh`, `packaging/build-deps-apt.txt`).
- [ ] **The QEMU pin is filled.** Owner (dispatches), Agent (fills).
  - Evidence: `qemu-build.yml` dispatched twice on the same commit (`gh workflow run qemu-build.yml --ref <branch>`),
    both `SHA256SUMS` equal, `packaging/qemu-manifest.json` has `provenance: runner`, both run ids, and
    `packaging/qemu-gate.sh --dir <extracted qemu-reims>` prints `qemu-gate: ok`. Steps: `task-B3-report.md` (owner steps 1-6).
- [ ] **Parked release-gate items are closed** (each is its own item below, in Standard gates 1, 3, 4, 5, 6 and 9).

## Standard gates

1. [ ] **Build and tests.** Agent (runs), Owner (confirms).
   - Evidence: CI green on the release commit (run URL); full `ctest` passes; every `quince_packaging_*` test
     passes (`patches`, `notices`, `qemu_gate`, `apprun`, `verify_release`, `checklist`); `scripts/porting-map-check.sh` exits 0.
   - `tests/notices-tests.sh` is executable (`+x`) in git, and `common-licenses/GPL-2` is copied into the bundle (N1).
   - `-ffile-prefix-map` is still in the CI build flags of `release.yml` (V1).

2. [ ] **Assets.** Owner (pushes the `v<v>` tag), Agent (lists).
   - Evidence: the draft release from `release.yml` on the owner's tag has exactly three assets with their SHA-256:
     `Quince-<v>-x86_64.AppImage`, `Quince-<v>-gpl-sources.tar.xz`, `SHA256SUMS-<v>.txt`.

3. [ ] **`verify-release.sh` on the downloaded draft.** Agent (runs), Owner (confirms).
   - Evidence: `gh release download v<v> -R xzZero/Quince -D <empty dir under ~/Working_2/.quince-dev/tmp>`, then from a
     checkout of the release commit `packaging/verify-release.sh --dir <dir> --tag v<v>`: every check PASS. Record the output.
   - Parked items checked here, on the real AppImage (not the test hook `QUINCE_VERIFY_EXTRACTED`):
     - the real `--appimage-extract` path runs and the tree checks pass (V1);
     - `.upd_info` is absent (no updater: `verify-release.sh` "no updater");
     - `RUNTIME_SHA256` and `packaging/ubuntu-sources.lock` match the shipped runtime and libraries (V1).
   - Licence texts in the GPL bundle and notices (N1): the musl and squashfuse licence texts are present, and the
     runtime-linked libfuse and zstd versions are named and match what the runtime links (`readelf -d`), with their sources.

4. [ ] **GPU guest test on the shipped QEMU.** Agent (runs, **[T2, GPU VM, golden overlay]**), Owner (frees the GPU and VM).
   - Evidence: with the QEMU from the downloaded AppImage: Intel HD 630 (and the Quadro M2200 if G4 passed): Metal shown
     in `system_profiler SPDisplaysDataType`, an app draws and takes input.
   - On the QEMU rebuilt by the runner (B2): the guest setup payload stick (vvfat) mounts and runs, and audio is audible.

5. [ ] **Fresh Tahoe install from the downloaded AppImage.** Agent (runs, Z2(b) **[T2 alone]**), Owner (accepts Apple's licence, frees the disk).
   - Evidence: clean `HOME`, `./Quince-<v>-x86_64.AppImage install`, `quince --install --version tahoe --accept-license`
     to ready; `quince sw_vers`; TextEdit opens and takes typing; Metal shown; `quince --status` and `--shutdown` work.
   - AppRun must `exec` quinced so the process id equals the unit's `MainPID`: checked on the real AppImage
     (`systemctl --user show -p MainPID quinced`, compare with `pgrep -x quinced`) (A3/A2).
   - Sequoia and Sonoma installs (fallback display, no Metal) are recorded if run; they are not a gate.

6. [ ] **Install, re-install and uninstall on a clean Ubuntu 24.04.** Agent (runs, Z2(a) **[T2 parallel ok]**).
   - Evidence: `install`; `check` lists missing packages with the apt line; `quince --version`; `systemctl --user start quinced`
     and `quince --status` rc 0; install again (stop/start order); `uninstall` leaves no unit, links or desktop file and keeps data;
     `uninstall --purge --yes` removes the data. Kernel of the image and the outputs go in `docs/roadmap/reports/P8.md`.
   - FUSE fallback: with FUSE unavailable, `--appimage-extract-and-run` starts the AppImage.

7. [ ] **Security review** of everything since the last review. Agent (reviews), Owner (accepts remaining risks).
   - Evidence: a report under `docs/roadmap/reports/` covering P3, P4 and P8 (installer and `AppRun`, release workflow,
     `verify-release.sh`); each finding fixed or recorded as a limit in `limitation.md`.

8. [ ] **Notes match the release.** Agent (updates), Owner (approves).
   - Evidence: [0.1.0-alpha.1-notes.md](0.1.0-alpha.1-notes.md) (copied for each version) has no `TODO`, the final version and
     file names, the T2 results above and the open known issues. It keeps: the SHA256SUMS check (unsigned, L-802); the
     prerequisites line (L-803); the kernel-7.0 note (L-801, L-804); the macOS versions line (L-312, L-403); the FUSE
     fallback; and "no automatic updates". The draft's body is replaced with it.

9. [ ] **Owner steps.** Owner.
   - Evidence: the P8 PR merged; tag `v<v>` pushed; notes approved; `docs/LEGAL.md` signed off if it changed since the last
     sign-off (state the date); `docs/` notices confirmed if a pin changed (`packaging/copy-notices.sh` output reviewed);
     draft published.

## Release text

The draft's body is the approved notes file. Check the asset names in it against gate 2 before publishing.

## After publishing

- [ ] **Published.** Owner. Evidence: the release URL. `gh release download` of the public release matches `SHA256SUMS-<v>.txt`.
- [ ] **Records.** Agent. Evidence: `STATUS.md`, `HUMAN-QUEUE.md` and `CHANGELOG.md` name the release; this list is
  copied to `docs/release/` under the next version if another alpha follows.
