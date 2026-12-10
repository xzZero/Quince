# P3 M3.6-F: QEMU rebuild with the Pascal fix

Date: 2026-12-07. Owner approval for MSYS2: 2026-12-07. Tracks L-01 and TD-52.

## Result

QEMU 11.1.90 with reims-vgpu was rebuilt from the pinned sources. The build used
the patch set in `packaging/patches/QEMU-SOURCES.txt` plus
`metal2vulkan-pascal.patch`. With the GTX 1050 Ti selected, `reims-graphics-pci`
now opens on it, and the Intel UHD 630 still opens. Nothing was shipped. The guest
test on the NVIDIA GPU is still to do, so M3.6-F stays `in_progress`.

## Tools installed

- **MSYS2**
  - Installer `msys2-x86_64-20261120.exe`, release `2026-11-20` of
    msys2/msys2-installer.
  - SHA-256 `8b715fa9e2a667f5c21b34a02d75185eead325370b9a7e5851cf56ae09160370`. It
    matches the release's `.sha256` file and the GitHub asset digest.
  - Installed unattended (`in --confirm-command --accept-messages --root H:/Tools/msys64`).
    The installer adds its own Start menu entries and an uninstall entry. The global
    PATH is not changed.
- **Packages**
  - `pacman -Syuu` was run twice, as reims-vgpu's installer does.
  - Then the Windows list from reims-vgpu `scripts/install-ctl.sh`:
    `git curl diffutils make`, plus `mingw-w64-clang-x86_64-{clang,lld,pkgconf,meson,ninja,cmake,python,glib2,pixman,libslirp,gtk3,libusb,zstd,libva,mesa}`.
  - Key versions: clang and lld 23.1.6-4, meson 1.12.1-3, ninja 1.13.2-1,
    cmake 4.5.1-1, python 3.14.10-4, glib2 2.90.2-1, gtk3 3.24.52-1,
    libslirp 4.9.8-1, libusb 1.0.30-1, libva 2.24.1-1, mesa 26.3.1-1.
  - The full list (226 packages) is in [P3-msys2-packages.txt](P3-msys2-packages.txt).
- **Rust**
  - `rustup target add --toolchain stable x86_64-pc-windows-gnullvm`, into the
    existing `H:\Tools\Rust`, with rustc 1.100.1. No other toolchain is installed.
  - The trees pin `nightly-2026-11-03`. Instead, the build runs on stable with
    `RUSTC_BOOTSTRAP=1`, so stable accepts their `-Zthreads` Cargo settings.

## Build

Command: `powershell -File scripts\build-qemu-reims.ps1`. It runs
`scripts/build-qemu-reims.sh` in CLANG64, with `-j2` for cargo and ninja.

- **Sources**
  - steelbrain/reims-vgpu `3731afd9b13416a24f74ec27a90b3913aef2dcc0`.
  - Its `vendor/qemu`, steelbrain/qemu-reims-vgpu `4571bc5fecb039e8cfd6837e077810fbe074e11b`.
  - steelbrain/metal2vulkan `0b0ac58eb0f69ed3b37007fbdf3b135a46f90699`, checked out as
    `metal2vulkan-wsm`: the path that `reims-vgpu-use-patched-metal2vulkan.patch` names.
- **Patches, in QEMU-SOURCES.txt order**
  - metal2vulkan: `metal2vulkan-vk-incomplete.patch`, then `metal2vulkan-pascal.patch`.
  - reims-vgpu: `reims-vgpu-use-patched-metal2vulkan.patch`.
  - QEMU: `qemu-whpx-win10-compat`, `qemu-whpx-win10-startup-ipis`,
    `qemu-whpx-nested-virt-nonfatal`, `qemu-whpx-keep-vcpu0`, `qemu-vnc-60hz-refresh`,
    `qemu-display-latency`, `qemu-usb-kbd-1ms`.
  - `reims-ctl-windows-arm64-tcg.patch` changes reims-ctl only and is not part of QEMU.
  - The committed patches keep their bytes (`-text`), and most have CRLF lines. The
    sources are LF, so `git apply` refused the CRLF copies. The script applies an LF
    copy of each patch instead.
- **Library**: `cargo xtask dist --platform vulkan`, the same step as upstream. It
  builds `libreims_vgpu.a` for `x86_64-pc-windows-gnullvm`.
- **QEMU configure**: reims-vgpu install-ctl.sh's Windows options:
  `--prefix=/reims-ctl-qemu --target-list=x86_64-softmmu --enable-whpx --disable-sdl --enable-gtk --enable-slirp --enable-libusb --disable-guest-agent --bindir=bin --enable-reims-vgpu --disable-docs --disable-tests --disable-werror`.
  Configure found `reims-vgpu` 0.1.0, WHPX, GTK, slirp 4.9.8 and libusb 1.0.30.
- **Staging**: `ninja install` with `DESTDIR`. Then `reims-vgpu-compile.exe` and the
  CLANG64 DLLs that the programs load are copied in, as install-ctl.sh does. The
  result is in `build\qemu-reims` (gitignored).
- **Size of the QEMU build**: 1,876 ninja steps. Build times were not measured.

### Output (`build\qemu-reims\SHA256SUMS`)

```
0b356965f75e90d0e0c7ecd0c2773a191099eedf3f7f81f424f4ade9ec7fbed5 *qemu-system-x86_64.exe
8b097fc8c38c09e9b4b1baa850c8606dee1cb9c34b6105901d3c34f59f04cab8 *qemu-img.exe
3d396952f59b86b23139a91cabfd9b6ce7787642d03b0a111869289a537bc619 *reims-vgpu-compile.exe
```

