# Legal notice

**Status: approved by the owner on 2026-12-09; re-approved on 2026-12-10 for 0.1.0-alpha.2 (after the L-802 and Orchard changes, 83d1173 and 4b1ced0)**

This document states facts about the WSMac project. It is not legal advice. If you need advice about your situation, ask a lawyer.

## Affiliation

- WSMac is an independent project. It is not affiliated with, authorized by, sponsored by or endorsed by Apple Inc.
- WSMac is a fork of WSM (<https://github.com/mxhm11cr/WSM>). It is not affiliated with or endorsed by the WSM project or its author.
- WSMac is not affiliated with or endorsed by Microsoft Corporation.

## macOS

- WSMac does not include macOS and does not redistribute it.
- During setup, the user's PC downloads macOS directly from Apple.
- macOS is licensed by Apple under the macOS Software License Agreement. The user is responsible for reading it and complying with it. As of this draft, Apple's license permits macOS on Apple-branded hardware only; running it in WSMac on other hardware may breach that license. Each user decides for themselves.
- The WSMac code license (Apache-2.0) grants no rights to macOS or to any other Apple software or proprietary application.

## Software license

- Original WSM and WSMac code and documentation: Apache-2.0 (see `LICENSE` and `NOTICE`).
- Bundled and linked third-party components (QEMU, reims-vgpu, metal2vulkan, EDK2, Microsoft WebView2 and others) keep their own licenses. See `THIRD_PARTY_NOTICES.md` and `LICENSES/third-party/`.
- Some components are GPL, LGPL or MPL. From the release after 0.1.0-alpha.1, each release ships a source bundle, `WSMac-<version>-gpl-sources.zip`, with the pinned sources and patches of QEMU and its integration, the firmware sources (SeaBIOS, iPXE, qboot, EDK2 with OpenSSL) and the MSYS2 source packages of the GPL/LGPL/MPL libraries beside QEMU. `packaging/source-map.txt` maps every shipped QEMU file to its source.
- WSMac is provided "as is", without warranty, as set out in Apache-2.0 sections 7 and 8.

## Interface artwork

- The Manager's "Orchard" style is inspired by the Mac but is original to WSMac: its page icons are drawn for WSMac, it uses Windows' own fonts (Segoe UI Variable), and it contains no Apple fonts, icons, images or other assets.

## Trademarks

Apple, macOS, Mac, Xcode, iOS, Safari and other Apple names are trademarks of Apple Inc. Windows, WebView2 and other Microsoft names are trademarks of Microsoft Corporation. QEMU, OpenCore, and other product names belong to their owners. They are used only to describe compatibility. Use of a name does not imply affiliation or endorsement. WSMac does not license any trademark.
