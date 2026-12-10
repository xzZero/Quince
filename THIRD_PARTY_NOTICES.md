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
[packaging/source-map.txt](packaging/source-map.txt) lists every file of the packaged
QEMU folder (the MSYS2 CLANG64 DLLs and the firmware) with its origin, licence and
place in the GPL source bundle.

## QEMU DLLs and firmware

The MSYS2 CLANG64 DLLs and the firmware next to `qemu-system-x86_64.exe` (L-802). Their licence
texts are in the package under `LICENSES/third-party/qemu-libs/<package>/` (from the MSYS2
package's `share/licenses/`, or from the upstream source for gmp, gnutls, libidn2, nettle and
p11-kit, whose packages carry none) and `LICENSES/third-party/firmware/<name>/`. Generic texts:
`GPL-2.0.txt`, `GPL-3.0.txt`, `LGPL-2.1.txt`, `LGPL-3.0.txt`, `MPL-2.0.txt`. Sources of the
GPL/LGPL/MPL parts are in the GPL source bundle; [packaging/source-map.txt](packaging/source-map.txt)
maps each file.

| MSYS2 package (version) | Files | License (MSYS2 metadata) | Texts |
| --- | --- | --- | --- |
| lerc 4.3.0-1 | `libLerc.dll` | Apache-2.0 | `qemu-libs/lerc/` |
| atk 2.62.2-1 | `libatk-1.0-0.dll` | LGPL-2.1-or-later | `qemu-libs/atk/` |
| brotli 1.2.1-1 | `libbrotlicommon.dll`, `libbrotlidec.dll`, `libbrotlienc.dll` | MIT | `qemu-libs/brotli/` |
| bzip2 1.0.8-4 | `libbz2-1.dll` | custom | `qemu-libs/bzip2/` |
| libc++-runtime 23.1.7-1 | `libc++.dll` | Apache-2.0 WITH LLVM-exception | `qemu-libs/libc++-runtime/` |
| cairo 1.18.6-2 | `libcairo-2.dll`, `libcairo-gobject-2.dll` | LGPL-2.1-or-later OR MPL-1.1 | `qemu-libs/cairo/` |
| openssl 4.1.1-2 | `libcrypto-4-x64.dll`, `libssl-4-x64.dll` | Apache-2.0 | `qemu-libs/openssl/` |
| curl 8.23.0-3 | `libcurl-4.dll` | MIT | `qemu-libs/curl/` |
| libdatrie 0.2.14-1 | `libdatrie-1.dll` | LGPL | `qemu-libs/libdatrie/` |
| libdeflate 1.27-1 | `libdeflate.dll` | MIT | `qemu-libs/libdeflate/` |
| libepoxy 1.5.10-7 | `libepoxy-0.dll` | MIT | `qemu-libs/libepoxy/` |
| expat 2.11.0-1 | `libexpat-1.dll` | MIT | `qemu-libs/expat/` |
| libffi 3.8.3-1 | `libffi-8.dll` | MIT | `qemu-libs/libffi/` |
| fontconfig 2.18.4-1 | `libfontconfig-1.dll` | custom | `qemu-libs/fontconfig/` |
| freetype 2.15.0-1 | `libfreetype-6.dll` | GPL-2.0-or-later OR FTL | `qemu-libs/freetype/` |
| fribidi 1.0.18-1 | `libfribidi-0.dll` | LGPL-2.1-or-later | `qemu-libs/fribidi/` |
| gtk3 3.24.52-1 | `libgdk-3-0.dll`, `libgtk-3-0.dll` | LGPL-2.1-or-later | `qemu-libs/gtk3/` |
| gdk-pixbuf2 2.44.8-1 | `libgdk_pixbuf-2.0-0.dll` | LGPL-2.1-or-later | `qemu-libs/gdk-pixbuf2/` |
| glib2 2.90.2-1 | `libgio-2.0-0.dll`, `libglib-2.0-0.dll`, `libgmodule-2.0-0.dll`, `libgobject-2.0-0.dll` | LGPL-2.1-or-later | `qemu-libs/glib2/` |
| gmp 6.3.0-2 | `libgmp-10.dll` | LGPL3 GPL | `qemu-libs/gmp/` |
| gnutls 3.8.14-1 | `libgnutls-30.dll` | GPL-3.0-or-later LGPL-2.1-or-later | `qemu-libs/gnutls/` |
| graphite2 1.3.15-1 | `libgraphite2.dll` | LGPL-2.1-or-later | `qemu-libs/graphite2/` |
| harfbuzz 15.2.0-1 | `libharfbuzz-0.dll` | MIT | `qemu-libs/harfbuzz/` |
| nettle 4.0-1 | `libhogweed-7.dll`, `libnettle-9.dll` | GPL-2.0-or-later LGPL-3.0-or-later | `qemu-libs/nettle/` |
| libiconv 1.19.1-1 | `libiconv-2.dll` | LGPL-2.1-or-later documentation:GPL-3.0-or-later | `qemu-libs/libiconv/` |
| libidn2 2.3.8-5 | `libidn2-0.dll` | GPL-2.0-or-later LGPL-3.0-or-later | `qemu-libs/libidn2/` |
| gettext-runtime 1.0-1 | `libintl-8.dll` | GPL-3.0-or-later AND LGPL-2.1-or-later | `qemu-libs/gettext-runtime/` |
| jbigkit 2.2-1 | `libjbig-0.dll` | GPL-2.0 | `qemu-libs/jbigkit/` |
| libjpeg-turbo 3.2.1-1 | `libjpeg-8.dll` | custom:BSD-like | `qemu-libs/libjpeg-turbo/` |
| xz 5.8.5-1 | `liblzma-5.dll` | 0BSD AND LGPL-2.1-or-later AND GPL-2.0-or-later | `qemu-libs/xz/` |
| lzo2 2.10-3 | `liblzo2-2.dll` | GPL-2.0-or-later | `qemu-libs/lzo2/` |
| ncurses 6.6-5 | `libncursesw6.dll` | MIT | `qemu-libs/ncurses/` |
| nghttp2 1.71.0-1 | `libnghttp2-14.dll` | MIT | `qemu-libs/nghttp2/` |
| nghttp3 1.19.0-1 | `libnghttp3-9.dll` | MIT | `qemu-libs/nghttp3/` |
| ngtcp2 1.26.0-3 | `libngtcp2-16.dll`, `libngtcp2_crypto_ossl-0.dll` | MIT | `qemu-libs/ngtcp2/` |
| p11-kit 0.26.6-1 | `libp11-kit-0.dll` | BSD-3-Clause | `qemu-libs/p11-kit/` |
| pango 1.59.0-1 | `libpango-1.0-0.dll`, `libpangocairo-1.0-0.dll`, `libpangoft2-1.0-0.dll`, `libpangowin32-1.0-0.dll` | LGPL-2.1 | `qemu-libs/pango/` |
| pcre2 10.49-2 | `libpcre2-8-0.dll` | BSD-3-Clause | `qemu-libs/pcre2/` |
| pixman 0.46.4-3 | `libpixman-1-0.dll` | MIT | `qemu-libs/pixman/` |
| libpng 1.6.59-2 | `libpng16-16.dll` | custom | `qemu-libs/libpng/` |
| libpsl 0.23.3-1 | `libpsl-5.dll` | MIT | `qemu-libs/libpsl/` |
| libwebp 1.6.0-1 | `libsharpyuv-0.dll`, `libwebp-7.dll` | BSD-3-Clause | `qemu-libs/libwebp/` |
| libslirp 4.9.8-1 | `libslirp-0.dll` | BSD-3-Clause | `qemu-libs/libslirp/` |
| libssh2 1.11.1-4 | `libssh2-1.dll` | BSD-3-Clause | `qemu-libs/libssh2/` |
| libtasn1 4.21.0-2 | `libtasn1-6.dll` | GPL-3.0-or-later AND LGPL-2.1-or-later | `qemu-libs/libtasn1/` |
| libthai 0.1.30-1 | `libthai-0.dll` | LGPL-2.1-or-later | `qemu-libs/libthai/` |
| libtiff 4.7.2-2 | `libtiff-6.dll` | MIT | `qemu-libs/libtiff/` |
| libunistring 1.5-1 | `libunistring-5.dll` | LGPL-3.0-or-later OR GPL-3.0-or-later | `qemu-libs/libunistring/` |
| libunwind 23.1.7-1 | `libunwind.dll` | Apache-2.0 WITH LLVM-exception | `qemu-libs/libunwind/` |
| libusb 1.0.30-1 | `libusb-1.0.dll` | LGPL-2.1 | `qemu-libs/libusb/` |
| libva 2.24.1-1 | `libva.dll`, `libva_win32.dll` | MIT | `qemu-libs/libva/` |
| libwinpthread 14.0.0.r777.g38da246f8-2 | `libwinpthread-1.dll` | MIT AND BSD-3-Clause | `qemu-libs/libwinpthread/` |
| zlib 1.4-2 | `libz-1.dll`, `zlib1.dll` | Zlib | `qemu-libs/zlib/` |
| zstd 1.6.0-1 | `libzstd.dll` | BSD-3-Clause OR GPL-2.0-or-later | `qemu-libs/zstd/` |
| mesa 26.3.1-1 | `vaon12_drv_video.dll` | MIT | `qemu-libs/mesa/` |

