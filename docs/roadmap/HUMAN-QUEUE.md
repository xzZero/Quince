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

P3 entries (S0, 2026-12-11; each is blocked until the owner acts). (a) and (b) wait for the V1 GNOME tests; the owner was asked on 2026-12-12 with the exact commands.

- P3 (a) T2 launcher visibility: **What:** the owner writes `~/.config/environment.d/90-quince-t2.conf` holding `XDG_DATA_DIRS=${HOME}/Working_2/.quince-dev/t2/data:${XDG_DATA_DIRS:-/usr/local/share:/usr/share}` and `QUINCE_ROOT=${HOME}/Working_2/.quince-dev/t2/data/quince`, then logs out and in. **Why:** GNOME reads only its session environment, so T2 `.desktop` launchers are invisible otherwise; this is an exception to the Working_2 rule. **Options:** (a) as written; (b) skip, and V1 checks launchers by file only. **Recommendation:** (a), and remove it after V1 (Z1 asks): while it exists every `quince` the owner runs in the GNOME session targets the T2 root and skips the installed unit (review r6 P3-M3). Ledger kind `build`; remove: `rm ~/.config/environment.d/90-quince-t2.conf`, then log in again. Date: 2026-12-11.
- P3 (b) USB permissions: **What:** the owner installs reims-ctl's own rule `/etc/udev/rules.d/70-reims-ctl-usb.rules` (non-hub USB devices to the `kvm` group and the seat user, `TAG+="uaccess"`) with `sudo`, and runs `sudo usermod -aG kvm $USER`. **Why:** D2's USB passthrough needs access to the device nodes. **Options:** install both; or skip, and D2 verifies only with the fake. **Recommendation:** install both. Ledger lines carry the undo commands (`sudo rm /etc/udev/rules.d/70-reims-ctl-usb.rules`; `sudo gpasswd -d $USER kvm`). Date: 2026-12-11.
- P3 (d) T3 checks: **What:** GNOME's "allow Quince to inhibit shortcuts" prompt (W3), and the theme screenshots review (M2). **Why:** both need a human on the desktop. **Options:** answer when asked at W3 and M2. **Recommendation:** do them at those tasks. Date: 2026-12-11.
- P3 (e) Plan decisions 1-15 (clipboard through `wl_data_device`, the quit marker, `leftSuper`/`pc-style` key names, Orchard only, `/api/apps/import` deleted, and so on) are in "Decisions for the owner" of `docs/superpowers/plans/2026-12-10-P3-desktop.md`. **Why:** the owner sees them at the P3 PR. **Recommendation:** accept. No action needed now. Date: 2026-12-11.
- P3 (f) Undo the V1 session changes (Z1 Step 3b): **What:** after the V1 GNOME T2 run, the owner (1) removes `~/.config/environment.d/90-quince-t2.conf` (`rm ~/.config/environment.d/90-quince-t2.conf`) and logs in again; (2) runs the undo commands V1 recorded in the ledger for its owner steps (Pin to dash favourites, the SSH switch `quince --integrate --remove`, file associations), and for (b) if installed: `sudo rm /etc/udev/rules.d/70-reims-ctl-usb.rules` and `sudo gpasswd -d $USER kvm`. **Why:** while the drop-in exists every `quince` the owner runs in the GNOME session targets the T2 root (review r6 P3-M3). **Options:** undo now; or keep for later T2 runs (P4, P5). **Recommendation:** undo when V1 is done; the ledger lines get their removal dates then. Date: 2026-12-12.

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

P3 entries (S0, 2026-12-11; each is blocked until the owner acts):

- P3 (a) T2 launcher visibility: **What:** the owner writes `~/.config/environment.d/90-quince-t2.conf` holding `XDG_DATA_DIRS=${HOME}/Working_2/.quince-dev/t2/data:${XDG_DATA_DIRS:-/usr/local/share:/usr/share}` and `QUINCE_ROOT=${HOME}/Working_2/.quince-dev/t2/data/quince`, then logs out and in. **Why:** GNOME reads only its session environment, so T2 `.desktop` launchers are invisible otherwise; this is an exception to the Working_2 rule. **Options:** (a) as written; (b) skip, and V1 checks launchers by file only. **Recommendation:** (a), and remove it after V1 (Z1 asks): while it exists every `quince` the owner runs in the GNOME session targets the T2 root and skips the installed unit (review r6 P3-M3). Ledger kind `build`; remove: `rm ~/.config/environment.d/90-quince-t2.conf`, then log in again. Date: 2026-12-11.
- P3 (b) USB permissions: **What:** the owner installs reims-ctl's own rule `/etc/udev/rules.d/70-reims-ctl-usb.rules` (non-hub USB devices to the `kvm` group and the seat user, `TAG+="uaccess"`) with `sudo`, and runs `sudo usermod -aG kvm $USER` (also clears L-004). **Why:** D2's USB passthrough needs access to the device nodes. **Options:** install both; or skip, and D2 verifies only with the fake. **Recommendation:** install both. Ledger lines carry the undo commands (`sudo rm /etc/udev/rules.d/70-reims-ctl-usb.rules`; `sudo gpasswd -d $USER kvm`). Date: 2026-12-11.
- P3 (c) The test `.dmg`: resolved 2026-12-11. The owner chose to reuse `QuinceHello.dmg` in `t2/inbox/` (already ledgered, P1-5).
- P3 (d) T3 checks: **What:** GNOME's "allow Quince to inhibit shortcuts" prompt (W3), and the theme screenshots review (M2). **Why:** both need a human on the desktop. **Options:** answer when asked at W3 and M2. **Recommendation:** do them at those tasks. Date: 2026-12-11.
- P3 (e) Plan decisions 1-15 (clipboard through `wl_data_device`, the quit marker, `leftSuper`/`pc-style` key names, Orchard only, `/api/apps/import` deleted, and so on) are in "Decisions for the owner" of `docs/superpowers/plans/2026-12-10-P3-desktop.md`. **Why:** the owner sees them at the P3 PR. **Recommendation:** accept. No action needed now. Date: 2026-12-11.

P4 entries (S0, 2026-12-11; decisions are the plan's calls, accept unless you object):

- P4 (a) Sequoia 15 and Sonoma 14 downloads: no action. Approved 2026-12-11; both online installers are in `~/Working_2/.quince-dev/data/installers/{sequoia,sonoma}/` and ledgered. S0 checked their sha256 against the ledger. V1's installs need about 37 GB (Sequoia) and 33 GB (Sonoma) of disk; free space was 91 GB at S0 (`df -B1 ~/Working_2`), so run V1's installs one at a time and free space first. Date: 2026-12-11.
- P4 (b) Plan decisions 1-8 ("Decisions for the owner" in `docs/superpowers/plans/2026-12-10-P4-instances.md`): one running macOS per `quinced` (no concurrent instances in the product), no `quince -d <name>`, optional SHA-256 checksums inside `wsmac-instance.json` (exports stay WSMac format 1), lanes run their own `quinced`, version spike expects no reims-ctl patch, golden images keep test-only guest secrets under `.quince-dev/vms/golden/*.guest/`, the two approved downloads, and the ownership changes (`storage_move_t2`, `wsmac_resource_change_tests`, `instance_snapshot` stay P4). **Recommendation:** accept. No action needed now. Date: 2026-12-11.
