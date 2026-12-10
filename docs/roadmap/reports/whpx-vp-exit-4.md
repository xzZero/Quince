# `WHPX: Unexpected VP exit code 4`: cause and proposed fix

Date: 2026-12-08. Tracks limitation L-224 (and L-220, L-228 for the recovery).
Research and code reading only: no VM was run for this report.

**Update (T2, 2026-12-09, section 6):** the trigger is confirmed (10 of 10 guest reboots fault on the
pinned build), but the patch does not fix it: 7 of 7 guest reboots still fault on the patched build. Its
diagnostic line places the fault in OVMF's SEC phase, in 64-bit mode with an IDT and no pending
interruption, so the stale-event mechanism in 2.2 is not the cause. Not re-pinned.

**Update (WX2, 2026-12-10, section 7):** root cause found and fixed in a local build. A warm reset did not
write the APIC base to Hyper-V, so after macOS (x2APIC) the firmware started in x2APIC mode against
QEMU's xAPIC-reset APIC, took nested #GPs and triple-faulted. The patch now writes the APIC base at a
reset; 22 guest reboots, 11 cold starts (`wsmac-default`) and 1 cold start plus 3 guest reboots
(`sonoma-t`) gave 0 exit 4. Publishing waits for two identical runner builds and a re-pin.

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

`packaging/patches/qemu-whpx-win10-reset-state.patch` (in the build since 2026-12-09:
`QEMU-SOURCES.txt`, `build-qemu-reims.sh` and `qemu-manifest.json` `patches`; not yet
pinned, see section 5). It applies after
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

## 5. Runner build (2026-12-09)

Branch `feature/whpx-reset-state`, commit `f5da0af`. No VM was run.

- **Review:** the patch applies cleanly (`git apply`) to a fresh
  checkout of `qemu-reims-vgpu` `4571bc5` in the build's order: the four WHPX patches, this
  one, then the VNC, display and USB patches. The fields it clears exist in
  `AccelCPUState` (`include/system/whpx-common.h`), `whpx_set_reg` logs a refused register
  and returns, and the reset path is `do_whpx_cpu_synchronize_post_reset` ->
  `whpx_set_registers(cpu, WHPX_LEVEL_RESET_STATE)`. No change was needed.
- **Wiring:** after `qemu-whpx-keep-vcpu0.patch` in `QEMU_PATCHES`
  (`scripts/build-qemu-reims.sh`), in `qemu-manifest.json` `patches` and in
  `QEMU-SOURCES.txt` "Applied". `Get-BundlePatchFiles` therefore puts it in the GPL source
  bundle; `packaging/tests/packaging-tests.ps1` checks that and passes, as do
  `qemu-gate-tests.ps1`, `reims_pins_check.ps1` and `fork_hygiene_check.ps1`.
