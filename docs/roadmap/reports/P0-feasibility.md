# P0 feasibility gate (Task A3)

**Result: PASS** on 2026-12-06, with two workarounds. Both are recorded as WSMac work items.

## Host

- Intel Core i5-8400, 16 GB RAM, GeForce GTX 1050 Ti (driver 560.94) and Intel UHD 630.
- Windows 10 Home 22H2, build 19045.6466. WHPX is present. WSL2 and Docker stayed active.
- WSM installed at `H:\software\WSM`. The owner chose this instead of the planned `H:\WSM-gate`, and runtime storage is under it.

## Timeline

| Time | Event |
| --- | --- |
| 19:21 | WSM 0.2.5 setup started. macOS Tahoe 26.7.3 (25G342) download: 18.4 GB in about 51 min. |
| 20:12 | 0.2.5 failed at 42%. QEMU reported `WHPX: Failed to create a virtual processor, hr=80070057`. |
| 20:35 | WSM 0.2.6 installed over 0.2.5. It failed at 42% again, this time on the GPU (below). |
| 20:40 | The VM was switched to the Intel GPU and setup was retried. The VM started. |
| 22:12 | `macOS is ready` (100%): about 1 h 31 min from the retry, about 2 h 51 min including the download. |
| 22:2x | Calculator and Terminal were added and opened. Both windows streamed to the Windows desktop. Keys typed into Terminal ran in the guest, confirmed over SSH. |

## Failures and root causes

1. **WSM 0.2.5: vCPU creation fails on Windows 10.**
   - The bundled QEMU was missing `qemu-whpx-win10-compat.patch`.
   - QEMU's TSC-deadline probe deletes vCPU 0 on the real partition. Windows 10 19045 then rejects re-creating vCPU 0 with `E_INVALIDARG`.
   - Reproduced with a bare `qemu-system-x86_64 -accel whpx -m 512 -smp 1`.
   - Fixed upstream in 0.2.6 (issue #138).
2. **WSM 0.2.6: GPU refused (TD-52).**
   - reims-vgpu auto-selects the discrete GPU.
   - metal2vulkan refuses the GTX 1050 Ti with `InvalidDescriptor(DeviceDescription)`. QEMU then exits with `rvg_graphics_device_create: the host refused memory, a pipe, a thread or a GPU device`.
   - Workaround: `reims-ctl set wsm-default --gpu 2` (Intel UHD 630). Original config kept as `vm.toml.bak-claude`.
   - Setup only reported "The macOS installer didn't start."
3. **Commit memory.**
   - One retry was refused by the pre-check: "not enough available committed memory (5120 MiB needed)".
   - The host had about 5.7 GB of commit available with WSL2 and Docker running.

## Measurements

- Guest: macOS 26.7.3 (25G342), 4 vCPU, 5 GiB RAM.
- QEMU working set while running: about 4.3 GB.
- Graphics: Intel UHD 630 through reims-vgpu. The compositor runs on the GTX 1050 Ti.

## Other findings

- **API error message.** `POST /api/apps/add-builtin` answers "WSM is busy adding another app" for any rejected path, including an invalid one. Belongs to the P2 API error work.
- **Test-harness note.** Git Bash rewrites `/System/...` arguments into Windows paths. Set `MSYS_NO_PATHCONV=1` when scripting guest paths.
- **Stray QEMU window.** A QEMU window titled "Reims vGPU - click to capture input" stays open until the VM's next start, because `REIMS_VGPU_WINDOW=0` applies only then.

## Decision

Pass. P0 Part B can proceed, keeping WSM 0.2.6 installed for Task B6.

Every QEMU and reims build WSMac uses must pass both checks in plan Task A3 Step 4b:

- the WHPX vCPU check;
- the `reims-graphics-pci` device-create check.
