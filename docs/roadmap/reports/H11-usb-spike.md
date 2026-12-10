# H11 USB and serial: host work (H11-1, host parts of H11-2)

Branch `feature/h11-usb-serial`, based on `release/0.1.0-alpha.2` (`d5bde2e`). Plan: post-alpha plan
section 5, #11. Prep: `docs/spikes/hardware-0.2.0-prep.md` on `feature/hw-spike-prep`.

This part is host-only and T1-tested. No driver was installed, no serial port was opened, no device
was flashed and no VM was started. The T2 sections below are the steps for the coordinator; their
results go into this file when they run.

## 1. What changed

### Device filter (`usb_passthrough.hpp`, `usb_device_kind`)

`GET /api/usb/devices` used to list only Apple devices (`05AC`) and devices whose device descriptor
class is `E0/01/01`. It now reads each device's interface classes too (from libusb's cached
configuration descriptors, without opening the device) and applies, in this order:

1. **Refused, always** (wins over every allow rule):
   - a device that backs a Windows network adapter: every present device of class Net
     (`GUID_DEVCLASS_NET`), walked up to its first `USB\VID_xxxx&PID_yyyy` ancestor
     (`host_network_usb_ids`). A Bluetooth PAN adapter (`BTH\...`) is skipped, since every
     Bluetooth radio has one. If this list cannot be read, the route answers 503 and lists nothing;
   - a device with a network interface: CDC ECM (`02/06`), ATM (`02/07`), MDLM (`02/0A`), EEM
     (`02/0C`), NCM (`02/0D`), MBIM (`02/0E`), RNDIS (`E0/01/03`, `EF/04/01`);
   - hubs (`09`), HID boot devices (`03/01`, the keyboard and mouse in use), mass storage (`08`, the
     host's disks).
2. **apple:** vendor `05AC`.
3. **bluetooth:** `E0/01/01` on the device or any interface.
4. **serial:** Espressif `303A` (any product), Silicon Labs CP210x `10C4:EA60`, WCH CH34x `1A86`,
   FTDI `0403`, Prolific PL2303 `067B`; or CDC-ACM (`02/02` on an interface, or device class `02`).

The host's RTL8851BU (`0BDA:B851`, Wi-Fi plus Bluetooth on one USB device) is refused by rule 1:
Windows uses its interface 2 as the Wi-Fi adapter. Without rule 1 it would now be listed as a
Bluetooth adapter (its interface 0 is `E0/01/01`), and attaching it would cut the host's only
internet link. `wsmac_usb_filter_tests` checks this case explicitly.

Attach (`POST /api/usb/attach`) still accepts only a device that the filter lists right now
(bus, address, product and vendor must match exactly one listed device).

### Attach that follows a re-enumeration

`device_add usb-host` used `hostbus` + `hostaddr` + `vendorid` + `productid`. QEMU's own docs say
"the hostaddr isn't stable. The next time you plug the device into the host it will get a new
hostaddr" ([QEMU USB emulation](https://www.qemu.org/docs/master/system/devices/usb.html), "Using
host USB devices on a Linux host"; the same properties apply on Windows: `hostbus`, `hostaddr`,
`hostport` "Specifies the physical port the device is attached to", `vendorid`, `productid`).

