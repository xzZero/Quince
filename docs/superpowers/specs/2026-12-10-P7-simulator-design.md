# P7 iOS Simulator path — design note for P7-S1 and P7-A

**Date:** 2026-12-10. **Branch:** `feature/p7-s1-prep` (from `release/0.1.0-alpha.2`).
**Tier:** host-only prep (T1). No VM and no build were used for this note. Plan:
`docs/superpowers/plans/2026-12-10-post-alpha.md` section 4.6 (on `docs/post-alpha-plan`).

## Intent

P7 (0.2.0-alpha.1) is the Simulator path only: the owner has an Apple ID and no iPhone. The AC is
"a sample app runs in the iOS Simulator from Xcode in WSMac, driven from `wsmac`". P7-S1 is the
time-boxed spike (2 days, T2, lane 1) that decides whether P7-A goes ahead. This note prepares it:
what Apple says about Intel hosts, what the GPU must do, the budget, the helper commands, the
stream design and the T2 plan.

## Facts this note relies on

- Guest: macOS 26.7.3, x86_64, QEMU + WHPX, reims-vgpu (`P3-nvidia-build.md`). The guest reports
  "UHD Graphics 630, Metal 3" on the shipped QEMU. The GTX 1050 Ti reports "Metal 3" only on the
  unshipped `current.nvtest` build with `metal2vulkan-pascal.patch` (TD-52, M3.6-F).
- Xcode archives in `H:\WSMac-share`: `Xcode_26.6_Universal.xip` (first choice, 2 965 708 631
  bytes) and `Xcode_26.5_Universal.xip` (next, 2 962 751 016 bytes). `Xcode_27.2.xip` and
  `Xcode_27.3_Release_Candidate.xip` are not usable (see verdict); P4's `wsm-install.sh` refuses an
  Xcode without x86_64 code before copying it (L-402, branch `feature/beta1-p4p5-host`).
- The iOS runtime is not in the .xip. It is fetched in the guest with
  `xcodebuild -downloadPlatform iOS`.
- Host (read 2026-12-10): 15.85 GB physical RAM; `H:` has 112 GB free.
- Upstream already handles Simulator windows: `WindowStreamer::tune_simulators()` runs
  `wsm-sim-tune.sh` when a `com.apple.iphonesimulator` window appears (Reduce Motion and
  Transparency, background analysis daemons off, no device bezel). Its comment says "there is no
  GPU behind it"; which GPU setup upstream measured is not recorded.
- `docs/PERFORMANCE.md` (upstream figures): iOS Simulator needs at least 16 GB host RAM and at
  least 8 GB for macOS; 6 or more vCPUs recommended.

## 1. Feasibility on x86_64 for the Xcode 26.x line

**Verdict: supported by Apple on Intel hosts for the whole Xcode 26 line, through the universal
runtime variant. Not yet shown in a VM: the GPU path (section 2) is the open risk, and only the
T2 spike can close it. Xcode 27 is out.**

What Apple says (sources at the end):

| # | Apple statement | Source |
| --- | --- | --- |
| A1 | "By default, Xcode downloads a variant based on your Mac computer's architecture and whether you use Rosetta run destinations. Xcode downloads a universal variant for Intel-based Mac computers and when you use Rosetta run destinations. Otherwise, Xcode downloads an Apple silicon variant to save disk space." | S1 |
| A2 | "To download the universal variant that works on both Apple silicon and Intel-based Mac computers, use the -architectureVariant option: `xcodebuild -downloadPlatform iOS -architectureVariant universal`" | S1 |
| A3 | Syntax: `xcodebuild -downloadPlatform <iOS\|watchOS\|tvOS\|visionOS> [-exportPath <destinationpath> -buildVersion <osversion> -architectureVariant <universal\|arm64>]`; offline: `xcodebuild -runFirstLaunch`, then `xcodebuild -importPlatform <simruntime.dmg>` | S1 |
| A4 | Xcode 26.1, fixed issue: "In the Components settings, the Add Platforms view may have two identical items that appear with different sizes. The larger one has Intel support. (160642378)" | S2 |
| A5 | Xcode 26.5 and 26.6: macOS Tahoe 26.2 to 26.x; SDK iOS 26.5; Simulator "iOS 15 or later". | S3 |
| A6 | Xcode 27: "Xcode 27 will only install and run on Apple silicon Macs." (162138432) | S4 |
| A7 | "Developing for visionOS requires a Mac with Apple silicon." | S1, S3 |

Reading: on the Xcode 26 line, Simulator runtimes exist in two variants; the universal one carries
Intel (x86_64) support and is the default on an Intel Mac (A1, A4). Xcode 26.5/26.6 run on our
guest's macOS 26.7.3 (A5). Xcode 27.x cannot run at all (A6), so the 27.x archives are not a
fallback. visionOS is excluded (A7); P7 does not need it.

