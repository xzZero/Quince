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
- G4: NVIDIA Quadro M2200 is not visible (no nvidia/nouveau module loaded, `nvidia-smi` fails). Owner must install/load a driver before G4.
- G3: owner clicks through macOS Setup Assistant in the quince-gate VM.
- G6: owner installs Xcode in the guest by hand.
- Graphify: sign in via /mcp so B6 can build the repo graph.
- GitHub: enable private vulnerability reporting in xzZero/Quince settings.
- beta.1 import: `tests/fixtures/window_pixels/` holds nine macOS title-bar PPM fixtures (crops of Apple UI) in a public repo, used by `wsmac_window_pixels_tests`. Options: keep them (with a note that they are test-only Apple UI crops), or replace them with synthetic fixtures. Recommendation: keep for now, decide before the first public release. Date: 2026-12-11.

- P1-1 (ruling 1): `curl` instead of `quince --install` for P1's done-when. The spec says `quince --install` sets up Tahoe from nothing, but WSMac ported no CLI verb until its P3 H2; P1 ports no `src/wsmac-cli` file. Options: accept `curl -X POST /api/setup/begin` run by the owner in V1 (P2 A2 ports the verb and runs the literal `quince --install`), or move the CLI verb into P1. Recommendation: accept the `curl` route. V1 marks its step `blocked (L-00x)` while this is open. Date: 2026-12-11.
- P1-2 (L-002): SDL3 XTEST dev package for the reims QEMU build (Q1/G1). Options: owner installs the X11 XTEST dev package (apt, owner-approved), or skip the QEMU build. Recommendation: install it. V1 marks its step `blocked (L-002)` while open. Date: 2026-12-11.
- P1-3 (L-004): `/dev/udmabuf` is not openable by the user. Options: join the `kvm` group, or another fix (udev rule). Recommendation: join `kvm` and re-login. V1 marks its step `blocked (L-004)` while open. Date: 2026-12-11.
- P1-4 (P0 G3): the Setup Assistant click-through in the guest. Options: owner clicks through it (same as G3). Recommendation: do it once V1's setup reaches it. V1 marks its step `blocked (L-00x)` while open. Date: 2026-12-11.
- P1-5 (A6 T2): a small free `.dmg` for the install test. Owner picks it (filename, source URL, size), downloads it into `~/Working_2/.quince-dev/t2/inbox/` and adds a `download` line to `~/Working_2/.quince-dev/LEDGER.tsv`. Recommendation: any small signed free app. V1 marks its step `blocked (L-00x)` while open. Date: 2026-12-11.

## Resolved