`qemu-system-x86_64.exe --version` reports 11.1.90. At startup, reims-vgpu logs
`reims-vgpu 3731afd9…-dirty on metal2vulkan 0b0ac58e…`, the same identity as the
shipped binary.

### Differences from the shipped QEMU

- **Same build:** the same sources, patch set and configure options, plus the
  Pascal patch.
- **Same DLLs:** the set of DLLs beside the binary is identical to WSM 0.2.6's.
- **Debug info:** this binary is 244 MB with 7 `.debug_*` sections. The shipped one
  is 63 MB with none, so the release packaging strips it. Stripping is a packaging
  step for when this is shipped.
- **Extra programs:** QEMU's install also produced `elf2dmp`, `qemu-edid`,
  `qemu-io`, `qemu-nbd`, `qemu-storage-daemon`, `qemu-system-x86_64w` and
  `reims-vgpu-compile`, which WSM does not ship. WSM's `qemu-system-x86_64.vnc60.exe`
  is its own packaging artifact.

## Tests

The test script is `scripts/test-qemu-reims.sh`. Each run used the new binary only.
Each run lasted 8 s with
`-accel whpx -nodefaults -display none -m 512 -smp 1 -S`, with no disk and no
network. The GPU was selected as reims-ctl selects it (`MESA_VK_DEVICE_SELECT` and
`VK_LOADER_DEVICE_SELECT`), and `REIMS_VGPU_LOG=info` was set. The ROM was a copy of
WSM's `ReimsGraphics-4da5fbb5f7090a4f.rom`, SHA-256
`749434f87f562895548f60681cd4cd8bf6cc0d0e967ac2fea297674426709161`.

| Check | Result |
|---|---|
| P0 Step 4b WHPX: no `Failed to create a virtual processor` | pass. QEMU was still running at 8 s. The only warnings were WHPX's usual PMU, TSC deadline and `svm` warnings |
| `reims-graphics-pci` on `10de:1c82` (GTX 1050 Ti): no `rvg_graphics_device_create` | pass. Logged: `the library's GPU is Vulkan device 0, NVIDIA GeForce GTX 1050 Ti`, then `the rt platform's device: NVIDIA GeForce GTX 1050 Ti (10de:1c82), driver NVIDIA 560.94`. The enabled device extensions do not include `VK_KHR_shader_quad_control`, and the capabilities report `quad_control: false`. The window and its swapchain opened (MAILBOX, 4 images) |
| `reims-graphics-pci` on `8086:3e92` (UHD 630): no `rvg_graphics_device_create` | pass. It opened as before (`the rt platform's device: Intel(R) UHD Graphics 630`) |

The full output is in `build\test-qemu-reims.log` (gitignored). The script printed `PASS`.

## Still to do

- A macOS guest test on the GTX 1050 Ti. The coordinator schedules it after the
  WSMac setup finishes.
- Shipping: strip the binary, package it, and record it in THIRD_PARTY_NOTICES and
  QEMU-SOURCES.txt. Not done; the owner decides.

## T2: guest test on the GTX 1050 Ti (2026-12-08): PASS

The coordinator ran this test with the owner's OK. The agent's own attempt was
stopped by its permission check before the VM started; the install was restored
each time.

**Setup**
- In the WSMac dist, `qemu\current` was replaced by this build
  (`qemu-system-x86_64.exe` SHA-256 `0b356965f75e90d0…`). Its DLL set matched the
  shipped one.
- `reims-ctl set wsmac-default --gpu 1` pinned the GTX 1050 Ti (`10de:1c82`,
  `nv-vk64.json`), and VM logs were turned on at `info`.

**Boot**
- `POST /api/vm/start` returned ok in 7.9 s.
- `qemu.log` shows `the rt platform's device: NVIDIA GeForce GTX 1050 Ti (10de:1c82), driver NVIDIA 560.94`.
- `VK_KHR_shader_quad_control` is not among the enabled device extensions.
- The log names the build: `reims-vgpu 3731afd9…-dirty on metal2vulkan 0b0ac58e…`.
- It has no `rvg_graphics_device_create` line and no refusal.

**Guest**
- macOS 26.7.3. SSH answered after about 50 s, and Finder logged in as `wsm`.
- `system_profiler SPDisplaysDataType` reports:
  - Chipset Model "AMD - GeForce GTX 1050 Ti", VRAM 4.1 GB.
  - **Metal Support: Metal 3**.
  - Reims Display at 1920x1080.

**Apps**

| Check | Result |
|---|---|
| Calculator launched through `/api/apps/launch` (window 230x408). `7*6` and Enter typed through `/api/stream/key` | pass. The stream frame showed `7×6 = 42` |
| Terminal rendering | pass. Its window and earlier content were drawn |
| Typing into Terminal | unverified, not counted as a GPU failure. On the first try, focus moved late and the keys went to Calculator (`c` cleared it). On the second try, the keys reached Terminal while it was restoring its session, and no echo showed in the frame. Input itself is shown by the Calculator check |

Frame timing against the Intel GPU was not measured.

**Restore**
- The VM was stopped through the API.
- This build was moved to `qemu\current.nvtest`, where it stays in the dist for
  later. `current.wsm026` was moved back to `current`; the hash `ae59363d…` matches.
- `vm.toml.bak-nv` was copied back: Intel `8086:3e92`, logs off.
- One boot on the shipped QEMU and the Intel GPU reached Finder, with the GPU shown
  as "UHD Graphics 630, Metal 3". The VM was then stopped. WSMac works as before.

**Still open (not part of T2)**
- Strip the binary and package it.
- Update THIRD_PARTY_NOTICES and QEMU-SOURCES.txt as shipped.
- Remove the manual `--gpu 2` step from setup, together with the P3 fallback
  (M3.4/R3).