| Firmware | Files | License | Texts |
| --- | --- | --- | --- |
| SeaBIOS 1.17.0 (QEMU `roms/seabios` `b52ca86e`) | `bios.bin`, `bios-256k.bin`, `bios-microvm.bin`, `vgabios*.bin` | LGPL-3.0-or-later | `firmware/seabios/` |
| iPXE (QEMU `roms/ipxe` `4bd064de`) | `pxe-*.rom`, `efi-*.rom` | GPL-2.0-or-later, some files GPL-2.0-or-later WITH UBDL | `firmware/ipxe/` |
| qboot (QEMU `roms/qboot` `8ca302e8`) | `qboot.rom` | GPL-2.0 | `firmware/qboot/` |
| EDK2 with OpenSSL (QEMU `roms/edk2` `2970e569`) | `edk2-x86_64-code.fd`, `edk2-x86_64-secure-code.fd` | BSD-2-Clause-Patent, Apache-2.0 | `licenses/edk2-licenses.txt` |
| QEMU tree (`pc-bios/optionrom`, `pc-bios/dtb`, keymaps, icons, translations) | `kvmvapic.bin`, `linuxboot_dma.bin`, `multiboot_dma.bin`, `pvh.bin`, `dtb/*`, other `share/` files | GPL-2.0 | `QEMU-COPYING.txt`, `QEMU-LICENSE.txt` |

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
