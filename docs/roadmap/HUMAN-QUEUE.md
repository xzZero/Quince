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

## Resolved