- **Builds:** `qemu-build.yml` runs `48371154755` and `48378404009` (workflow_dispatch, one
  after the other: the workflow's concurrency group cancels a second run of the same event).
  Both succeeded and both logs show `applying qemu-whpx-win10-reset-state.patch to qemu`.
- **Reproducibility:** the two artifacts are bit-identical: every one of the 220 files, and
  their `SHA256SUMS`, match. The stripped `bin/qemu-system-x86_64.exe` is
  `f5aee6140646bbbf6c9768f5ff7f0f62ab378e548f557f6325aba23e7b817de1` in both (it holds the
  new `interruption pending` log string). The 174 other files that `qemu-manifest.json`
  `files` pins are unchanged from the current pin; only `qemu-system-x86_64.exe` differs.
- **Not re-pinned:** `stripped_sha256`, `files` and `source_runs` still name the current
  build (`45e34d4a...bddb8c`). `qemu-gate.ps1`, and so `build-release.ps1` and `release.yml`,
  refuse the new binary until the T2 plan above passes on run `48371154755`'s artifact and
  the owner re-pins `stripped_sha256` to `f5aee614...7817de1` with both runs in
  `source_runs`.

## 6. Guest T2 (2026-12-09)

Host: this PC (Windows 10 19045, i5-8400). Test bed: the dist `WSMac-0.1.0-win64`. The patched build is run
`48371154755`'s artifact: its `SHA256SUMS` checked, and it was laid out as `runtime\reims-ctl\qemu\current`
with the same 220 files as the pinned one. Afterwards the pinned build was put back, and the whole tree's
hashes match the ones from before (`45e34d4a...`). The patched build stays in `qemu\current.whpxf5ae`.
A guest reboot is `wsmac -e /usr/bin/sudo /sbin/shutdown -r now`. The harness then waits for the Dock and
another 45 s. Evidence: `H:\Coding\alpha-t2\whpx\` (`summary.txt`, `cycle.sh`, per-run results, QEMU logs).

| Step | Build | Instance | Guest reboots | Exit 4 |
| --- | --- | --- | --- | --- |
| 1. Baseline | `45e34d4a` (pinned) | `wsmac-default` (Tahoe 26.7.3, Intel GPU) | 10 | **10** |
| 2. Patched | `f5aee614` | `wsmac-default` | 5 (stopped early) | **5** |
| 2. Patched | `f5aee614` | `sonoma-t` (GTX 1050 Ti) | 2 | **2** |
| 2. Patched, cold starts | `f5aee614` | both | 9 new QEMU processes | 0 |

- **Baseline:** every guest reboot ended in `Unexpected VP exit code 4`. This is far above the 0.2-0.43
  rate in 2.1. The fault came at the reset that follows macOS: the reset dump with N > 0 and the exit-4
  line are within milliseconds of each other, in either order. WSMac's restart (L-220, L-228) then started a
  new QEMU, which reached the desktop after 222-318 s. The 3 warm resets inside each cold boot (N = 0, before
  macOS runs) never faulted, with either build. The trigger in 2.1 holds: a warm reset after macOS has run.
- **Patched build:** the first log has no `WHPX: Failed to set register`. Hyper-V on 19045 accepts all ten
  registers, and each cold boot runs the new code path 3 times. The fault did not change. Its diagnostic
  line was the same on all 5 `wsmac-default` reboots:
  `WHPX: vCPU 0 at 0038:00000000fffce2db CPL 0, CR0 80000033 CR3 0000000000800000 CR4 00000668 EFER 500, IDT 000000000081ef58/0fff, interruption pending 0`.
  `sonoma-t` gave the same line once and once with RIP `fffcea4f`. The criterion was 0 in 20, so the series
  stopped after the 5th fault. The Sequoia install (step 4) was not run: it cannot change the result, and it
  costs a 17 GB download and 1-2 h.
- **GPU:** `system_profiler SPDisplaysDataType` shows Metal 3 on both: "UHD Graphics 630" on `wsmac-default`
  (`--gpu 2`) and "GeForce GTX 1050 Ti" on `sonoma-t`.

**What the diagnostic line shows.** `OVMF_CODE.fd` is 0x37C000 bytes and ends at 4 GiB. RIP `fffce2db` is
0x31D25 below 4 GiB, in the SEC volume (file offset 0x34A2DB). CS 0x38, CR0.PG = 1 and EFER.LMA = 1 mean
OVMF's 64-bit SEC code is running, on its own page tables (CR3 0x800000). An IDT exists, in SEC's temporary
RAM (0x81EF58, limit 0xFFF). The instruction at RIP is `push 0` in a function that calls CPUID leaf 1.
At `fffcea4f`, the RIP follows an `out dx, al`. Neither instruction faults by itself, and Hyper-V reports
no pending interruption. So this is not the case 2.2 described (a stale event delivered before an IDT
exists). The faulting event or its cause is not visible in the line. Possible causes are an exception or NMI
whose delivery through SEC's IDT or stack fails, or state that macOS leaves and that QEMU's reset does not
restore (MSRs outside the list in 2.2, the APIC mode, MTRRs). All of these are unproven.

**Result: fail.** The pass criterion (0 exit 4 in 20 guest reboots) was not met, and the patch had no
measurable effect: 7 of 7 reboots faulted, against 10 of 10 before. Do not re-pin `stripped_sha256` to
`f5aee614...`. `qemu-manifest.json` still pins `45e34d4a...`, and PR #9 stays a draft. The patch's
diagnostic line did its job. As 4.5 says, the next step is an investigation and not a second fix.
Before any fix, the line should also log RSP, RFLAGS, CR2, the full `ExecutionState` and the IDT and stack
contents at the fault, or the run should compare QEMU's register state after a reset with a fresh start.
Until then, the WSMac restart policy (3.3) is the only mitigation: on this host, every guest reboot of an
installed macOS costs a runtime restart, about 4 min.

## 7. Root cause and fix (WX2, 2026-12-10)

Host: this PC (Windows 10 19045, i5-8400). Local QEMU builds only (no Actions run): MSYS2 CLANG64,
`scripts/build-qemu-reims.sh` on a fresh checkout of `reims-vgpu` `3731afd` / `qemu-reims-vgpu`
`4571bc5` with the WSMac patch set. Test bed and swap as in section 6 (`runtime\reims-ctl\qemu\current`,
pinned build kept as `current.pin45e3` and put back at the end). Evidence: `H:\Coding\alpha-t2\whpx2\`.

### 7.1 Diagnostic build

A local-only diagnostic (`WXD`, never in a shipped build) wrote, at every reset of vCPU 0, every
`WHV_REGISTER_NAME` Hyper-V returns, before and after QEMU's reset; it turned on exception exits for
vectors 0, 5-8, 10-14 and 16-19 after each reset (logged, then given back to the guest); and on exit 4
it wrote the registers, the IDT, GDT, stack, code and OVMF SEC's temporary RAM (0x800000-0x81FFFF).

One cold start and one guest reboot of `wsmac-default` gave:

- Reset registers: the only differences between the cold-start reset and the reset after macOS were
  the MTRRs and **`WHvX64RegisterApicBase`: `0xfee00900` at the cold start, `0xfee00d00` after the warm
  reset**: bit 10 (EXTD, x2APIC mode) still set. macOS had enabled x2APIC; the reset did not take it back.
- First exception after the warm reset (+8 ms): a #PF (error 2, write to a not-present page) at
  `fffce2db` (`push 0`) with RSP `0x801ff8`, CR2 `0x801ff0`. Then #PF and #DF, then the triple fault.
- SEC's temporary RAM: the stack had run down from 0x81F000 into SEC's page tables (CR3 `0x800000`,
  PD at `0x802000`, overwritten with return addresses). On it: 69 nested exception frames, every one
  #GP (vector 13, error 0) at `fffcc7c2`, which is `rdmsr` in OVMF's `AsmReadMsr64`. The saved RCX was
  `0x80F` in the first frame (x2APIC SVR) and `0x802` in the others (x2APIC APIC ID).

So: OVMF SEC reads `IA32_APIC_BASE` (Hyper-V answers it, no exit), sees x2APIC mode, and reads the
x2APIC MSR `0x80F` in `InitializeApicTimer`. On this host the APIC is QEMU's own (the diagnostic build
never saw the in-kernel APIC's `whpx_apic_put` at a reset), so the MSR exits to QEMU, whose APIC was
reset to xAPIC, and QEMU injects #GP. SEC's exception handler prints the APIC ID (`GetApicId`, MSR
`0x802`), which faults again, and so on until the stack overruns the page tables: #PF, #DF, triple
fault, exit 4. Both RIPs seen in section 6 are in that handler: `fffce2db` in `GetApicMode`'s CPUID
check and `fffcea4f` after the serial port write.

### 7.2 Why QEMU left the APIC base behind

`whpx_set_registers` wrote `WHvX64RegisterApicBase` only at `WHPX_LEVEL_FULL_STATE` (start-up and
state load), not at `WHPX_LEVEL_RESET_STATE`. With the userspace APIC, nothing else writes it at a
reset (`whpx_apic_put` belongs to the in-kernel APIC). On a cold start Hyper-V's value is already
xAPIC, so only a reset after an x2APIC guest is hit. Where `WHvResetPartition` exists (Windows 11),
it restores the vCPU registers to their initial values, which should include this one; not checked on
Windows 11. This also explains the earlier
counts: a reset before macOS ran (firmware, OpenCore, installer) never faulted; a reset after it
always did on the installed `wsmac-default`.

Not the cause: the stale event registers of section 2.2 (all zero at the fault), the debug registers,
the TSC, the CPU model.

### 7.3 Fix

`qemu-whpx-win10-reset-state.patch` now also changes the level check of that block from
`>= WHPX_LEVEL_FULL_STATE` to `>= WHPX_LEVEL_RESET_STATE`, so a reset writes QEMU's reset APIC base
(`0xfee00900` for vCPU 0) to Hyper-V. Hyper-V accepts the x2APIC-to-xAPIC write directly (no
`Failed to set register`): the diagnostic build showed `0xfee00d00` before and `0xfee00900` after the
reset. The other parts of the patch (event registers, `AccelCPUState`, the exit line) stay; they are
harmless and the exit line stays useful.

The MTRRs also survive a warm reset (Hyper-V keeps macOS's values, KVM's QEMU resets them). OVMF
programs them again in PEI, and no fault was seen with them; left as they are.

### 7.4 Test (local build, not the runner)

Build `whpx06`: the WSMac patch set with this patch, built locally (`build-qemu-reims.sh` with
`WORK`/`OUT` in a scratch folder, Rust 1.100.1, MSYS2 CLANG64 as installed, not the runner's lock).
Stripped `qemu-system-x86_64.exe` `10c7a8d77769f0f6f7a1cac0bee7585e2f900b3a4e569f2bab4844a8da5aa9cc`
(a local build: it is not the hash a runner build will give). Laid out as `qemu\current` with the same
220 files as the pinned build; kept as `qemu\current.whpx06`.

| Run | Instance | Count | Exit 4 |
| --- | --- | --- | --- |
| Guest reboots (`shutdown -r now`, then the Dock) | `wsmac-default` (Tahoe 26.7.3, UHD 630) | 22 (2 + 20, one QEMU process) | 0 |
| Cold starts (`wsmac --shutdown`, then a start) | `wsmac-default` | 11 (1 + 10) | 0 |
| Cold start, then guest reboots | `sonoma-t` (GTX 1050 Ti) | 1 + 3 | 0 |

- Every reboot came back (`kern.boottime` changed each time); desktop 53-245 s after the reboot command,
  without the runtime restart of L-220/L-228 (that restart alone cost 222-318 s per reboot before).
- GPU after the runs: `system_profiler SPDisplaysDataType` shows "UHD Graphics 630", Metal 3
  (`wsmac-default`) and "GeForce GTX 1050 Ti", Metal 3 (`sonoma-t`).
- Pinned build afterwards: `qemu\current` back to `45e34d4a...bddb8c`, all 220 files hash-identical to the
  list taken before the swap.
- A diagnostic build with the fix (`whpx05`) also showed the APIC base `0xfee00d00` before and `0xfee00900`
  after the reset. Its own exception exits (diagnostic only) left that one guest reboot without a desktop
  for 16 min, so the pass runs used the build without the diagnostic; that build has no such problem.

**Result: pass on this host, with a local build.** Not re-pinned: `qemu-manifest.json` still pins
`45e34d4a...`. To ship: two `qemu-build.yml` runner builds of this branch must give the same stripped hash,
then the owner re-pins `stripped_sha256`, `files` and `source_runs` (pin policy). That waits for the
Actions quota. A short guest T2 on the runner artifact (a few guest reboots) should confirm it, and a
Windows 11 check (one boot and three guest reboots) is still open (section 4, step 6).