The iOS Simulator runs simulated apps as native macOS processes against the runtime's frameworks;
it does not need Hypervisor.framework, so nested virtualisation is not a requirement. (Widely
known Simulator architecture; no Apple page found that states it, so the spike confirms it.)

Unknowns (do not guess; the spike records each):

| # | Unknown | How P7-S1 settles it |
| --- | --- | --- |
| U1 | Whether CoreSimulator boots and draws through reims-vgpu's Metal (metal2vulkan). No Apple or reims source covers it. | T2 steps 4 to 6, on the UHD 630, then the GTX 1050 Ti |
| U2 | Whether the Xcode 26 Simulator still falls back to software rendering without usable Metal. Apple stated a software OpenGL fallback in Xcode 11 (S5); nothing newer was found. | Only if U1 fails: record the error text and the Simulator log |
| U3 | Size of the iOS 26.5 universal runtime. Apple says only that it is the larger one (A4). | `xcrun simctl runtime list -v`, `du` |
| U4 | Whether `-downloadPlatform` asks for an Apple Account. Apple's page (S1) mentions none; P2's plan assumed none. | If it asks: stop, owner step O2 |
| U5 | Whether the x86_64 runtime needs CPU features that WSMac's QEMU CPU model hides. | `sysctl machdep.cpu.features machdep.cpu.leaf7_features` beside any launch crash |
| U6 | Whether an older runtime (for example iOS 18.x, universal by default before Xcode 26) is a usable fallback if 26.5 fails. Only third-party reports say Xcode 26.0.1's own error suggests "a simulator prior to iOS 26". | Step 3b, only if 26.5 fails |

## 2. Metal and GPU needs against reims-vgpu

- Apple (S5, Xcode 11): Simulator uses the host GPU through Metal for the simulated device's Metal
  code and "for compositing by Simulator's virtual frame buffer"; with several GPUs, File > GPU
  Selection picks one; a GPU that goes away shuts its simulators down.
- In WSMac the "host Mac GPU" is the guest's reims-vgpu Metal device, which metal2vulkan maps to
  the Windows GPU. So the Simulator needs, from reims: a default `MTLDevice`, IOSurface-backed
  textures shared between processes (the simulated device renders in its own processes, Simulator.app
  composites), and enough of Metal 3 for iOS's own UI (SpringBoard, UIKit, Core Animation).
  Whether metal2vulkan covers that is unknown (U1); the steps below test it directly.
- GPU order for the spike: the UHD 630 first (shipped QEMU, the default), then the GTX 1050 Ti
  (only on the unshipped `current.nvtest` build; owner step O5). Each GPU gets the same steps.
- Load: `wsm-sim-tune.sh` already turns off Liquid Glass blurs and background analysis. No other
  GPU tuning is planned before measurements exist.

## 3. Disk and RAM budget

**Disk (guest; default disk 128 GB; host `H:` 112 GB free).** Measured values replace these in
the report.

| Item | Size | Basis |
| --- | --- | --- |
| `Xcode_26.6_Universal.xip` | 2.97 GB on the host share | file size |
| Unpacking | about 3x the archive free while `xip --expand` runs (about 9 GB, temporary) | `wsm-install.sh` comment |
| Installed Xcode | "10+ GB" | L-402 text; not measured for 26.6 |
| iOS 26.5 runtime, universal | unknown (U3); larger than the arm64 variant | A4 |
| One device's data | grows with use | measure `~/Library/Developer/CoreSimulator/Devices/<udid>` |

Working margin: at least 40 GB free in the guest before step 1. This is a margin, not a measured
figure. If less is free, grow the disk first (`wsmac --resize-disk`).

**RAM.** Lane 1 runs the guest with 5 GB. Upstream's figure is at least 8 GB for macOS with the
Simulator (PERFORMANCE.md). The host has 15.85 GB, just under upstream's 16 GB host figure.
Settings allow the guest up to the host RAM minus 4 GB (about 11 GB). Plan:

1. Run the spike at 5 GB, as the plan asks, and record `memory_pressure`, `sysctl vm.swapusage`
   and the Simulator processes' memory (`top -l 1 -o mem -n 10`) after boot and with the app open.
2. If 5 GB swaps hard or the device fails to boot, repeat once at 8 GB (owner step O3: lane 1 then
   needs the whole host, so no lane-2 VM at the same time). Record both.

## 4. `wsmac-sim`: helper commands and the guest command path

Guest script: `src/wsm-guest/agent/wsmac-sim.sh` (drafted on this branch, unbuilt, T1-tested by
`tests/wsmac-sim-tests.sh`). It wraps `xcrun simctl` and `xcodebuild`; arguments go through as
single words, never through a shell.

