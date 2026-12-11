# Legal notice

**Status: draft for owner sign-off, P8**

This document states facts about the Quince project. It is not legal advice. If you need advice about your situation, ask a lawyer.

## Affiliation

- Quince is an independent project. It is not affiliated with, authorized by, sponsored by or endorsed by Apple Inc.
- Quince is a fork of WSMac (private fork of WSM), itself a fork of WSM (<https://github.com/mxhm11cr/WSM>). It is not affiliated with or endorsed by the WSM project, the WSMac project, or their authors.
- Quince is not affiliated with or endorsed by the Linux kernel project, any Linux distribution, or the QEMU project.

## macOS

- Quince does not include macOS and does not redistribute it.
- During setup, the user's PC downloads macOS directly from Apple.
- macOS is licensed by Apple under the macOS Software License Agreement. The user is responsible for reading it and complying with it. As of this draft, Apple's license permits macOS on Apple-branded hardware only; running it in Quince on other hardware may breach that license. Each user decides for themselves.
- The Quince code license (Apache-2.0) grants no rights to macOS or to any other Apple software or proprietary application.

## Software license

- Original WSM, WSMac and Quince code and documentation: Apache-2.0 (see `LICENSE` and `NOTICE`).
- Bundled and linked third-party components (QEMU, reims-vgpu, metal2vulkan, EDK2 and others; WebKitGTK, libadwaita and GTK 4 are system prerequisites, not shipped) keep their own licenses. See `THIRD_PARTY_NOTICES.md` and `LICENSES/third-party/`.
- Some components are GPL or LGPL. Each release ships `Quince-<version>-gpl-sources.tar.xz` with the pinned sources and patches of QEMU and its integration, the firmware sources, the Rust crates and the Ubuntu source packages of the libraries in the AppImage, and the sources of the AppImage runtime (type2-runtime) and the libfuse it links statically, with the steps to rebuild the runtime and relink libfuse; `packaging/source-map.txt` maps every shipped file to its source. The AppImage also installs `GPL-SOURCES.txt` under `usr/share/quince/licenses/`, which names the asset and its URL.
- Quince is provided "as is", without warranty, as set out in Apache-2.0 sections 7 and 8.

## Interface artwork

- The Manager's "Orchard" style is inspired by the Mac but is original to Quince: its page icons are drawn for Quince, it uses system fonts available on Linux, and it contains no Apple fonts, icons, images or other assets.

## Trademarks

Apple, macOS, Mac, Xcode, iOS, Safari and other Apple names are trademarks of Apple Inc. Linux is a trademark of Linus Torvalds. QEMU, OpenCore, and other product names belong to their owners. They are used only to describe compatibility. Use of a name does not imply affiliation or endorsement. Quince does not license any trademark.
