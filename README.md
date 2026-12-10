# WSMac

**Status: pre-alpha, not released.** There is no installer, no download and no supported build. Expect breakage.

WSMac is a public C++ fork of [WSM](https://github.com/mxhm11cr/WSM) (Windows Subsystem for macOS). It runs macOS in QEMU with WHPX acceleration and the reims-vgpu GPU stack, and shows macOS apps in their own Windows windows.

## Credit

WSMac is built on WSM by its author, mxhm11cr, and WSM contributors. WSM is licensed under Apache-2.0. Upstream is <https://github.com/mxhm11cr/WSM>. WSMac is not affiliated with or endorsed by the WSM project. See [NOTICE](NOTICE) and [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

## Goals

The aim is a WSL-style experience for macOS:

- Every WSM feature keeps working (regression baseline: WSM 0.2.5).
- WSMac installs and runs side by side with WSM.
- A WSL-style `wsmac.exe` command-line interface (in progress, see `wsmac --help`; the installer puts it on the user PATH).
- Public releases with a correct license bundle, a signed installer and an own update feed (planned).
- An iOS development path within what the hardware allows (planned).

Non-goals: shipping a macOS image (macOS is always downloaded from Apple during setup), macOS newer than Tahoe, GPU compute, mirrored networking.

Apart from the first `wsmac.exe` commands, none of the planned items above exist yet.

## Legal

macOS is not included and is never redistributed by WSMac. You are responsible for complying with Apple's license. See [docs/LEGAL.md](docs/LEGAL.md) (draft, pending owner review).

## System requirements (measured, not guaranteed)

The only host tested so far is: Intel Core i5-8400, 16 GB RAM, Windows 10 Home 22H2 (build 19045), Intel UHD 630 plus GeForce GTX 1050 Ti, with WSL2 and Docker active. Details: [P0 feasibility report](docs/roadmap/reports/P0-feasibility.md).

- **Windows:** Windows 10 22H2 worked with the QEMU bundled in WSM 0.2.6. WSM 0.2.5's QEMU failed there (`WHPX: Failed to create a virtual processor, hr=80070057`).
- **GPU:** reims-vgpu refused the GTX 1050 Ti (`InvalidDescriptor(DeviceDescription)`, TD-52). Setup only worked after switching the VM to the Intel UHD 630 (`reims-ctl set wsm-default --gpu 2`). Plan for an Intel or other GPU fallback on a similar machine. This is not automated yet.
- **Memory:** the macOS guest used 4 vCPU and 5 GiB RAM, and QEMU's working set was about 4.3 GB. With WSL2 and Docker running, only about 5.7 GB of commit memory was free, and one retry was refused with "not enough available committed memory (5120 MiB needed)".
- **Time and disk:** the macOS download was 18.4 GB (about 51 min). Setup took about 1 h 31 min after the GPU fix.
- Virtualization enabled in firmware and Windows Hypervisor Platform available.

## Building from source

Needs Visual Studio 2022 Build Tools (C++ workload, Windows SDK), CMake 3.25 or newer and PowerShell. From the repository root:

```powershell
scripts/fetch-webview2.ps1
cmake -S . -B build -G "Visual Studio 17 2022" -A x64
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
```

`scripts/fetch-webview2.ps1` downloads WebView2 SDK 1.0.4370.26 to `third_party/webview2` and checks its SHA-256. CI runs a subset of the headless tests; it cannot boot macOS, so a green build does not prove that setup or app workflows work. Release packaging needs prebuilt runtime binaries and is not documented here yet.

## Contributing, support and security

See [CONTRIBUTING.md](CONTRIBUTING.md), [SUPPORT.md](SUPPORT.md), [SECURITY.md](SECURITY.md) and [CODE_OF_CONDUCT.md](CODE_OF_CONDUCT.md). These files are inherited from WSM and may still refer to upstream; they are being reviewed.

## License

Original WSM and WSMac code and documentation: [Apache-2.0](LICENSE), unless a file states otherwise. Third-party components keep their own licenses: see [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md). macOS, Apple, Windows and other names are trademarks of their owners; see [docs/LEGAL.md](docs/LEGAL.md).
