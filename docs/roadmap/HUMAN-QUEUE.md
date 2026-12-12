# Human queue

Items that need the owner. Entry template:

- **What:**
- **Why:**
- **Options:**
- **Recommendation:**
- **Date:**

WSMac history: see upstream.

## Open

- A1: apt package list approved by owner 2026-12-10 (recorded): ninja-build, pkg-config, vulkan-tools, mesa-vulkan-drivers, libglib2.0-dev, libpixman-1-dev, libslirp-dev, libepoxy-dev, libudev-dev, meson, python3-venv (gh and nodejs 18 were installed by the owner).
- G6/G7: the owner, at the PC and signed in to their Apple Account in a browser, downloads the Xcode 26 .xip for macOS 26 from developer.apple.com/download/all into ~/Working_2/.quince-dev/t2/inbox/. The agent then installs it into the T2 VM through Quince's app installer (.xip), and runs `xcodebuild -version` (G6) and the Simulator boot (G7). The agents never sign in to an Apple Account.
- Graphify: sign in via /mcp so B6 can build the repo graph.
- GitHub: enable private vulnerability reporting in xzZero/Quince settings.
- beta.1 import: `tests/fixtures/window_pixels/` holds nine macOS title-bar PPM fixtures (crops of Apple UI) in a public repo, used by `wsmac_window_pixels_tests`. Options: keep them (with a note that they are test-only Apple UI crops), or replace them with synthetic fixtures. Recommendation: keep for now, decide before the first public release. Date: 2026-12-11.

- P1-1 (ruling 1): `curl` instead of `quince --install` for P1's done-when. The spec says `quince --install` sets up Tahoe from nothing, but WSMac ported no CLI verb until its P3 H2; P1 ports no `src/wsmac-cli` file. Options: accept `curl -X POST /api/setup/begin` run by the owner in V1 (P2 A2 ports the verb and runs the literal `quince --install`), or move the CLI verb into P1. Recommendation: accept the `curl` route. V1 marks its step `blocked (L-00x)` while this is open. Date: 2026-12-11.
- P1-2 (L-002): SDL3 XTEST dev package for the reims QEMU build (Q1/G1). Options: owner installs the X11 XTEST dev package (apt, owner-approved), or skip the QEMU build. Recommendation: install it. V1 marks its step `blocked (L-002)` while open. Date: 2026-12-11.
- V1-3 (Q1 Step 4): a real reims QEMU build through `scripts/build-qemu-reims.sh` (SDL3 XTEST dev package, L-002) if the owner wants Quince's own build instead of the P0 local QEMU. Recommendation: skip for now; the P0 QEMU passes `test-qemu-reims.sh`. Date: 2026-12-11.


P2 entries (S0, 2026-12-11; each is blocked until the owner acts):