| Command | Does |
| --- | --- |
| `wsmac-sim check` | Xcode selected (not only the Command Line Tools), guest is x86_64, `xcodebuild -version`, installed runtimes |
| `wsmac-sim get-runtime [<build>]` | `xcodebuild -downloadPlatform iOS -architectureVariant universal [-buildVersion <build>]` |
| `wsmac-sim runtimes` / `devices` / `types` | `simctl list runtimes` / `list devices available` / `list devicetypes` |
| `wsmac-sim create <name> <device type> [<runtime>]` | `simctl create`; prints the UDID |
| `wsmac-sim boot <device>` | `simctl bootstatus <device> -b` (boots if needed, waits until ready), then `open -a Simulator` |
| `wsmac-sim install <device> <path.app>` | `simctl install`; only an existing `.app` folder |
| `wsmac-sim launch <device> <bundle id> [args]` | `simctl launch` |
| `wsmac-sim screenshot <device> <file.png>` | `simctl io <device> screenshot` |
| `wsmac-sim shutdown <device\|all>`, `delete <device>` | `simctl shutdown` / `delete`; `delete all` is refused |

Exit codes: 2 usage, 3 a prerequisite is missing (no Xcode, not x86_64), otherwise the tool's.

`get-runtime` passes `-architectureVariant universal` explicitly. On an Intel Mac that is already
the default (A1); being explicit means a wrong guess about the guest never fetches an arm64-only
runtime. P4's `wsm-install.sh` (`WSM_XCODE_IOS=1`) runs `-downloadPlatform iOS` without the
option; recommend adding it there too when P4 is next touched (not changed here: other branch).

**How it rides the guest command path.** `wsmac <command>` runs `/bin/zsh -l -c '<command>'` over
WSMac's ssh session (`remote_command.cpp`); the login shell's `path_helper` reads
`/etc/paths.d/wsmac`, so `/usr/local/wsmac/bin` is on `PATH` (P2 C2).

- **P7-S1 (no install, no build):** pipe the script in. `wsmac` forwards stdin (P2 conformance,
  `echo x | wsmac cat`):

  ```bat
  type src\wsm-guest\agent\wsmac-sim.sh | wsmac sh -s -- check
  type src\wsm-guest\agent\wsmac-sim.sh | wsmac sh -s -- boot spike
  ```

- **P7-A:** install it as `/usr/local/wsmac/bin/wsmac-sim` the way `wsmacpath` is installed: a
  `wsmac_payload_sim` function in `guest_setup_stdin` (`guest_setup.cpp`, `GuestSetupFiles`), one
  `install_payload` line in `wsmac-guest-setup.sh`, and the guest-setup tests updated. Then
  `wsmac wsmac-sim boot spike`. No new host verb: `wsmac --sim ...` would only repeat
  `wsmac wsmac-sim ...`.

## 5. Screen and stream

- **A. Stream Simulator.app's window (chosen).** It is a normal macOS window, so the existing
  WindowStreamer path streams it like any app, and already tunes it (`tune_simulators`, no bezel).
  Mouse clicks become touches inside Simulator; Simulator's hardware-keyboard mode takes typed
  keys. Nothing new to build for S1; P7-A tunes frame rate with P5's harness (`wsmac-bench idle
  --window com.apple.iphonesimulator`, `frames`, `keys`, on branch `feature/beta1-p4p5-host`).
- **B. Headless frames from `simctl io` (diagnostics only).** `wsmac-sim screenshot` gives a PNG
  without the window (works when the stream is broken, and for reports). Polling it as a video
  source has no input path and costs CPU; not a product option.
- **C. A host-side device window with injected touches (rejected).** It would need a touch
  injection API. `simctl` has none (to confirm in T2 with `xcrun simctl help io`); third-party
  tools such as idb would be a new dependency.

## 6. T2 test plan (P7-S1, lane 1, time box 2 days)

Preconditions: lane 1 free; no build running; a test instance with P4-X1 merged
(`wsmac --xcode-install`); an offline snapshot of the instance first (P4 V1), restored at the end.
Agents never type Apple credentials; any sign-in screen stops the run (O2).

1. **Xcode.** `wsmac --xcode-install H:\WSMac-share\Xcode_26.6_Universal.xip --accept-license`
   (owner consent O1). If refused or broken, the same with `Xcode_26.5_Universal.xip`. Record the
   time, the installed size (`du -sh /Applications/Xcode.app`) and `xcodebuild -version`.
2. **Check.** `wsmac-sim check`. Pass: exit 0, `arch=x86_64`, an `Xcode.app` path.
3. **Runtime.** `wsmac-sim get-runtime`. Record the time, the size, and
   `xcrun simctl runtime list -v` (forum reports say it lists each runtime's architectures; if it
   does, x86_64 must be among them). A sign-in prompt: stop, O2.
   - 3b, only if the 26.5 runtime fails to boot in step 4: one older runtime
     (`wsmac-sim get-runtime <build>`, for example an iOS 18.x build) and step 4 again (U6).
4. **Boot.** `wsmac-sim types`, then `wsmac-sim create spike "<an iPhone type from the list>"` and
   `wsmac-sim boot spike` (allow 20 min for the first boot). Record the boot time, the Simulator
   window in the WSMac stream, and the `.wsm-tuned` marker. Pass: the Home screen draws.
5. **Render and input.** `wsmac-sim launch spike com.apple.mobilesafari`, then
   `wsmac xcrun simctl openurl spike https://example.com`. Click an icon and type into Safari's
   address field through the stream. `wsmac-sim screenshot spike /tmp/spike.png` and copy it to
   `docs/roadmap/reports/assets/P7-home.png`. Pass: page drawn, click and keys arrive.
