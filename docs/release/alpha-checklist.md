# WSMac alpha: go/no-go checklist

The owner ticks each item before publishing the draft release that `release.yml` creates. An item
is ticked only with its evidence linked or recorded here. "Owner" means the repository owner;
"agent" means a coding agent, whose result the owner checks.

State on 2026-12-09, when this list was written: no item is ticked. Notes give what was found in
the repository then. Ticked later the same day, after the P3 V2 merge: Sequoia 15 T2 and Sonoma 14 T2.

**Release commit:** `<fill in>` · **Version:** `0.1.0-alpha.<n>` · **Decision:** go / no-go · **Date:**

**Local build of 0.1.0-alpha.1 (2026-12-09, agent; L-811).** The Actions quota is used up, so the
owner chose a local build; `release.yml` stays unchanged and **the runner rebuild is pending**.

- Source: `release/0.1.0-alpha.1` at `c1ec5fc` (main `e74bdc1` plus #6, #7, #8, #13 and #14; not
  #9, #15 or reims-ctl-from-source). Conflicts in this file and `STATUS.md` kept both sides.
- Tests: Release build outside the worktree (`H:\WSMac-release\build`), full ctest 76/76 passed;
  `packaging/tests/packaging-tests.ps1`, `qemu-gate-tests.ps1`, `verify-release-tests.ps1` and
  `tests/fork_hygiene_check.ps1` passed.
- Packaging, as `release.yml`: version check (`0.1.0-alpha.1` vs CMake `0.1.0`), QEMU from qemu-build
  run 48134125829's artifact, both QEMU gate runs passed (stripped `qemu-system-x86_64.exe`
  `45e34d4ad50deb03a4da05768b1e64789b29627bb91d80f3ff1cc1e073bddb8c`), Inno Setup 6.7.1 (SHA-256
  `4d11e805...` checked), `make-source-bundle.ps1`, `build-release.ps1 -Iscc`, `SHA256SUMS`.
  reims-ctl, reims-util and `prebuilt` came read-only from the owner's WSM 0.2.6 install, not from
  a silent install of `WSM-Setup-0.2.6.exe` (that would rewrite the owner's WSM entry; L-811).
- Assets in `H:\WSMac-release\0.1.0-alpha.1\`:
  - `WSMac-0.1.0-alpha.1-win64.zip` `4220a5f33a2cc4bb41d51fda02d3019dddf415e4304b31e2148d3b43b80fc474`
  - `WSMac-Setup-0.1.0-alpha.1.exe` `c6121903c006bd51d6f8533d57fb0b900c2de6597261fb96848cd21c7988aa36`
  - `WSMac-0.1.0-alpha.1-gpl-sources.zip` `ac39d2e8ca82d956fb85cb4b3e718ee1e4091ca15d16d5cfcf28f5b939d50deb`
  - `SHA256SUMS-0.1.0-alpha.1.txt`
- reims-ctl source: the read-only copies from the owner's WSM 0.2.6 install were approved by the
  owner for this local build only ("Accept the copy", 2026-12-09).
- `verify-release.ps1` on that folder, first run: PASS checksums, package (QEMU gate), GPL source
  bundle, version, notices; SKIP installer (no innoextract); FAIL secrets on published upstream private key
  blocks in `reims-ctl.exe` and `libgnutls-30.dll`. Owner decision "Allow exact 11 keys": the
  check now accepts exactly those blocks, pinned by SHA-256 (L-811); `verify-release-tests.ps1`
  27/27. Second run: every check PASS, installer SKIP, "All release checks passed".
- Draft release (DRAFT, prerelease, target `release/0.1.0-alpha.1`, no tag pushed):
  https://github.com/xzZero/WSMac/releases/tag/untagged-54e1a7834af523c01011 with the four assets.
  `gh release download v0.1.0-alpha.1` into an empty folder and `verify-release.ps1` on it: every
  check PASS, installer SKIP, "All release checks passed". Installer test not run (owner/agent follow-up).

**Asset check script.** The agent items marked "verify-release.ps1" below are checked on the
downloaded draft by [packaging/verify-release.ps1](../../packaging/verify-release.ps1), run from a
checkout of the release commit. `gh release download` takes the tag of a draft too (it needs a
login that can see drafts):

```powershell
gh release download v<version> -R xzZero/WSMac -D <empty folder>
powershell -NoProfile -ExecutionPolicy Bypass -File packaging\verify-release.ps1 -Dir <folder> -Tag v<version>
```

It prints PASS or FAIL with reasons for each check and exits 1 on any FAIL. Record its output as
the evidence. It does not unpack the installer unless `innoextract` is on PATH (it prints SKIP);
the installer packs the same stage as the zip.

It also checks that the tag matches the `CMakeLists.txt` version and the packaged `wsmac.exe`'s
ProductVersion (read from its version resource; the downloaded file is never run), and that the
package holds `LICENSE`, `NOTICE`, `THIRD_PARTY_NOTICES.md`, `LICENSES\` and
`licenses\GPL-SOURCES.txt`. `docs/LEGAL.md` is not shipped; its sign-off is the owner item below.

## Scope

- [ ] **The alpha scope is merged into the release branch.** Owner (merges), agent (conflicts).
  - Evidence: the release commit contains `phase/P3-instances`, `feature/settings-fda`,
    `feature/dynamic-resources` and `feature/ui-plan`.
  - Note: on 2026-12-09, `phase/P8a-release-basics` (`4342cf3`) does not contain the P3 Sequoia
    fixes after `deb8216` or any of the three feature branches.

## Build and pipeline

- [ ] **CI green on the release commit.** Agent (checks), owner (confirms).
  - Evidence: the CI run URL for the release commit.
- [ ] **`release.yml` run green.** Owner (only the owner pushes the `v*` tag or starts
  `workflow_dispatch`).
  - Evidence: the run URL, and the draft release with its four assets: `WSMac-<v>-win64.zip`,
    `WSMac-Setup-<v>.exe`, `WSMac-<v>-gpl-sources.zip` and `SHA256SUMS-<v>.txt`.
  - Note: the workflow has never run (L-807 in
    [limitation.md](../roadmap/limitation.md)). Inno Setup 6.7.1 is downloaded from the jrsoftware/issrc
    release and checked against its pinned SHA-256 before it runs.
- [ ] **The QEMU gate passed with the pinned SHA.** Agent (reads the log, runs verify-release.ps1),
  owner (confirms).
  - Evidence: verify-release.ps1's `package` check on the downloaded zip, and the "Package (QEMU
    ship gate)" step log of the `release.yml` run accepts the stripped
    `qemu-system-x86_64.exe` with SHA-256
    `45e34d4ad50deb03a4da05768b1e64789b29627bb91d80f3ff1cc1e073bddb8c`
    ([qemu-manifest.json](../../packaging/qemu-manifest.json), L-808).
  - Note: the pin is reproduced by qemu-build runs 48007081502, 48134109323 and 48134125829. The
    runner must still reproduce it in the release run; if MSYS2 has pruned a locked package, the
    build fails and the lock must be refreshed and re-pinned (L-808).
- [ ] **Checksums.** Agent (verify-release.ps1, `checksums` check).
  - Evidence: each asset's `Get-FileHash -Algorithm SHA256`, downloaded from the draft, equals its
    line in `SHA256SUMS-<v>.txt`, and the draft has no asset the file does not list.

## Guest tests (T2)

- [ ] **GTX 1050 Ti guest test on the shipped QEMU.** Agent (runs), owner (frees the VM).
  - Evidence: macOS boots with the VM on the GTX 1050 Ti, `system_profiler` reports Metal 3 on
    "GeForce GTX 1050 Ti", and an app draws and takes input. Run on the QEMU from the release
    package, with no manual `--gpu 2` step.
  - Note: [P3-nvidia-build.md](../roadmap/reports/P3-nvidia-build.md) records the T2 pass on the
    local build `0b356965…`. `qemu-manifest.json` says the pinned `45e34d4a…` passed too, but no
    report records that run (L-309). Record it or rerun it.
- [ ] **Tahoe 26 T2.** Agent (runs), owner (frees the VM and about 60 GB).
  - Note: [P0.md](../roadmap/reports/P0.md) records a Tahoe 26.7.3 install with WSMac, apps and
    coexistence with WSM (B6, 2026-12-06 to 2026-12-08). The release-installer run and the P3 checks below are open.
  - Evidence: a fresh install from the release installer to "macOS is ready", an app launch, and
    `wsmac uname -a`. Include the open P3 checks: R1 setup stick and stall watchdog (L-306,
    L-304), GPU fallback (L-307), `wsmac --install` (L-308), instances (L-303, L-305).
- [x] **Sequoia 15 T2.** Agent (runs), owner (frees the VM).
  - Evidence: `H:\Coding\p3v2\` (logs and screenshots), the P3 STATUS row V2 and L-310 to L-313.
    Sequoia 15.8.3 (24H241) installed end to end with `wsmac --install` on 2026-12-09 after fixes
    2799b21, 6b19979, 657f01d and c6d4c91: `wsmac -l -v`, `wsmac sw_vers`, ssh, Metal 3 on the
    GTX 1050 Ti, Calculator and Terminal. Supported, no `--allow-unsupported`.
  - Open: window title-bar clicks from Windows (L-313).
- [x] **Sonoma 14 T2.** Agent (runs), owner (frees the VM).
  - Evidence: `H:\Coding\p3v2\` and the P3 STATUS row V2. Sonoma 14.8.9 (23J631) installed on the
    first attempt on 2026-12-09, same checks as Sequoia. Supported, no `--allow-unsupported`.
  - Open: as for Sequoia (L-313).
- [ ] **Settings, file access and resources T2.** Agent (runs), owner (frees the VM).
  - Evidence: L-314 (the file-access pane and probe on each supported version), L-316, and the
    dynamic-resources V1 to V3 runs (storage move, disk grow, memory and CPU restart; plan
    [2026-12-08-dynamic-resources.md](../superpowers/plans/2026-12-08-dynamic-resources.md)).
  - Agent run 2026-12-09 on Sonoma (`sonoma-t`), evidence `H:\Coding\alpha-t2\` and the STATUS
    row AL T2: `.wsmacconfig` keys from the Settings pages (L-316), proxy (L-315), memory and CPU
    restart, disk grow, export/import (L-305) passed after fixes 13228b9 to b500983. Partly
    open: Sequoia and Tahoe file access (L-314; Sonoma probe `on` on 2026-12-09 via Privacy &
    Security > Full Disk Access),
    a storage move to another drive with "Delete old copy" (L-321).
- [x] **The UI T2/T3 visual review.** Agent (T2 screenshots), owner (T3 review).
  - Evidence: screenshots of each Settings page in light and dark themes at 100, 125 and 150 %,
    and the owner's written approval of the option A Fluent look.
  - T2 screenshots taken 2026-12-09: `H:\Coding\alpha-t2\t1-ui\` (11 pages x 2 themes x 3 scales;
    the scales are WebView2 device-scale emulation, not Windows' display setting). Findings for
    the review: L-322. Owner T3 review 2026-12-09: approved ("Look good to me"), dark and light at
    125 and 150 %.

## Security and legal

- [ ] **The security reviews are done and their findings resolved.** Agent (reviews), owner
  (accepts the remaining risks).
  - Evidence: P1 ([P1.md](../roadmap/reports/P1.md): RV, RV2) and P2
    ([P2.md](../roadmap/reports/P2.md): H1-H4, M1-M4, L1-L10) are done. Each finding is fixed or
    recorded as an accepted limit (L-109, L-211, L-214, L-215).
  - Note: no security review is recorded for P3 (instances, export and import), the settings
    work (`.wsmacconfig` writes, proxy, file access), dynamic resources (storage move, disk grow)
    or P8a (installer PATH step, release workflow). Run one on the merged release commit.
- [ ] **No secrets in the artifacts.** Agent (verify-release.ps1, `secrets` check).
  - Evidence: unpack the zip, the installer and the source bundle, and search them for tokens,
    keys and passwords (`api-token`, `id_ed25519`, `password`, `BEGIN`, `ghp_`, `github_pat_`).
    Confirm that no data root, `runtime\config` or `.wsmacconfig` from a build machine is inside.
  - The script matches `api-token`, `id_ed25519`, `password`, `.wsmacconfig`, `WSM-diagnostics-*.txt`,
    `*.ppk` and data-root folders by file name, because the UI and guest scripts use those words. It
    matches file contents, read as Latin-1 and as UTF-16LE, for a `BEGIN ... PRIVATE KEY` block with
    its body (also `ENCRYPTED PRIVATE KEY` and `Proc-Type: 4,ENCRYPTED` keys), a PuTTY
    `PuTTY-User-Key-File-` key, and `ghp_`-style and `github_pat_` tokens. It does not look inside
    the gzip source archives (pinned by SHA-256 when the bundle is made), nor inside the installer
    without `innoextract` (it prints SKIP; the installer packs the same stage as the zip).
- [x] **`docs/LEGAL.md` owner sign-off.** Owner.
  - Evidence: the "Status: draft, pending owner review" line is replaced with the sign-off and its
    date ([LEGAL.md](../LEGAL.md); HUMAN-QUEUE item). Signed off by the owner on 2026-12-09.
- [ ] **The GPL source bundle is present.** Agent (verify-release.ps1, `GPL source bundle` check).
  - The script checks that `patches\` holds exactly the `qemu-manifest.json` patches, the reims-ctl
    patch and `QEMU-SOURCES.txt` (so no deferred `qemu-whpx-win10-reset-state.patch`), that
    `SOURCES.txt` and `archives\` cover the nine pinned revisions (QEMU, reims-vgpu, metal2vulkan,
    reims-util, and the firmware sources seabios, ipxe, qboot, edk2, openssl), that `msys2-sources\`
    holds exactly the `packaging/msys2-sources.lock` packages with their SHA-256, and that
    `source-map.txt` equals `packaging/source-map.txt` (L-802).
  - Evidence: `WSMac-<v>-gpl-sources.zip` is in the draft, and its `SOURCES.txt` names QEMU
    `4571bc5`, reims-vgpu `3731afd`, metal2vulkan `0b0ac58e`, reims-util `7867384c` and every
    patch in `packaging/patches`, including `metal2vulkan-pascal.patch`.
- [x] **The L-802 decision on firmware and DLL sources.** Owner.
  - Evidence: the HUMAN-QUEUE item for L-802 is decided. Either the bundle adds the QEMU
    `roms/seabios`, `roms/edk2` and `roms/ipxe` sources and the MSYS2 CLANG64 source packages of
    the shipped DLLs (their versions are in `scripts/msys2-clang64.lock`), or a written offer
    ships with the release.
  - Note: open on 2026-12-09. Decided 2026-12-10: add the submodule archives and the MSYS2 source
    packages. Done on `fix/l802-full-sources` (no written offer needed); applies from the next
    release, the published 0.1.0-alpha.1 bundle does not have them.
- [ ] **The installer install and uninstall test (L-06, L-809).** Agent (runs), owner (checks the
  look).
  - Evidence: on a clean Windows account, the installer installs to
    `%LOCALAPPDATA%\Programs\WSMac`, adds `bin` to the user PATH, and `wsmac --version` works in a
    new console. An update install over it closes running WSMac programs. Uninstall removes the
    PATH entry, and the uninstall log shows what happened to the macOS data. Not run on
    2026-12-09: no installer has been compiled.
- [ ] **The repository visibility decision.** Owner.
  - Evidence: `xzZero/WSMac` is public, or the release notes name where testers report bugs.
    Remove the owner note under "How to report a bug" in [alpha-notes.md](alpha-notes.md), and
    decide on the WSM Discord link in the issue template (L-17).

## Release text

- [ ] **The release notes match the release.** Agent (updates), owner (approves).
  - Evidence: [alpha-notes.md](alpha-notes.md) has the final version and file names, the T2
    results above, and the known issues still open. The draft's body is replaced with it.

## Temporary settings

- [ ] **Remove the temporary Claude Code permission rule.** Owner.
  - Remove the temporary Claude Code permission rule `Edit(//H:/Coding/WSMac-rel/packaging/verify-release.ps1)`
    (and the `//h/` variant) from `.claude/settings.local.json` after the alpha draft is created.
    Added 2026-12-09 at the owner's request.
