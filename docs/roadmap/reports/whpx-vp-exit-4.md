# `WHPX: Unexpected VP exit code 4`: cause and proposed fix

Date: 2026-12-08. Tracks limitation L-224 (and L-220, L-228 for the recovery).
Research and code reading only: no VM was run for this report.

## Result

Exit code 4 is `WHvRunVpExitReasonUnrecoverableException`. Hyper-V returns it when a
guest vCPU **triple-faults**. QEMU's WHPX loop has no handler for it: it logs the line and
pauses the VM (`vm_stop(RUN_STATE_PAUSED)`).

**Best hypothesis (confidence: high for the trigger, medium for the mechanism):**
the triple fault comes in the boot that follows a **guest-initiated warm reset**. On this
host, QEMU cannot reset the Hyper-V partition at a warm reset. `WinHvPlatform.dll` on
Windows 10 19045 does not export `WHvResetPartition`, and WSMac's
`qemu-whpx-win10-compat.patch` makes QEMU skip the call when it is absent. QEMU then
rewrites only the architectural registers it knows about. Hyper-V keeps the rest of
the vCPU state from the macOS run before the reset: the pending interruption and
pending event registers, the interrupt shadow, the interrupt-window request and the
debug registers. A stale pending event delivered at the firmware's first
instructions, before an IDT exists, gives a triple fault. Which stale register does it
is not proven: no log records the guest state at the fault.

A cold start (a new QEMU process, so a new partition) never failed in the logs on disk.
The "cold boot" failures in L-224 are cold starts of the *runtime*: inside such a boot the
guest itself resets the machine at least once (firmware, OpenCore or installer reboots).

A CPU model or `-cpu` flag change is not indicated. The `xsavec`, `tsc-deadline` and
`spec-ctrl` warnings and the TSC-deadline message appear in every run, including all
runs that booted correctly. They stay the same across resets.

## 1. What exit 4 is, and what QEMU does with it

