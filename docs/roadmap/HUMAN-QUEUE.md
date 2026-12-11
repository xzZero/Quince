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
- V1-4 (L-114, P1 T2): the online (recovery) installer route fails at "Copying the installer": the guest stage script needs an offline `InstallAssistant.pkg`. T2 passed on the offline route instead, which downloads 19.7 GB from Apple. Options: add a guest-side online install (Recovery's own installer, network on) in P2, or drop the online route and keep the offline download. Recommendation: fix in P2 (C2/K5 follow-up), keep the offline route as the fallback. Date: 2026-12-11.

## Resolved

- G4 (2026-12-11): NVIDIA 580.196.07 loaded after the reboot into 7.0.0-44; Quadro M2200 is reims GPU 1. G4 PASS (L-003 resolved).
- G3 (2026-12-11): ran on the HD 630 and FAILED (Setup Assistant restarts after Data & Privacy; first login freezes, L-110). The NVIDIA host passed G4; Quince's own install creates the account offline, so no Setup Assistant click-through is needed on the M2200.
- P1-3 (L-004): the owner joined `kvm` and logged in again; `/dev/udmabuf` opens (`reims-ctl doctor`: usable). 2026-12-11.
- P1-4 (P0 G3): not needed in T2: the provisioner made the account offline (`wsm-offline-setup.sh`) and no Setup Assistant screen blocked setup. 2026-12-11.
- P1-5 (A6 T2): `QuinceHello.dmg` in `t2/inbox/` (ledgered); 5(j) passed with it. 2026-12-11.
- V1-1 (G4, T2): rebooted into 7.0.0-44 with NVIDIA. 2026-12-11.
- V1-2 (V1 Step 4): licence accepted (owner approval on record); `POST /api/setup/begin` run with `license_accepted:true` in V1 part B, token through `curl -K -`. 2026-12-11.
