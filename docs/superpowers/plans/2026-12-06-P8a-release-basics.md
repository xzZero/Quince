# P8a Release basics (P8.2, P8.3): Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Every release ships a GPL source bundle that names the exact QEMU source and patches, packaging fails without it, and a GitHub Actions workflow builds, packages, checksums and drafts a release that the owner publishes by hand.

**Architecture:** `packaging/make-source-bundle.ps1` downloads pinned source archives (SHA-256 checked) and adds the patch set and a manifest. `packaging/build-release.ps1` refuses to package without that bundle, refuses to delete a stage that holds links (L-13), and can run ISCC with the CMake version (L-16). `.github/workflows/release.yml` runs on an owner-pushed `v*` tag or `workflow_dispatch` and creates a draft release only. The QEMU, reims-ctl and reims-util binaries come from the published WSM 0.2.6 installer (SHA-256 pinned), because Rust and MSYS2 are not approved toolchains.

**Tech Stack:** Windows PowerShell 5.1, CMake/CTest, Inno Setup 6, GitHub Actions `windows-2022`.

**Spec:** [docs/superpowers/specs/2026-12-06-wsmac-roadmap-design.md](../specs/2026-12-06-wsmac-roadmap-design.md), "P8. Public release engineering" and the P8a ownership line.

## Global Constraints

- Branch `phase/P8a-release-basics`, worktree `H:\Coding\WSMac-P8a`. Push only this branch. Never push tags, create releases or run the release workflow.
- P8a owns `packaging/`, `README.md`, `NOTICE`, `THIRD_PARTY_NOTICES.md`, `LICENSES/`, `.github/workflows/release.yml`. Outside these, only roadmap files and one `add_test` line in `tests/CMakeLists.txt`.
- Never touch `H:\Coding\WSMac\dist`, `H:\WSMac-runtime`, `H:\software\WSM` (read-only copy of QEMU allowed). Local packaging output stays in this worktree's `dist\`.
- No large tarballs in git. Downloads go to the git-ignored `cache\gpl-sources\`.
- Never guess a revision: unproven ones are marked "unverified" and logged from L-801.

## Pinned sources (evidence)

| Source | Revision | Evidence |
| --- | --- | --- |
| steelbrain/qemu-reims-vgpu (QEMU 11.1.90) | `4571bc5fecb039e8cfd6837e077810fbe074e11b` | reims-vgpu `3731afd` submodule `vendor/qemu`; `VERSION` = 11.1.90; WSM 0.2.6 binary prints 11.1.90 |
| steelbrain/reims-vgpu | `3731afd9b13416a24f74ec27a90b3913aef2dcc0` | string `3731afd...-dirty` in WSM 0.2.6 `qemu-system-x86_64.exe` |
| steelbrain/metal2vulkan | `0b0ac58eb0f69ed3b37007fbdf3b135a46f90699` | Cargo git rev embedded in the same binary |
| steelbrain/reims-util | `7867384c0ab703b4c6aae36cbbb1a35fcffc8321` | `REV` in reims-ctl `3731afd` and in WSM 0.2.6 `reims-ctl.exe`; the shipped `reims-util.exe` itself carries no revision |
| QEMU patches | `packaging/patches/*` | identical (modulo line endings) to WSM 0.2.6 `licenses/qemu-patches`; three compat patches identical to Nwflower/Reims-Go `runtime-3731afd-p3` |

## Tasks

### Task 1: Plan, status rows, merge P0

- [ ] Merge `origin/phase/P0-bootstrap`; keep both intents on conflicts.
- [ ] Add this plan and P8a rows to `docs/roadmap/STATUS.md`.

### Task 2: L-13 stage deletion refuses links (TDD)

**Files:** create `packaging/stage-utils.ps1`, `packaging/tests/packaging-tests.ps1`; modify `packaging/build-release.ps1`, `tests/CMakeLists.txt`, `docs/roadmap/limitation.md`.

- [ ] Test: a temp stage holding a junction to a temp target; `Remove-Stage` must throw and the target file must survive. A plain stage is removed.
- [ ] Run, see it fail (no `Remove-Stage`).
- [ ] Implement `Remove-Stage` (walks without following links, refuses any reparse point, then deletes). Use it in `build-release.ps1`.
- [ ] Register `wsmac_packaging_tests` in CTest; run; move L-13 to Resolved.

### Task 3: P8.2 GPL source bundle (TDD)

**Files:** create `packaging/make-source-bundle.ps1`; modify `packaging/build-release.ps1`, tests.

- [ ] Tests: `build-release.ps1` with a missing bundle, and with a zip without `SOURCES.txt`, fails before it stages anything. `make-source-bundle.ps1` with a corrupt cached archive fails with "SHA-256 mismatch".
- [ ] Run, see them fail.
- [ ] Implement the bundle script (pinned archives, patches, `SOURCES.txt`, `SHA256SUMS.txt`, zip) and the bundle check plus `licenses\GPL-SOURCES.txt` in the package.
- [ ] Produce a real bundle locally in this worktree's `dist\`; check its contents.

### Task 4: Notices and licence text

**Files:** `LICENSES/GPL-2.0-or-later.txt`, `THIRD_PARTY_NOTICES.md`, `docs/roadmap/limitation.md`.

- [ ] Add the FSF GPL-2.0 text; record URL and SHA-256.
- [ ] Replace unverified revisions with the proven ones above; mark the rest "unverified" and log L-801 onward.

### Task 5: P8.3 release workflow and L-16

**Files:** create `.github/workflows/release.yml`; modify `packaging/wsm-setup.iss`, `packaging/build-release.ps1`.

- [ ] `.iss`: no version default; ISCC fails without `/DMyAppVersion`. `build-release.ps1 -Iscc <path>` passes the CMake version.
- [ ] Workflow: tag `v*` (must equal the CMake version) or `workflow_dispatch`; build, CTest, fetch WSM 0.2.6 runtime (pinned), source bundle, package, installer, `SHA256SUMS.txt`, `gh release create --draft`.
- [ ] Check YAML syntax locally; move L-16 to Resolved. The workflow is not run.

## Done when

- `ctest -R wsmac_packaging_tests` passes; the full local CTest passes.
- A local bundle exists under this worktree's `dist\` and lists the pinned revisions.
- STATUS rows are done; limitations L-801 onward record what stays unverified.