- Windows SDK `C:\Program Files (x86)\Windows Kits\10\Include\10.0.22621.0\um\WinHvPlatformDefs.h`
  line 1458: `WHvRunVpExitReasonUnrecoverableException = 0x00000004`. The same value is in
  the 10.0.26100.0 header and in Microsoft's
  [WHvRunVirtualProcessor](https://learn.microsoft.com/en-us/virtualization/api/hypervisor-platform/funcs/whvrunvirtualprocessor)
  page. That page lists it under "standard exits caused by operations of the virtual
  processor".
- Meaning: a triple fault. VirtualBox's Hyper-V back end maps this exit to
  `VINF_EM_TRIPLE_FAULT` (`nemR3WinHandleExitUnrecoverableException` in
  [NEMAllNativeTemplate-win.cpp.h](https://www.virtualbox.org/svn/vbox/trunk/src/VBox/VMM/VMMAll/NEMAllNativeTemplate-win.cpp.h)).
  Hyper-V's own event log uses the phrase "an unrecoverable error occurred on a virtual
  processor that caused a triple fault".
- QEMU, `target/i386/whpx/whpx-all.c` (the patched tree the build uses,
  `H:\Coding\WSMac-P3\build\qemu-reims-src\reims-vgpu\vendor\qemu`, lines 2937-2949):
  `WHvRunVpExitReasonNone`, `UnrecoverableException`, `InvalidVpRegisterValue`,
  `UnsupportedFeature` and `default` share one branch. That branch calls
  `error_report("WHPX: Unexpected VP exit code %d")`, then
  `whpx_get_registers(cpu, WHPX_LEVEL_FULL_STATE)`, then `vm_stop(RUN_STATE_PAUSED)`. The
  registers it reads are never printed. A QMP `cont` runs the same faulting state again.
  WSM issue #72 reports a second stop about 1 ms later. KVM and TCG handle a triple
  fault differently: they request a guest reset (`qemu_system_reset_request(SHUTDOWN_CAUSE_GUEST_RESET)`).

## 2. Why it happens here

### 2.1 The faults follow a guest warm reset

reims-vgpu's library writes its `rt-diag` and degradation lines at every device reset and
at exit. See `hw/display/reims-graphics-pci.c` lines 1841-1847
("as it does at a reset and at the exit") and `reims_graphics_pci_reset`, lines 2836-2850.
Each `rt-diag completed handlers ... N run` line therefore marks a reset, or the exit,
together with the GPU completions the guest's driver had made by then. N = 0 means
the macOS graphics driver had not run yet.

| Log (`H:\WSMac-runtime\WSMac-Runtime\vms\...`) | Dumps, in order (N) | Exit 4 |
| --- | --- | --- |
| `sequoia-t\logs\qemu.4.log` (22:28:51) | 0, 0, 2608, 92343, **exit 4**, 92851 | yes, line 107 |
| `sequoia-t\logs\qemu.3.log` (22:55:33) | 0, 0, 9921 (cancelled) | no |
| `sequoia-t\logs\qemu.2.log` (23:02:33) | 0, 0, 14089, **exit 4**, 14508 | yes, line 93 |
| `sequoia-t\logs\qemu.1.log` (23:06:54) | 0, 0, 2710, 5613, **exit 4**, 5832 | yes, line 107 |
| `sequoia-t\logs\qemu.log` (23:08:42, running) | 0, 0, 13091 | no |
| `wsmac-default\logs\qemu*.log` (5 runs, 19:58-20:34) | 0, 0, 0, N (exit) | no |

- In all three failures, the line just before `Unexpected VP exit code 4` is a reset
  dump taken *after* macOS had run (N > 0). The fault then came within the next boot,
  before that boot's driver made a few hundred completions (219, 419 and 508 up to the
  exit dump, which comes later, after WSMac stopped the paused VM).
- Count of resets after macOS had run, in the `sequoia-t` logs: 7. Three were followed by
  exit 4. Count of fresh QEMU starts in all ten logs: 10. None was followed by exit 4
  before such a reset. The sample is small: the Fisher exact p is about 0.05. It agrees
  with the mechanism in 2.2, but it does not prove it alone.
- The `wsmac-default` logs on disk (an installed Tahoe, normal boots) show only resets
  with N = 0 and no exit 4. The L-224 failure on `wsmac-default` at 19:09 rotated out of
  the logs, so its sequence cannot be checked.
- The setup timeline agrees (`H:\Coding\WSMac\dist\WSMac-0.1.0-win64\logs\provision.log`,
  lines 157, 170, 190 and 198): "setup runtime stopped (paused); restarting the existing
  disk" at 22:28:45, 22:55:26, 23:06:50 and 23:08:37. Each stop ends the run started before it:
  22:28:45 ends a run that rotated out, 22:55:26 ends `qemu.4`, 23:06:50 `qemu.2` and 23:08:37 `qemu.1`. In `qemu.1`, the guest reset twice in the 100 s before
  the fault.

### 2.2 A warm reset on Windows 10 leaves Hyper-V state behind

- `qemu-whpx-win10-compat.patch` (hunk 1) guards the reset call:
  `if (level == WHPX_LEVEL_RESET_STATE && cpu->cpu_index == 0 && whp_dispatch.WHvResetPartition)`.
  `WHvResetPartition` is a supplemental, optional import (`include/system/whpx-internal.h`
  line 111). On this PC, `C:\Windows\System32\WinHvPlatform.dll` does not contain the
  string `WHvResetPartition`. It does contain `WHvGetVirtualProcessorInterruptControllerState2`,
  `WHvRequestInterrupt` and `WHvSuspendPartitionTime`. Microsoft's
  [WHvResetPartition](https://learn.microsoft.com/en-us/virtualization/api/hypervisor-platform/funcs/whvresetpartition)
  page gives "Minimum supported Windows: Windows 11, version 21H2". According to that page,
  the call restores "the register state of each existing virtual processor ... to its initial
  values" and clears per-VP pending state.
- Without it, `whpx_set_registers(cpu, WHPX_LEVEL_RESET_STATE)` (lines 520-704) resets:
  the GPRs, RIP and RFLAGS, the segments, the descriptor tables, CR0/2/3/4, XCR0, the FPU,
  EFER, PAT, SYSENTER, STAR/LSTAR/CSTAR/SFMASK and the TSC. It also sets the APs to
  wait-for-SIPI (lines 551-563). The LAPIC is reset separately (`whpx_apic_reset`, then
  `whpx_apic_put`, `whpx-apic.c` lines 355-361). The register list states what it skips:
  "8 Debug Registers - Skipped" (line 641) and "Interrupt / Event Registers - Skipped" (line 683; register list at lines
  108-139). These are `WHvRegisterPendingInterruption`, `WHvRegisterInterruptState`,
  `WHvRegisterPendingEvent` and `WHvX64RegisterDeliverabilityNotifications`.
- QEMU writes these event registers while the guest runs. `whpx_vcpu_pre_run` injects
  PIC interrupts as `WHvRegisterPendingEvent` ExtInt events (lines 2244-2266), and it
  requests interrupt windows through `DeliverabilityNotifications` (lines 2280-2294).
  Hyper-V itself keeps an interruption pending when an exit interrupts its delivery
  (`ExecutionState.InterruptionPending`, read at line 2329). A pending event is
  injected at the next entry without a check of RFLAGS.IF. That is why QEMU waits for an
  interrupt-window exit first (`ready_for_pic_interrupt`). After a reset, RIP is at the
  reset vector and there is no IDT, so a stale event can lead to a fault in the firmware.
  Firmware code without an IDT that takes a fault ends in a triple fault.
- QEMU's own copy of that state (`AccelCPUState`: `window_registered`, `window_priority`,
  `ready_for_pic_interrupt`, `interruption_pending`, `interruptable`,
  `include/system/whpx-common.h`) is not cleared at a reset either.
- The intermittency fits: a fault needs an event pending on some vCPU at the moment
  QEMU stops the vCPUs for the reset. macOS's reboot path and OVMF's warm resets
  (port 0xCF9) usually do not leave one.
- Related upstream work: WSM issue
  [#72](https://github.com/mxhm11cr/WSM/issues/72) (Windows 10 19044, the same patches)
  reported exit 4 at *every* guest reboot. It points to the upstream QEMU commit
  "target/i386/whpx: handle processor reset", which this tree already contains: lines
  535-563 have the `WHvResetPartition` call, the TSC-deadline reset and the
  wait-for-SIPI re-arm. The upstream commit itself was not verified: the `vendor/qemu`
  checkout is shallow. With the wait-for-SIPI re-arm, the rate fell from "every reboot"
  to about 3 in 7. The part that remains is the state that only `WHvResetPartition`
  clears, and Windows 10 does not have that call.

### 2.3 Ruled out or not indicated

- **CPU model or flags:** the `-cpu 'Skylake-Client-noTSX-IBRS,...,check'` warnings
  (`tsc-deadline`, `spec-ctrl`, `xsavec` not supported by the host) and
  `Hyper-V refuses the TSC deadline timer's register, hr=80370309` appear in all ten logs,
  in the good runs as well as the bad ones. QEMU drops those features from the guest's
  CPUID, so the guest never sees them. CPUID is also the same before and after a reset.
  Dropping more flags would not change the reset path.
- **GPU:** the fault is in the vCPU, and the owner saw it on the Intel GPU and on the
  NVIDIA GPU.
- **`qemu-whpx-keep-vcpu0.patch` / TSC-deadline probe:** they act at partition creation,
  not at a reset.

## 3. Fix options

### 3.1 QEMU patch: complete the warm reset on Windows 10 (proposed)

`packaging/patches/qemu-whpx-win10-reset-state.patch` (written; **not** in
`QEMU-SOURCES.txt`, `build-qemu-reims.sh` or `qemu-manifest.json`). It applies after
`qemu-whpx-keep-vcpu0.patch` and changes `target/i386/whpx/whpx-all.c` only:

1. In `whpx_set_registers` at `WHPX_LEVEL_RESET_STATE`, when `WHvResetPartition` is
   absent, it writes the reset values that the call would restore:
   `PendingInterruption`, `InterruptState`, `PendingEvent` and
   `DeliverabilityNotifications` = 0, DR0-DR3 = 0, DR6 = `0xffff0ff0`, DR7 = `0x400`
   (Intel SDM Vol. 3A, "Processor State After Reset"). It writes them one at a time with
   `whpx_set_reg`: a register Hyper-V refuses is logged
   (`WHPX: Failed to set register ...`) and the others are still written.
2. At every reset, Windows 11 included, it clears QEMU's `AccelCPUState` event fields. A
   stale `window_registered` would otherwise keep QEMU from requesting an interrupt
   window that a reset has removed.
3. On exit 4 (and the other unhandled exits), it logs one more line: the vCPU, CS:RIP,
   CPL, CR0/CR3/CR4, EFER, the IDT base and limit, and `InterruptionPending`. If the
   fault is still seen, this line shows where it happens: firmware (RIP near 4 GiB, CR0.PG=0),
   OpenCore, or XNU (RIP `0xffffff80...`). It also shows whether an IDT existed.

Checks run: the patch applies with `git apply --check` to the pinned file plus the
four WHPX patches. That base was rebuilt in a scratch copy from `4571bc5`. It is
identical to the build tree's file, apart from line endings. The patched file compiles
without warnings or errors with the build's own `compile_commands.json` flags (`clang
-fsyntax-only`, MSYS2 CLANG64, `-Wall`). No binary was built and no VM was run.

Risk: low. Point 1 runs only on hosts without `WHvResetPartition`, and only at a reset,
when the guest state is thrown away anyway. Hyper-V might refuse one of the registers on
19045. The QEMU log would show that, and the T2 plan below checks for it.

### 3.2 Treat exit 4 as a guest reset (not proposed now)

KVM and TCG turn a triple fault into a guest reset. Done here, a triple fault would go
through the same incomplete reset that may have caused it. It would also hide the
fault from WSMac, which now restarts the runtime with a new partition. Reconsider this
once 3.1 has passed T2.

### 3.3 WSMac retry policy (in place, keep it)

- Setup: `Provisioner::recover_paused_setup_vm` (`src/wsm-runtime/src/provisioner.cpp`
  lines 349-368) restarts a paused setup VM with `reims-ctl stop --force` and `start` (a
  new partition), at most 6 times per setup run. With about 3 faults in 7 reboots and
  several reboots per install, 6 is enough on average. A long unlucky run can still
  use all 6.
- Normal use: L-220 (wsmacd restarts a paused runtime on a start request) and L-228
  (`wait_for_guest` posts `/api/vm/start` again while the state is "paused").
- The policy recovers from the fault but costs a whole boot (minutes during setup). It
  stays as the fallback after 3.1.

**Recommendation:** add 3.1 to the build in the owner's next reproducible QEMU build and
guest-test cycle: `QEMU-SOURCES.txt`, `QEMU_PATCHES` in `scripts/build-qemu-reims.sh`, a
new `qemu-manifest.json` hash. Keep 3.3 as it is.

## 4. Testing

No test without a VM is possible. The change is to Hyper-V partition state at a guest
reset, and only `WHvRunVirtualProcessor` on a real partition can show the effect. The
syntax check above is the only check without a VM.

### T2 plan (owner, this PC: Windows 10 19045, i5-8400)

The trigger is a warm reset after macOS has run, so count **guest reboots**, not cold
starts. A guest reboot is a `sudo shutdown -r now` in the guest, over `wsmac` or ssh. A
cold start is a new QEMU process.

1. **Baseline, current build (checks the hypothesis):** boot `wsmac-default` to the
   desktop, then make 10 guest reboots, each one after the desktop is up. Record which
   reboots end in `Unexpected VP exit code 4`, from the `<vm>\logs\qemu*.log` files and
   their dump sequence. Expected: 2 or more faults (rate about 0.2-0.43). If there are 0
   faults in 10, the probability at a rate of 0.3 is 0.7^10 = 2.8 %. The trigger
   hypothesis is then wrong. Stop and revisit 2.2 before you build the patch.
2. **Patched build:** build QEMU with `qemu-whpx-win10-reset-state.patch` added after
   `qemu-whpx-keep-vcpu0.patch`. Before the reboots, check the first QEMU log for
   `WHPX: Failed to set register`. If it is there, note which register Hyper-V refused on
   19045.
3. **Pass criterion:** 20 guest reboots with **0** exit 4, plus 10 cold starts with 0
   exit 4 (the cold-start check is for regressions). If the true rate were still 0.2,
   20 clean reboots would happen by chance with a probability of 0.8^20 = 1.2 %. If the rate
   were 0.43, the probability would be about 0.001 %. If you test cold starts only, as
   in the brief, compare at the owner's rate of 1 in 3 to 1 in 5: 15 clean cold starts
   are needed for under 5 % at 1 in 5 (0.8^15 = 3.5 %). Each cold start has fewer guest
   resets, so this test is weaker.
4. **One Sequoia install** on the patched build, `sequoia-t` from scratch. Pass: no
   "setup runtime stopped (paused)" line in `provision.log`.
5. **If any exit 4 remains:** the new diagnostic line gives the stage and the IDT state.
   Take it, and the dump sequence, to the next investigation. Do not add a second fix
   without it.
6. **Not on this PC:** a Windows 11 host has `WHvResetPartition`, so point 1 of the
   patch does not run there. The `AccelCPUState` reset still runs there. One boot plus
   three guest reboots on Windows 11 is enough as a regression check.
