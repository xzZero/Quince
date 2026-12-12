# Quince alpha: go/no-go checklist

The alpha is P3 (desktop) + P4 (instances) + P8 (release). P5 (performance) comes after it (owner, 2026-12-11).
The owner ticks a gate before publishing the draft release that `release.yml` creates. A gate is ticked
only with its evidence linked or recorded here. "Owner" is the repository owner; "Agent" is a coding agent
whose result the owner checks. Agents never tag, publish or dispatch workflows.

**Release commit:** `<fill in>` · **Version:** `0.1.0-alpha.<n>` · **Decision:** go / no-go · **Date:**

## Owner steps, in order

This is the only list of owner steps; the gates below refer to it. Agents never merge, dispatch, tag or publish.

1. **Merge** the P3, P4 and P8 PRs. `qemu-build.yml` is already on the default branch (PR #10), so `workflow_dispatch` works.
   A workflow-only PR, if one is ever needed again, carries `.github/workflows/qemu-build.yml`, `scripts/reims-pins.env`,
   `scripts/build-qemu-reims.sh`, `scripts/check-apt-snapshot.sh`, `scripts/build-deps-apt.txt`, `scripts/cmake-sdl-wrapper.sh`
   and `packaging/patches/`.
2. **Dispatch `qemu-build.yml` twice and pin the result (done; again only if a pinned input changes).** The pin needs a
   matching pair of runs (L-807).
   1. Dispatch on one commit: `gh workflow run qemu-build.yml --ref <branch>` (or Actions tab, Quince QEMU build,
      Run workflow). Each run takes about 15 min. List the run ids with `gh run list --workflow qemu-build.yml -L 3`.
   2. `UBUNTU_SNAPSHOT` in `scripts/reims-pins.env` is final (`20261211T000000Z`) and must not change: a new value means
      new runs and a new pin.
   3. Download them: `gh run download <id> -D ~/Working_2/.quince-dev/cache/p8/qemu-<id>`. Each holds `qemu-reims.tar`; extract it.
      Two `SHA256SUMS` must be identical (dispatch a third run if the first two differ, L-807; if no two match, stop and record it).
   4. Fill `packaging/qemu-manifest.json`: `provenance: runner`, `source_runs: ["<id1>","<id2>"]`, `stripped_sha256` = the hash of
      `bin/qemu-system-x86_64` from `SHA256SUMS`, `files` = every other `SHA256SUMS` line as `path: sha256`.
      `packaging/qemu-gate.sh --dir <extracted qemu-reims>` must print `qemu-gate: ok`.
   5. Guest-test that QEMU (gate 4's setup stick and audio checks).
2a. **The pin release exists** (R-2, D-1; owner only, once per pin: agents never create releases). `release.yml` does not
   rebuild QEMU and no longer reads the run's artifact (GitHub deletes it 90 days after the run; run 48933932501's goes on
   **2027-03-12**): it downloads `qemu-reims.tar` and `SHA256SUMS` from the prerelease `qemu-pin-<source_runs[0]>` and checks
   `SHA256SUMS` against `packaging/qemu-manifest.json` (`qemu-gate.sh --sums`) before it unpacks, then gates the tree; a wrong
   hash fails the release. For the current pin, before 2027-03-12 (and the same way, with the new run id, after any re-pin):
   1. `d=~/Working_2/.quince-dev/cache/qemu-pin-48933932501; mkdir -p "$d"`, then
      `gh run download 48933932501 -R xzZero/Quince -p 'qemu-reims-*' -D "$d"` (one artifact, about the size of the tar;
      ledger it: `download`, remove `rm -rf "$d"`).
   2. `cp "$d"/qemu-reims-*/qemu-reims.tar "$d/" && tar -xOf "$d/qemu-reims.tar" qemu-reims/SHA256SUMS >"$d/SHA256SUMS"`.
   3. `bash packaging/qemu-gate.sh --sums "$d/SHA256SUMS"` must print `qemu-gate: SHA256SUMS ok`; to check the whole tree too,
      extract the tar and run `packaging/qemu-gate.sh --dir <extracted qemu-reims>` (`qemu-gate: ok`).
   4. `gh release create qemu-pin-48933932501 -R xzZero/Quince --prerelease --latest=false --target b2b56f1d574acca1939caeca7998a9c9d0af441b --title "QEMU pin 48933932501" --notes "Pinned QEMU build of qemu-build.yml run 48933932501 (packaging/qemu-manifest.json). Not a Quince release; release.yml fetches it." "$d/qemu-reims.tar" "$d/SHA256SUMS"`
      (the tag `qemu-pin-*` does not start `release.yml`, which runs on `v*` tags). Do not edit or delete this release
      while a manifest names its run. HUMAN-QUEUE P8-A1.
3. **Merge the pin** (commit `build(qemu): pin the reproducible runner build`, with the run ids and hashes in the body).
4. **Tag** `v0.1.0-alpha.1` on the merged commit and push the tag.
5. **`release.yml` makes the draft** (three assets). The first run WILL attach a fourth, `ubuntu-sources-runner.lock`, with a
   warning, because the committed lock comes from a local host (HUMAN-QUEUE P8-R1). Then: commit that file as
   `packaging/ubuntu-sources.lock`; delete the draft and its extra asset (`gh release delete v<v>`); delete the tag and push it
   again on the new commit (`git push --delete origin v<v>`, `git tag -f v<v> <commit>`, `git push origin v<v>`); the run starts
   again and must attach no fourth asset. Delete every stale draft before a re-run, and publish only the newest one. Any
   other failed run is gate 2's finding.
6. **Agent gates on the draft** (gates 2-8, Z2). The owner frees the GPU, the VM and the disk when asked.
7. **Owner reviews and publishes** (gate 9): approves the notes, signs off `docs/LEGAL.md` if it changed, confirms notices
   if a pin changed, and publishes the draft.

## Entry

- [ ] **Owner steps 1-4 are done.** Owner. Evidence: the release commit contains P3, P4 and P8; `packaging/qemu-gate.sh` prints
  `qemu-gate: ok` on the pinned tree; the `v<v>` tag exists.

## Standard gates

1. [ ] **Build and tests.** Agent (runs), Owner (confirms).
   - Evidence: CI green on the release commit (run URL); full `ctest` passes; every `quince_packaging_*` test
     passes (`patches`, `notices`, `qemu_gate`, `apprun`, `verify_release`, `checklist`); `scripts/porting-map-check.sh` exits 0.
   - `tests/notices-tests.sh` is executable (`+x`) in git, and `common-licenses/GPL-2` is copied into the bundle (N1).
   - `-ffile-prefix-map` is still in the top-level `CMakeLists.txt` (line 15), which `release.yml`'s Release build uses (V1).

2. [ ] **Assets.** Agent (lists; the tag and the draft are owner steps 4-5), Owner (confirms).
   - Evidence: the draft release from `release.yml` on the owner's tag has exactly three assets with their SHA-256:
     `Quince-<v>-x86_64.AppImage`, `Quince-<v>-gpl-sources.tar.xz`, `SHA256SUMS-<v>.txt`.

3. [ ] **`verify-release.sh` on the downloaded draft.** Agent (runs), Owner (confirms).
   - Evidence: `gh release download v<v> -R xzZero/Quince -D <empty dir under ~/Working_2/.quince-dev/tmp>`, then from a
     checkout of the release commit `packaging/verify-release.sh --dir <dir> --tag v<v> --excludelist <excludelist>`: every
     check PASS. The excludelist is pkg2appimage's at the commit `build-appimage.sh` names
     (`https://raw.githubusercontent.com/AppImage/pkg2appimage/<commit>/excludelist`, into the same tmp folder); verify-release
     checks it against `EXCLUDELIST_SHA256`. Record the output.
   - Parked items checked here, on the real AppImage (not the test hook `QUINCE_VERIFY_EXTRACTED`):
     - the real `--appimage-extract` path runs and the tree checks pass (V1);
     - `.upd_info` is absent or all zero (no updater: `verify-release.sh` "no updater");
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
     prerequisites line (L-803); the kernel-7.0 note (L-801, L-804); the macOS versions line (L-340, L-403); the FUSE
     fallback (`--appimage-extract-and-run`); and "no automatic updates". Re-diff its Known issues against `limitation.md` at release time. The draft body is replaced with it.

9. [ ] **Review and publish (owner step 7).** Owner.
   - Evidence: owner steps 1-6 done; notes approved; `docs/LEGAL.md` signed off if it changed since the last sign-off (state the date); notices confirmed if a pin changed (`packaging/copy-notices.sh` output reviewed); every crate `rust-crates.txt` lists as `UNKNOWN` (copy-notices warns) has its licence looked up and recorded, or the release waits; draft published (the last action).

## Release text

The draft's body is the approved notes file. Check the asset names in it against gate 2 before publishing.

## After publishing

- [ ] **Published.** Owner. Evidence: the release URL. `gh release download` of the public release matches `SHA256SUMS-<v>.txt`.
- [ ] **Records.** Agent. Evidence: `STATUS.md`, `HUMAN-QUEUE.md` and `CHANGELOG.md` name the release; this list is
  copied to `docs/release/` under the next version if another alpha follows.