6. **Measure.** Frame rate with `wsmac-bench frames` / `idle --window com.apple.iphonesimulator`
   if P5 H1 is merged, else the stream diagnostics; CPU with `top -l 2 -n 5`; memory as in
   section 3. GPU in use: `system_profiler SPDisplaysDataType`, Simulator > File > GPU Selection.
7. **Sample app (P7-A preview, if time is left).** Build P4-A1's `tests/fixtures/ios-sample` with
   `xcodebuild -destination 'platform=iOS Simulator,name=spike' CODE_SIGNING_ALLOWED=NO
   -derivedDataPath /tmp/dd`, then `wsmac-sim install spike /tmp/dd/Build/Products/Debug-iphonesimulator/WSMacSample.app`
   and `wsmac-sim launch spike <its bundle id>`.
8. **Second GPU.** Steps 4 to 6 on the GTX 1050 Ti (`current.nvtest`, O5), then restore the
   shipped QEMU and the Intel GPU as in `P3-nvidia-build.md`.
9. **RAM.** If step 4 or 5 failed or swapped at 5 GB: steps 4 to 6 once at 8 GB (O3).
10. **Report.** `docs/roadmap/reports/P7-spike.md`: verdict "works / boots but no render / does
    not boot" per GPU, the measurements, screenshots, U1 to U6 answered, and the blockers list if
    it fails (then P7 stops and the owner decides). `wsmac-sim delete spike`; keep Xcode and the
    runtime for P7-A; restore the snapshot only if the owner asks.

Fail fast: if step 4 fails on both GPUs and at 8 GB, write the blockers (Simulator log from
`~/Library/Logs/CoreSimulator/`, `log show --last 10m --predicate 'process CONTAINS "Simulator"'`,
`qemu.log` reims lines) and stop.

## 7. Owner steps

- **O1** Licence consent for `--accept-license` on the test instance (P4 decision Q-P4-2 covers
  the Manager's drop-in; confirm it also covers this run).
- **O2** Apple ID: only if `-downloadPlatform` or Xcode asks for a sign-in. The owner signs in
  himself in the VM window; agents stop and never see or type credentials.
- **O3** Allow the guest 8 GB for step 9 (whole host, no lane 2 meanwhile).
- **O4** Optional: the same sample app and Simulator on a real MacBook as a frame-rate reference
  (T3, not a gate).
- **O5** Allow one run on the unshipped `current.nvtest` QEMU build for the GTX 1050 Ti.

## 8. Not in this note

- No host C++ change: the guest-setup install of `wsmac-sim` is P7-A work (section 4).
- No iPhone USB path (P7-B), no visionOS, no Xcode 27.

## Sources (read 2026-12-10)

- S1 Apple, "Downloading and installing additional Xcode components":
  https://developer.apple.com/documentation/xcode/downloading-and-installing-additional-xcode-components
- S2 Apple, Xcode 26.1 Release Notes:
  https://developer.apple.com/documentation/xcode-release-notes/xcode-26_1-release-notes
- S3 Apple, Xcode system requirements: https://developer.apple.com/xcode/system-requirements/
- S4 Apple, Xcode 27 Release Notes:
  https://developer.apple.com/documentation/xcode-release-notes/xcode-27-release-notes
- S5 Apple, Xcode 11 Release Notes (Simulator and Metal):
  https://developer.apple.com/documentation/xcode-release-notes/xcode-11-release-notes
- Third party, not relied on for the verdict: Apple Developer Forums thread 812146 (`-buildVersion`
  needs `-architectureVariant` on Xcode 26.2), https://developer.apple.com/forums/thread/812146