It now sends `hostbus` + `hostport` + `vendorid` + `productid` when libusb reports the port path, and
`hostaddr` only when it does not (`usb_host_add_command`). The port string is built as QEMU builds
it (`usb_host_get_port` in [hw/usb/host-libusb.c](https://gitlab.com/qemu-project/qemu/-/blob/master/hw/usb/host-libusb.c):
`libusb_get_port_numbers`, joined with `.`), from the same `libusb-1.0.dll` and backend QEMU uses.

Why this follows an ESP32 reset into its bootloader: QEMU's `usb_host_auto_check` (same file) runs
every 2 s, matches every filter that is set (bus, address if non-zero, port if set, vendor,
product) and opens a matching device that is not open. A device that re-enumerates on the same port
keeps bus, port, vendor and product, so QEMU re-opens it; with `hostaddr` in the filter it never
matched again. The ESP32-S3 and ESP32-C6 USB-Serial/JTAG keep `303A:1001` in the ROM bootloader
(to confirm in T2).

The device id in the API (`attached` state, QMP id `wsmusb_<bus>_p<port>_<product>`) is keyed by
port too, so the Settings card and `wsmac --list --usb` still show "attached" after the address
changed, and Disconnect still finds the QMP device.

Limits (also `L-1101`): QEMU stops retrying a device after 3 failed opens (`errcount >= 3`); a
device that comes back with another product id (some boards' bootloaders) is not followed;
moving the device to another port needs a new Connect.

### Listing

- API: each device in `GET /api/usb/devices` has `kind` (`apple`, `bluetooth`, `serial`) and
  `port` (QEMU's hostport, empty when unknown), besides `bus`, `address`, `product`, `vendor`,
  `attached`. The route stays bearer-token only, not `guest_reachable`.
- CLI: `wsmac --list --usb` (read-only) prints `ID KIND WHERE STATE`, for example
  `303a:1001  serial     1:port 4     attached`.
- Settings > Devices: the card names serial devices "Serial device (USB-serial, ESP32)", shows
  `bus:port N`, and says that network adapters, hubs, keyboards, mice and disks are never listed.

## 2. No driver swap: a Windows COM port in the guest (design, not implemented)

The alternative keeps the USB-to-TTL adapter (or an ESP32 bridge port) on its Windows vendor driver
and gives macOS a serial device fed by the Windows COM port.

QEMU side: a character device for the COM port, plus `usb-serial` on the existing `xhci.0` bus.
`usb-serial,chardev=id` "emulates an FTDI FT232BM chip connected to host character device id"
([QEMU USB emulation](https://www.qemu.org/docs/master/system/devices/usb.html)). It is
`0403:6001` (`hw/usb/dev-serial.c`), so macOS binds Apple's FTDI driver (`AppleUSBFTDI`) and the
port appears as `/dev/cu.usbserial-<serial>` (to confirm in T2; QEMU's default serial string is
used). Both pieces can be hot-added by QMP (`chardev-add`, `device_add`), like usb-host.

**Why it is not implemented now:** QEMU's Windows serial chardev is unfit to run under wsmd:

- `win_chr_serial_init` in [chardev/char-win.c](https://gitlab.com/qemu-project/qemu/-/blob/master/chardev/char-win.c)
  calls `CommConfigDialog(filename, NULL, &comcfg)` when it opens the port: a modal Windows dialog.
  Under wsmd (hidden QEMU) it would block QEMU's main loop until someone closes it.
- `chardev/char-serial.c` sets `chr_ioctl` only under `#ifndef _WIN32`, so the baud rate macOS sets
  through the emulated FTDI (`CHR_IOCTL_SERIAL_SET_PARAMS` in `dev-serial.c`) is ignored on
  Windows: the port keeps whatever the dialog or Windows' defaults set.

**Design that works around both** (size M, for H11-3 if the owner prefers no driver change):
wsmd opens the COM port itself (`CreateFileW("\\\\.\\COMn")`, `SetCommState` at a baud from
`.wsmacconfig`, default 115200 8N1) and bridges it to a QEMU `socket` chardev on a localhost port,
hot-added with `chardev-add` (`backend: socket, server: false`) and `device_add usb-serial`. The
baud is fixed per port (set in Settings or `.wsmacconfig`); the guest's baud setting has no effect.
This fits a Pi console (fixed 115200). It does **not** fit ESP32 flashing (esptool changes baud and
toggles DTR/RTS for the reset into the bootloader), so ESP32 work stays on usb-host passthrough.
Detach: `device_del`, `chardev-remove`, close the COM handle.

Open points for that design: the bridge thread's lifetime across a guest restart; COM port
re-enumeration after an unplug; the security review (the guest gets a raw byte pipe only; the COM
port choice stays bearer-token only).

## 3. T2 steps for the coordinator

Lane 1 (WSMac's USB card, the owner's VM), after the owner has installed the chosen Windows driver
(section 4). Build: this branch's `wsmacd`/Manager. Record each command's output in this file.

### 3.1 Before plugging anything (tonight)

1. `wsmac --list --usb`: the RTL8851BU (`0bda:b851`) must **not** appear. Record the list.
2. Settings > Devices > Refresh: same list, no RTL8851BU, no keyboard, mouse, hub or disk.

### 3.2 Each device, one at a time (tonight)

For the USB-to-TTL adapter, then the ESP32-S3 (native USB port), then the ESP32-C6 (native USB
port):

1. Plug the device in. In PowerShell (read-only):
   `Get-PnpDevice -PresentOnly | ? InstanceId -match 'VID_(303A|10C4|1A86|0403|067B)' | ft Status,Class,FriendlyName,InstanceId`.
   Record VID:PID, the Windows driver, and the COM port if any.
2. `wsmac --list --usb`: the device appears with kind `serial` and `bus:port N`. Record it.
3. Start macOS. Settings > Devices > Connect on that row. Expect "ok"; on 409 record the
   `[wsmd] USB attach failed:` line from the wsmd log (driver not usable by libusb).
4. In macOS (over `wsmac`):
   - `system_profiler SPUSBDataType` (the device, with VID:PID);
   - `ioreg -p IOUSB -l -w0 | grep -E '"(idVendor|idProduct|USB Product Name)"'`;
   - `ls /dev/cu.*`: the adapter gives `/dev/cu.usbserial-*` (FTDI, CP210x, PL2303) or
     `/dev/cu.wchusbserial*` / `/dev/cu.usbserial-*` (CH34x); an ESP32 gives `/dev/cu.usbmodem*`.
   Record which macOS version and whether a driver matched (`kextstat`/`systemextensionsctl list`
   is not needed: the `/dev/cu.*` node is the evidence).
5. `wsmac --list --usb` shows `attached`. Disconnect in Settings. In macOS the `/dev/cu.*` node is
   gone; in Windows the device is back (step 1 command, Status `OK`).

### 3.3 ESP32 bootloader re-attach (tomorrow, H11-4 groundwork)

With the ESP32-S3 attached (3.2 step 3) and esptool in the guest (H11-4 installs it):

1. Note `wsmac --list --usb` (bus, port, address) and `ls /dev/cu.usbmodem*` in macOS.
2. In macOS: `esptool.py --port /dev/cu.usbmodem<N> chip_id`. esptool resets the chip into the
   ROM bootloader; the device re-enumerates.
3. Expect: `chip_id` succeeds (it reads through the re-enumerated device), and after about 2 s
   `/dev/cu.usbmodem*` is back in macOS. `wsmac --list --usb` shows the same `bus:port`, a new or
   the same address, and `attached`. Record whether the product id stayed `1001`.
4. Disconnect in Settings works (the QMP id is port-based).
5. Repeat 1 to 4 on the ESP32-C6.
6. Unplug the ESP32-S3 while attached, wait 5 s, plug it into the **same** port: it returns to
   macOS without a new Connect. Plug it into **another** port: it stays on Windows (expected, L-1101).

### 3.4 Pass criteria

- 3.1: the RTL8851BU never listed.
- 3.2: each device listed as `serial`, attaches, shows a `/dev/cu.*` node, detaches back to Windows.
- 3.3: the ESP32 stays attached across its bootloader reset on both boards, or the failure is
  recorded with the product id and the wsmd log.

## 4. Owner steps

1. **Choose the Windows driver approach** (administrator, the agent does none of this):
   - **UsbDk (no per-device swap):** install UsbDk from `github.com/daynix/UsbDk` releases. The
     vendor drivers stay; a device leaves Windows only while macOS holds it. The libusb wiki notes
     a stability risk.
   - **WinUSB with Zadig:** per device, Zadig > Options > List All Devices > the exact VID:PID >
     WinUSB > Replace Driver. Windows loses that device's COM port until reverted in Device Manager.
     **Never select `0BDA:B851` (the Realtek Wi-Fi and Bluetooth) or any of its interfaces.**
2. Plug the USB-to-TTL adapter, the ESP32-S3 and the ESP32-C6 one at a time when asked; on boards
   with two USB ports use the one marked "USB" (native), not "UART".
3. Raspberry Pi (H11-3): `enable_uart=1`; adapter TX to Pi GPIO 15 (RX), adapter RX to GPIO 14
   (TX), GND to GND; 3.3 V logic only, do not connect the adapter's VCC. Pi on its own supply.
4. Decide whether H11-3 also wants the no-driver-swap COM bridge (section 2, size M), or only the
   USB passthrough.

## 5. T1 evidence

See the commit message and the coordinator report for the exact ctest counts.
New: `wsmac_usb_filter_tests` (filter, network-adapter refusal with `0BDA:B851`, port path, attach
command). Extended: `wsmac_cli_args_tests`, `wsmac_cli_control_tests` (`--list --usb`).

## 6. T2 results (2026-12-10, lane 1)

Build `59d6157` deployed to the dev dist (RC2 restored afterwards, byte-identical). UsbDk 1.0.22
installed by the owner. Tahoe 26.7.3 (25G342). Evidence: `H:\Coding\alpha-t2\h11-t2\SUMMARY.txt`.
Devices: CH340 `1A86:7523` (COM12, TX-RX loopback), ESP32-S3 native `303A:1001` (COM11 usbser plus a
WinUSB JTAG interface), ESP32-S3 UART bridge CH343 `1A86:55D3` (COM8).

**Main finding: the pinned QEMU never uses UsbDk (L-1104).** At `QEMU_REV` `4571bc5f`,
`usb_host_init` in `hw/usb/host-libusb.c` sets only `LIBUSB_OPTION_LOG_LEVEL`. The bundled libusb
1.0.30 then uses WinUSB for the context ("By default, new contexts will use the WinUSB backend",
`libusb/os/windows_common.c`). QEMU can therefore open only WinUSB devices or interfaces, whatever
UsbDk does. Section 1's statement that the list uses "the same backend QEMU uses" is wrong for this
QEMU: wsmd's list sets UsbDk, QEMU does not.

| Step | Result |
| --- | --- |
| 3.1 `wsmac --list --usb` | PASS: `1a86:7523 serial 1:port 1`, `1a86:55d3 serial 1:port 5`, `303a:1001 serial 1:port 6`; no `0bda:b851`, keyboard, mouse, hub or disk |
| 3.2 CH340 | FAIL (L-1104): the API answers `{"ok":true}` and the list says `attached`, but QEMU never opens the device (its `info usb` shows the placeholder "USB Host Device", 1.5 Mb/s). Nothing appears in macOS. The loopback works on Windows (COM12). Detach returns cleanly |
| 3.2 ESP32-S3 native | FAIL (L-1104): QEMU opens the composite through its WinUSB JTAG interface. macOS shows the device (`SPUSBHostDataType`: Espressif `0x303a/0x1001`, 12 Mb/s), but setting configuration 1 stalls (`endpoint 0x00: status 0xe0005000 (pipe stalled)`). macOS gets no interfaces: no `/dev/cu.usbmodem*` and no class FF interface. Detach PASS: COM11 (usbser) and JTAG (WinUSB) unchanged |
| 3.2 CH343 | FAIL (L-1104): same as the CH340. Detach PASS (COM8, `CH343SER_A64`) |
| 3.3 bootloader re-follow (S3, BOOT+RESET then RESET) | PASS for the follow logic: same port 6, address 3 to 7 to 8, product id stays `1001` in the ROM bootloader. macOS re-enumerated the device about 2 s after each reset without a new Connect. Disconnect found the port-keyed id. The device stays unusable because of the stall |
| openocd `board/esp32s3-builtin.cfg` | not run: macOS had no JTAG interface |

Other notes:

- `system_profiler SPUSBDataType` prints nothing on Tahoe 26.7. Use `SPUSBHostDataType`.
- No "Allow accessory to connect?" prompt appeared, because no interface ever reached macOS.
- No driver was changed, nothing was flashed, and `0BDA:B851` was never attached.

**Next:** a QEMU patch that calls `libusb_set_option(ctx, LIBUSB_OPTION_USE_USBDK)` on Windows and
ignores a failure (no UsbDk installed). It needs two runner builds and a re-pin (pin policy).
Then rerun section 6. The no-driver-swap COM bridge (section 2) does not depend on this.
