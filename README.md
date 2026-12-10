# Quince

**Status: pre-alpha, not released.** There is no installer, no download and no supported build yet. Expect breakage.

Quince runs macOS in a KVM virtual machine on a Linux desktop, and shows macOS apps in their own Linux windows. It is a fork of [WSMac](https://github.com/xzZero/WSMac), itself a fork of [WSM](https://github.com/mxhm11cr/WSM) (Windows Subsystem for macOS), ported from Windows to a Linux host. It uses QEMU with the reims-vgpu GPU stack.

## Credit

Quince is built on WSMac and on WSM by its author, mxhm11cr, and WSM contributors. WSM is licensed under Apache-2.0. Upstream is <https://github.com/mxhm11cr/WSM>. Quince is not affiliated with or endorsed by the WSM project, the WSMac project, or their authors. See [NOTICE](NOTICE) and [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

## Goals

- macOS app windows as separate windows on the Linux desktop (planned).
- A `quince` command line that works like `wsl.exe`, including Xcode command-line builds (planned).
- Runs on a normal user account; root only for one-time setup.

Non-goals: shipping a macOS image (macOS is always downloaded from Apple during setup), macOS newer than Tahoe, GPU compute, mirrored networking, an updater.

The code in this repository is still mostly the Windows code base. The Linux port is in progress, see `docs/superpowers/specs/2026-12-10-quince-design.md`.

## Legal

macOS is not included and is never redistributed by Quince. You are responsible for complying with Apple's license. See [docs/LEGAL.md](docs/LEGAL.md) (draft, pending owner review).

## Contributing, support and security

See [CONTRIBUTING.md](CONTRIBUTING.md), [SUPPORT.md](SUPPORT.md), [SECURITY.md](SECURITY.md) and [CODE_OF_CONDUCT.md](CODE_OF_CONDUCT.md). These files are inherited from WSM and may still refer to upstream; they are being reviewed.

## License

Original WSM, WSMac and Quince code and documentation: [Apache-2.0](LICENSE), unless a file states otherwise. Third-party components keep their own licenses: see [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md). macOS, Apple, Linux and other names are trademarks of their owners; see [docs/LEGAL.md](docs/LEGAL.md).