- P2 (a) Install the unit ([T2-unit], Z1 Step 3b): copy `<p2-build>/quinced-dev.service` (`ExecStart=<build>/bin/quinced`, build dir `~/Working_2/.quince-dev/tmp/p2-build`) to `~/.config/systemd/user/quinced.service`, with a drop-in `quinced.service.d/quince-dev.conf` holding `Environment=QUINCE_ROOT=%h/Working_2/.quince-dev/t2/data/quince`, `Environment=XDG_CONFIG_HOME=%h/Working_2/.quince-dev/t2/config`, `Environment=XDG_DATA_HOME=%h/Working_2/.quince-dev/t2/data` and `Environment=QUINCE_REIMS_KERNEL_70=1` (the unit serves the default root only without it); then `systemctl --user daemon-reload`. Ledger line kind `build`, remove: `rm -rf ~/.config/systemd/user/quinced.service ~/.config/systemd/user/quinced.service.d && systemctl --user daemon-reload`. Open P2 requirement on P1 (I18): none; every I1 to I25 input is present (plan "Real name" column). Recommendation: the owner installs it once Z1 is near. Date: 2026-12-11.
- P2 (b) C0 file access: switch on "Allow full disk access for remote users" in the Quince guest (System Settings, General, Sharing, Remote Login (i)). Why: G4, SSH sessions cannot read the share without a TCC grant. Security effect: every SSH session as `wsm` gains Full Disk Access; SSH is loopback-only with key login. Options: (a) by hand; (b) `quince --enable-file-access` opens the pane and the owner clicks; (c) no grant, the share stays unreadable over SSH. Recommendation: (b). Agents never click consent or security switches. Date: 2026-12-11.
- P2 (d) E3 Node download: approve downloading `node-v24.11.1.pkg` from `https://nodejs.org/dist/v24.11.1/` (size to be stated from `curl -sI` when asked) and fill in its sha256 (from the release's signed `SHASUMS256.txt.asc`) in the E3 task. It is installed in the Quince test VM only. Date: 2026-12-11.
- P2 (e) F2 owner integrate: the owner runs `quince --integrate` in the T2 env; the 3-line `Include` block goes into the real `~/.ssh/config`, undone by `quince --integrate --remove`. Date: 2026-12-11.
- P2 (f) X2 developer tools: the owner runs `quince --devtools --accept-license` in lane a (Apple's Command Line Tools licence; the guest downloads the CLT from Apple and MacPorts 2.12.7 from GitHub; the job may run up to 3 hours). Date: 2026-12-11.
- P2 (g) Sequoia and Sonoma: no approval needed. Approved 2026-12-11; the recovery installers are in `~/Working_2/.quince-dev/data/installers/{sequoia,sonoma}/macOS-*-online-installer.dmg` (ledgered). Golden images come from P4; A2 Step 6b's install matrix uses these files.
- P2 (h) A2 Step 6b `quince --install`: approve the macOS download from Apple during the install of Tahoe (several GB, VM network on; the online installer DMG is already local). The owner runs `quince --install --version tahoe --accept-license` in root `~/Working_2/.quince-dev/vms/p2-install` with lane a stopped; it runs alone (HDD). Date: 2026-12-11.
- P2 (i) G3 iOS Simulator spike: approve `xcodebuild -downloadPlatform iOS` (the iOS 26.5 Simulator runtime, about 8 GB, from Apple's servers via Xcode, no Apple ID needed) in lane a. Why: S2.7 needs a runtime; `simctl list runtimes` is empty and the guest has Metal 3 and 100 GiB free. G3 stays blocked until then. Remove later: `quince xcrun simctl runtime delete <id>`. Recommendation: approve. Date: 2026-12-11.

P8 entries (S0, 2026-12-11; D1 and D3 are accepted and need no answer, the rest are open until the owner answers; nothing is downloaded before a yes):

- P8-D1 (decision 1, accepted (rulings round 5), no answer needed): the kernel-7.0 patches (`qemu-reims-kernel70.patch`, `reims-ctl-kernel70.patch`) ship in `packaging/patches/`; `AppRun` sets `QUINCE_REIMS_KERNEL_70=1` only below kernel 7.2 with no AMD GPU on the host. Why: the release must run on Ubuntu 24.04's 7.0 kernel (L-001). Effect: a host with an AMD GPU needs kernel 7.2 or later (L-804). Date: 2026-12-11.
- P8-D2 (decision 2): `cmake-sdl-wrapper.sh` ships as `scripts/cmake-sdl-wrapper.sh` (Apache-2.0, a build helper, not a patch), used by every build so none needs `libxtst-dev`. Recommendation: yes. Date: 2026-12-11.
- P8-D3 (decision 3, accepted (rulings round 5), no answer needed): AppImage with system prerequisites: WebKitGTK 6, libadwaita, Vulkan loader, OpenSSH and glibc are not bundled; `wl-clipboard` is not needed. `install` prints one `sudo apt install ...` line and never runs sudo (L-803). Why: a bundled GTK or WebKit stack would be huge and clash with the host; P3 W5 uses the Wayland clipboard inside `quinced`. Date: 2026-12-11.
- P8-D4 (decision 4): "clean Ubuntu 24.04" is proven twice: (a) a fresh Ubuntu 24.04 cloud-image VM (no desktop, nested KVM smoke test), (b) a fresh sandbox `HOME`/XDG state on this host for a full macOS install and a Mac app window on GNOME. No new Linux account. Why: one proof on a cloud-image VM (no desktop, no host GPU) and one on this host cover both install and the real Mac window; a new Linux account is excluded by the Working_2 rule. Recommendation: yes. Date: 2026-12-11.
- P8-D5 (decision 5): reproducible QEMU: two `qemu-build.yml` runs give a bit-identical stripped `qemu-system-x86_64`, `qemu-img`, `reims-ctl` and `reims-util`, pinned in `qemu-manifest.json`; `release.yml` refuses any other hash. A local two-build pin stays as a fallback. Why: a gate on identical hashes makes the shipped QEMU the one that was guest-tested (WSMac's rule on Linux). Recommendation: yes. Date: 2026-12-11.
- P8-D6 (decision 6): the owner dispatches `qemu-build.yml` (publishes nothing); agents never push tags, run `release.yml`, or publish or un-draft a release. Why: only the owner holds the release rights, and nothing may reach the public by an agent's hand. Date: 2026-12-11.
- P8-D7 (decision 7): the GPL source bundle carries the source of every bundled library (Ubuntu source packages) plus a `cargo vendor` archive for QEMU, reims-ctl and reims-util: more than WSMac shipped, avoids licence misclassification. Recommendation: yes. Date: 2026-12-11.
- P8-D8 (decision 8): no signing in alpha: `SHA256SUMS` only, no AppImage update information (L-802). Why: alpha, as WSMac through 0.2.0; signing and an updater come later. Recommendation: yes. Date: 2026-12-11.
- P8-B3 (owner dispatch, B3 Step 5): the owner dispatches `qemu-build.yml` twice on the pushed P8 commit (GitHub Actions; publishes nothing); the agent then downloads the artifacts read-only with `gh` and compares hashes. Blocks B3's pin and W1's refusal hash. Why: the pin in `qemu-manifest.json` is the hash of a guest-tested runner build, and the gate fails closed until two identical runner builds exist (decision 5). Date: 2026-12-11.
- P8-DL3 (apt, B2): the owner installs `libusb-1.0-0-dev` with apt (sudo, owner only). Why: QEMU needs `--enable-libusb` for USB passthrough (P3 D2, an owner requirement); B2 found it missing. Date: 2026-12-11.
- P8-W1 (hosting of the AppImage tools): `release.yml` fetches `appimagetool-x86_64.AppImage` and `runtime-x86_64` from upstream "continuous" URLs, which upstream replaces (L-805); the SHA-256 pins then fail the release. Options: (a) keep the continuous URLs and re-pin when they change; (b) attach the pinned files to a Quince release (for example a `tools-<date>` pre-release) and fetch from there; (c) pin a numbered upstream release if the projects publish one. Recommendation: (b). Date: 2026-12-12.

## Resolved

- P2 (c) G1 Xcode: resolved 2026-12-11. The owner installed Xcode 26.6 (17F113) in the lane a guest; licence accepted and `-runFirstLaunch` done by the owner.
- V1-4 (L-114): closed by P2-L114 (2026-12-11). Setup now runs Recovery's own `startosinstall` for an online installer; T2 lane c installed Sequoia from `macOS-Sequoia-online-installer.dmg` alone to "macOS is ready". The offline route stays.
- G4 (2026-12-11): NVIDIA 580.196.07 loaded after the reboot into 7.0.0-44; Quadro M2200 is reims GPU 1. G4 PASS (L-003 resolved).
- G3 (2026-12-11): ran on the HD 630 and FAILED (Setup Assistant restarts after Data & Privacy; first login freezes, L-110). The NVIDIA host passed G4; Quince's own install creates the account offline, so no Setup Assistant click-through is needed on the M2200.
- P1-3 (L-004): the owner joined `kvm` and logged in again; `/dev/udmabuf` opens (`reims-ctl doctor`: usable). 2026-12-11.
- P1-4 (P0 G3): not needed in T2: the provisioner made the account offline (`wsm-offline-setup.sh`) and no Setup Assistant screen blocked setup. 2026-12-11.
- P1-5 (A6 T2): `QuinceHello.dmg` in `t2/inbox/` (ledgered); 5(j) passed with it. 2026-12-11.
- V1-1 (G4, T2): rebooted into 7.0.0-44 with NVIDIA. 2026-12-11.
- V1-2 (V1 Step 4): licence accepted (owner approval on record); `POST /api/setup/begin` run with `license_accepted:true` in V1 part B, token through `curl -K -`. 2026-12-11.
- P8-DL1 (A1 download, approved 2026-12-11, downloaded by the controller to `~/Working_2/.quince-dev/cache/appimage/`): `appimagetool-x86_64.AppImage` sha256 `e8c1169c4af66c3184d7ee110713d4be04befe671fa358e2c1591ee840553b03`; `runtime-x86_64` (type2-runtime) sha256 `617aa77314d57c8b8e4fae9c3f0b35af7b30d5529cb69e98f64f92510ed98a46`; `excludelist` sha256 `50db0f894f34b169c47a5cbc0c17dbab61e9edebca5bc8269a1e6ac1bf4bdad9` at pkg2appimage commit `c6b215fdd8b3` (full sha in `excludelist.commit` there).
- P8-DL2 (Z1 download, approved 2026-12-11, downloaded by the controller to `~/Working_2/.quince-dev/cache/ubuntu/`): `ubuntu-24.04-server-cloudimg-amd64.img` from `releases/noble/release-20261017`, sha256 `04e8f2461a16a44e78a370284471f29616cdd9baf1893df25807b71f985b6c94`.
- P8-A1 (owner, before 2027-03-12): `release.yml` downloads the QEMU build of run 48933932501 (`packaging/qemu-manifest.json`, twin run 48933950441), and GitHub deletes that artifact 90 days after the run (expires 2027-03-12T05:01Z). Cut the release (tag `v0.1.0-alpha.1`) before then. After that date, dispatch `qemu-build.yml` twice, pin the matching pair as in `docs/release/alpha-checklist.md` step 2, and merge the pin first (L-807: the build is not bit-reproducible, so a pair can differ; pin a pair that matches).
