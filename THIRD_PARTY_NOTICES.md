# Third-party notices

The Apache-2.0 license at the repository root covers original WSM code and
documentation, not third-party works. Keep upstream notices and license terms
with copies or modifications of those works. Do not remove an upstream notice
or replace it with WSM's copyright. Community media and third-party artwork
are excluded from the default source-code license unless separately stated.

## Main components

| Component | Source / reference | License and notices |
| --- | --- | --- |
| reims-vgpu, including reims-ctl | [steelbrain/reims-vgpu](https://github.com/steelbrain/reims-vgpu) `3731afd9b13416a24f74ec27a90b3913aef2dcc0`, verified: the packaged `qemu-system-x86_64.exe` (WSM 0.2.6) embeds `3731afd9...-dirty` (patched tree). `reims-ctl.exe` embeds no revision; it is installed from `3731afd` per [QEMU-SOURCES.txt](packaging/patches/QEMU-SOURCES.txt) (unverified, L-804) | `GPL-2.0-or-later OR LGPL-3.0-or-later`; [upstream notice](LICENSES/third-party/reims-vgpu-NOTICE.txt). QEMU and dependencies have separate terms. |
| reims-util | [steelbrain/reims-util](https://github.com/steelbrain/reims-util) `7867384c0ab703b4c6aae36cbbb1a35fcffc8321`: the revision reims-ctl `3731afd` installs (`reims_util::REV`, also in the packaged `reims-ctl.exe`). The packaged `reims-util.exe` embeds no revision (unverified, L-803) | `GPL-2.0-or-later OR LGPL-3.0-or-later`; `src/opencore/smbios.rs` also BSD-3-Clause (OpenCorePkg macserial). GPL-2.0 text: [LICENSES/GPL-2.0-or-later.txt](LICENSES/GPL-2.0-or-later.txt). |
| metal2vulkan | [steelbrain/metal2vulkan](https://github.com/steelbrain/metal2vulkan) `0b0ac58eb0f69ed3b37007fbdf3b135a46f90699` with `metal2vulkan-vk-incomplete.patch` and `metal2vulkan-pascal.patch` ([QEMU-SOURCES.txt](packaging/patches/QEMU-SOURCES.txt)), linked into QEMU. Verified: WSM 0.2.6's `qemu-system-x86_64.exe` embeds this Cargo git revision. The earlier local reference `89fb4207` is not what ships | `GPL-2.0-or-later OR LGPL-3.0-or-later`; [upstream notice](LICENSES/third-party/metal2vulkan-NOTICE.txt). |
| QEMU / QEMU integration | [steelbrain/qemu-reims-vgpu](https://github.com/steelbrain/qemu-reims-vgpu) `4571bc5fecb039e8cfd6837e077810fbe074e11b` (QEMU 11.1.90), verified: it is reims-vgpu `3731afd`'s `vendor/qemu` submodule, the binary reports 11.1.90, and the packaged `bios-256k.bin`, `kvmvapic.bin`, `efi-virtio.rom` and `edk2-x86_64-code.fd` equal that commit's `pc-bios/` files. Patches: [QEMU-SOURCES.txt](packaging/patches/QEMU-SOURCES.txt); the three WHPX compatibility patches equal Nwflower/Reims-Go tag `runtime-3731afd-p3`; WSM-authored: vcpu0, VNC 60 Hz, display latency, USB keyboard 1 ms. That the binary was built with exactly this patch set is WSM's record (L-801). Source bundle: `packaging/make-source-bundle.ps1` | [QEMU LICENSE](LICENSES/third-party/QEMU-LICENSE.txt) and [COPYING](LICENSES/third-party/QEMU-COPYING.txt). Individual files, firmware and libraries may have additional terms. |
| maclator | [linuxkid473/maclator](https://github.com/linuxkid473/maclator); revision unverified (L-805). No WSMac source references it; WSM 0.2.6 installs its license text, and whether a packaged binary contains its code is unverified | MIT; copyright Vihaan Nathan. [License](LICENSES/third-party/maclator-LICENSE.txt). |
| rebar | [OverlordDev/rebar](https://github.com/OverlordDev/rebar); revision unverified (L-805). No WSMac source references it; WSM 0.2.6 installs its license text, and whether a packaged binary contains its code is unverified | MIT; copyright OverlordDev. [License](LICENSES/third-party/rebar-LICENSE.txt). |
| Microsoft WebView2 SDK / static loader | [Microsoft.Web.WebView2](https://www.nuget.org/packages/Microsoft.Web.WebView2), build dependency `1.0.4370.26`, pinned with SHA-256 in `scripts/fetch-webview2.ps1` and CI; verified | [Microsoft license](LICENSES/third-party/WebView2-LICENSE.txt) and [notice](LICENSES/third-party/WebView2-NOTICE.txt). |
| nlohmann/json | [nlohmann/json](https://github.com/nlohmann/json) 3.12.0, vendored as `vendor/nlohmann/json.hpp` (header-only, compiled into WSMac's programs) | MIT; Copyright (c) 2013-2025 Niels Lohmann. [License](vendor/nlohmann/LICENSE.MIT). |
| EDK2 firmware | [tianocore/edk2](https://github.com/tianocore/edk2). In the package: QEMU `4571bc5`'s `pc-bios/edk2-*` (`edk2-stable202608`, QEMU submodule `roms/edk2` `2970e5699ba6267f3384ffab20f96647578aebc8`), verified by file hash. Downloaded at setup by reims-util, not shipped: Arch Linux `edk2-ovmf-202608-1`, verified from the URL in the packaged `reims-util.exe` | Multiple upstream notices; packaged firmware notices are supplied as `licenses/edk2-licenses.txt`. |
| OpenCore | [acidanthera/OpenCorePkg](https://github.com/acidanthera/OpenCorePkg) release `1.0.8` and [acidanthera/OcBinaryData](https://github.com/acidanthera/OcBinaryData) `32500d5e3313f11cad00351ba1c6f9a4aa6cb0f7`, downloaded at setup by reims-util, not shipped; verified from the URLs in the packaged `reims-util.exe` | Retains its upstream license and notices. It is not relicensed as WSM code. |

Entries marked "unverified" could not be proven from the packaged binaries,
this repository or the upstream repositories; docs/roadmap/limitation.md (P8a)
records each gap. "Verified" means checked on 2026-12-06 against the WSM 0.2.6
binaries WSMac packages and the named upstream commits.
The revisions describe the WSM 0.2.6 runtime binaries that WSMac packages, not
earlier or later builds. A release that changes those binaries must update this
table, packaging/patches/QEMU-SOURCES.txt and the pins in
packaging/make-source-bundle.ps1.
Exception: the packaged QEMU is no longer WSM 0.2.6's. It is built from these
sources with `metal2vulkan-pascal.patch` added (P3 M3.6-F, required in every
release) and pinned in packaging/qemu-manifest.json.
Transitive Rust crates, QEMU DLLs and firmware retain their individual licenses;
this table is not an exhaustive software bill of materials.

## Redistributing a build

- Include WSM's `LICENSE`, `NOTICE`, this document and the applicable upstream
  notices and complete license texts. The packager must fail if its required
  notice bundle is missing, instead of silently omitting it.
- For GPL/LGPL components, satisfy their applicable corresponding-source and
  modification/relinking requirements. A link to an unrelated latest checkout
  is not a substitute for the sources and patches corresponding to a binary.
- Keep the QEMU source/patch references with the release. Check obligations for
  all additional dependencies and any newly bundled binaries before shipping.
- New contributions containing borrowed code must identify the original source,
  version/commit, license, copyright holder and modifications in the PR.

Full GPL-2.0, GPL-3.0 and LGPL-3.0 texts are in `LICENSES/third-party/`.
`LICENSES/GPL-2.0-or-later.txt` is the FSF text from
<https://www.gnu.org/licenses/old-licenses/gpl-2.0.txt>, fetched 2026-12-06,
SHA-256 `edaef632cbb643e4e7a221717a6c441a4c1a7c918e6e4d56debc3d8739b233f6`
(LF line endings).
macOS itself is downloaded separately by setup; WSM's code license grants no
rights to Apple's operating system or other proprietary applications.
