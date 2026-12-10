# QEMU usb-host on libusb's UsbDk backend (H11)

Branch `feature/qemu-usbdk`, based on `feature/whpx-reset-state` (`9fb850e`). Patch only: no
QEMU was built and no VM was run for this change.

## 1. Finding

The H11 T2 found that a CH340 serial adapter never reached macOS. The pinned QEMU
(`qemu-reims-vgpu` `4571bc5f`, VERSION 11.1.90, stripped exe `45e34d4a...`) initialises
libusb in `usb_host_init()` (`hw/usb/host-libusb.c:391-425`) with `libusb_init(&ctx)` and
then sets only `LIBUSB_OPTION_LOG_LEVEL` (lines 405-409). It never sets
`LIBUSB_OPTION_USE_USBDK`, so libusb stays on its default WinUSB backend. That backend
opens only devices bound to WinUSB: devices on usbser, CH34x or composite drivers cannot be
opened, even with UsbDk 1.0.22 installed.

- **Upstream QEMU:** `master` `hw/usb/host-libusb.c` has no `USBDK` anywhere; the only
  libusb option it sets is the log level (John Thomson's libusb-1.0.22 change, pulled in
  Gerd Hoffmann's usb-20180427 pull request,
  https://patchwork.kernel.org/project/qemu-devel/patch/20180427102033.20232-3-kraxel@redhat.com/).
  No qemu-devel patch that enables UsbDk in usb-host was found.
- **Reims-Go issue #111** (https://github.com/Nwflower/Reims-Go/issues/111) reports the same
  gap (`host-libusb.c:405-409`, WinUSB only) and a side effect of UsbDk: HMP `info usbhost`
  calls `libusb_open()` on every device with an iProduct string. Under UsbDk each open is a
  redirect start and stop (about 3.3 s per device, with a port reset), so live host devices
  (NIC, keyboard, mouse) drop out. WSMac does not call `info usbhost`
  (`src/` has no use of it); it lists devices with its own libusb context.
- **WSMac's own lister already uses UsbDk:** `enumerate_apple_usb()`
  (`src/wsm-runtime/include/wsm/usb_passthrough.hpp:32-39`) sets option 1 on its context,
  because UsbDk numbers buses and addresses differently from WinUSB. With the pinned QEMU on
  WinUSB, the `hostbus`/`hostaddr` it passes to `device_add` can name another device; the
  route then retries by `vendorid`/`productid` (`wsmd_routes.cpp:423-435`). With this patch
  both sides use the same backend again.

## 2. libusb behaviour

The build uses `mingw-w64-clang-x86_64-libusb-1.0.30-1` (`scripts/msys2-clang64.lock`),
`LIBUSB_API_VERSION` `0x0100010C`. `LIBUSB_OPTION_USE_USBDK` exists from 1.0.22 (API
`0x01000106`).

- `windows_init()` (libusb `libusb/os/windows_common.c`, v1.0.30) always initialises the
  WinUSB backend and tries UsbDk; when UsbDk is missing it logs "UsbDk backend is not
  available" at info level and leaves `usbdk_available` false.
- `windows_set_option()` for `LIBUSB_OPTION_USE_USBDK`: without UsbDk it logs "UsbDk backend
  not available" and returns `LIBUSB_ERROR_NOT_FOUND`; the context keeps WinUSB. So there is
  no silent fallback inside libusb, but the error is harmless: the caller only has to go on.
- `libusb.h` says the option "should be set at initialization with libusb_init_context()".
  `libusb_init_context()` with the option fails the whole init when UsbDk is missing
  (`core.c`: a failed option goes to `err_free_ctx`), which would need a second init. The
  patch sets it with `libusb_set_option()` straight after `libusb_init()` instead, the only
  way before 1.0.27: at that point the context has no device open and no device list (the
  Windows backend has no hotplug), which is what the note protects.

## 3. The patch

`packaging/patches/qemu-usbdk-backend.patch`, after `libusb_init()` in `usb_host_init()`:

```c
#if defined(CONFIG_WIN32) && LIBUSB_API_VERSION >= 0x01000106
    rc = libusb_set_option(ctx, LIBUSB_OPTION_USE_USBDK);
    if (rc != LIBUSB_SUCCESS) {
        warn_report("usb-host: UsbDk backend unavailable (%s), using WinUSB",
                    libusb_error_name(rc));
    }
#endif
```

`usb_host_init()` returns early once `ctx` exists, so the warning is printed at most once per
QEMU process, and only when usb-host is used. Non-Windows builds are unchanged.

Checked: `git apply --check` on a clean `4571bc5f` tree; the new block compiles with
`clang -fsyntax-only -Wall -Werror` against CLANG64's libusb 1.0.30 `libusb.h`.

Wiring, as for `qemu-whpx-win10-reset-state.patch` (`f5da0af`): after it in `QEMU_PATCHES`
(`scripts/build-qemu-reims.sh`), in `qemu-manifest.json` `patches` and in `QEMU-SOURCES.txt`.
`qemu-build.yml` already runs on `packaging/patches/**`. `stripped_sha256`, `files` and
`source_runs` are not changed: the gate refuses the new binary until it passes the guest test
and is re-pinned with the WHPX patch (January re-pin). Only `qemu-system-x86_64.exe` should
differ; `libusb-1.0.dll` comes from the same lock.

## 4. Local test build plan (not started)

The coordinator schedules it after the running VM test ends. Everything is outside the
worktree and outside `H:\Coding\whpx-src` (read only). The build uses this worktree's
`scripts\build-qemu-reims.ps1`, so it applies exactly the patch list above.

1. Seed a work folder from the WHPX local build (saves the clone and most of the Rust
   library build), then put `vendor/qemu` back to clean so the script applies all nine
   QEMU patches itself (its `apply` refuses a tree with other changes):

   ```bash
   S=/h/Coding/usbdk-src
   mkdir -p $S/qemu-reims-src
   cp -a /h/Coding/whpx-src/qemu-reims-src/{reims-vgpu,metal2vulkan-wsm,target} $S/qemu-reims-src/
   git -C $S/qemu-reims-src/reims-vgpu/vendor/qemu checkout -- .
   git -C $S/qemu-reims-src/reims-vgpu/vendor/qemu status --short   # expect no output
   ```

   Do not copy `qemu-build`: meson stores absolute source paths, so QEMU is configured anew.

2. Build QEMU only, from PowerShell, at idle priority:

   ```powershell
   $env:WORK = '/h/Coding/usbdk-src/qemu-reims-src'
   $env:OUT  = '/h/Coding/usbdk-src/qemu-reims'
   [System.Diagnostics.Process]::GetCurrentProcess().PriorityClass = 'Idle'
   & H:\Coding\WSMac-qusbdk\scripts\build-qemu-reims.ps1 -Parts qemu -Jobs 4 *>&1 |
       Out-File -Encoding utf8 H:\Coding\usbdk-src\build1.log
   ```

   Pass: the log shows `applying qemu-usbdk-backend.patch to qemu`, the build ends with
   `done: /h/Coding/usbdk-src/qemu-reims`, and
   `grep -a -c "UsbDk backend unavailable" /h/Coding/usbdk-src/qemu-reims/stripped/qemu-system-x86_64.exe`
   is 1 or more. Record `SHA256SUMS`.

3. Stage it beside the pinned build, never over it:

   ```bash
   Q=/h/Coding/WSMac/dist/WSMac-0.1.0-win64/runtime/reims-ctl/qemu
   D=$Q/current.usbdk01
   [ ! -e "$D" ] || { echo "exists $D"; exit 1; }
   cd /h/Coding/usbdk-src/qemu-reims
   find . -type f | sed 's|^\./||' |
     grep -v -E "^(SHA256SUMS|include/|lib/libfdt|lib/libqemu_plugin|lib/pkgconfig/libfdt|stripped/)" |
     while read f; do mkdir -p "$D/$(dirname "$f")"; cp "$f" "$D/$f"; done
   cp stripped/qemu-system-x86_64.exe "$D/bin/"
   find "$D" -type f | wc -l          # expect 220, as qemu/current
   sha256sum "$D/bin/qemu-system-x86_64.exe"
   ```

   Only the coordinator swaps `qemu\current` (VMs stopped, the pinned build kept as
   `current.pin45e3`), as for whpx01..06.

4. Guest T2, after the swap:
   - Attach the CH340 (1a86:7523) from WSMac. Pass: the QEMU log has no
     `UsbDk backend unavailable` line, the attach succeeds and macOS lists the device
     (`system_profiler SPUSBDataType`, `ioreg -p IOUSB`).
   - Regression: attach and detach one device that worked before (iPhone or Bluetooth
     adapter); the bus and address from WSMac's list now match QEMU's.
   - Do not run HMP `info usbhost` under UsbDk (Reims-Go #111: port resets of live host
     devices).
   - The no-UsbDk path (one warning, WinUSB) is not testable on this PC without
     uninstalling UsbDk; it rests on libusb's documented `LIBUSB_ERROR_NOT_FOUND`.

## 5. Local pin (owner 2026-12-10)

The owner skipped the GitHub Actions build for this re-pin: QEMU with the WHPX reset-state and
UsbDk patches is built twice on the owner PC and that build is pinned and shipped.
`.github/workflows/qemu-build.yml` and the runner path stay as they are, so a runner build can
re-pin it later.

`packaging/qemu-manifest.json` says where its pin came from in `provenance`:

- `"runner"`: `source_runs` lists two or more `qemu-build.yml` runs that built `stripped_sha256`.
- `"local"`: no `source_runs`; `local_pin` holds `build_host` (no personal data), `patches`
  (each patch of the manifest's `patches`, in the same order, with its SHA-256) and `builds`:
  two or more local builds, each with `name`, `stripped_sha256`, `files_sha256` and
  `build_log_sha256`. The source revisions are the manifest's `sources` (`QEMU_REV`,
  `REIMS_REV`, `M2V_REV` of `scripts/reims-pins.env`), the same for both kinds of pin.

`packaging/qemu-gate.ps1` refuses a runner pin with fewer than two runs, and a local pin with
fewer than two distinct builds, a build whose `stripped_sha256` or `files_sha256` differs from
the manifest, a build without a log SHA-256, `source_runs` beside it, or a patch in
`packaging/patches` whose SHA-256 differs from the one recorded. `files_sha256` is the SHA-256 of
the `sha256sum`-format lines `<sha256>  <path>` (lowercase, `/` paths, sorted by byte order) over
`files`, so the two builds' staged file lists must match the pinned list. Every other check is
unchanged: the shipped `qemu-system-x86_64.exe` must match `stripped_sha256` and every staged
file must match `files`. Tests: `packaging/tests/qemu-gate-tests.ps1`.

The local builds use the same absolute work folder one after the other (a build embeds its source
paths), each from a clean `qemu-build`, with `SOURCE_DATE_EPOCH` from `scripts/reims-pins.env`.
The GPL source bundle needs nothing new: the sources are the same pinned archives, and
`Get-BundlePatchFiles` takes every patch in the manifest's `patches`, so both new patches ship in
it.

### Swapping the local pin for a runner pin

When GitHub Actions is available again:

1. Run `qemu-build.yml` twice on the commit that holds the same patches. Both runs must give the
   same `SHA256SUMS`.
2. If their stripped `qemu-system-x86_64.exe` equals the local `stripped_sha256` and their files
   equal `files`, only the provenance changes: set `"provenance": "runner"`, add the two run ids
   as `source_runs` and delete `local_pin`.
3. If they differ (a runner build embeds other source paths), re-pin as before: the runner's
   `stripped_sha256` and `files`, `"provenance": "runner"`, its `source_runs`, no `local_pin`;
   then the short guest T2 on the runner artifact (WHPX reboots, UsbDk attach) before release.
4. Update the expected SHA in `qemu-gate-tests.ps1`, run it and `verify-release-tests.ps1`, and
   record the change in `STATUS.md` and `limitation.md` (L-224, L-1104).
