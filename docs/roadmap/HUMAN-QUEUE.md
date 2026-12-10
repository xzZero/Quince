# Human queue

Items that need the owner. Entry template:

- **What:**
- **Why:**
- **Options:**
- **Recommendation:**
- **Date:**

## Open

- **What:** C0 (P2): decide how `wsmac` sessions may read and write the shared folder. Today macOS privacy protection (TCC) blocks every ssh session from the share and from the protected home folders (L-09). Agents changed no macOS setting.
- **Why:** The main `wsmac` use is running tools on files in `H:\WSMac-share`. On the T2 run (2026-12-08, macOS 26.7.3), `wsmac` started in `H:\WSMac-share\p2t2` lands in `/Volumes/WSMac-share/p2t2`, but `cat hello.txt` there gives `Operation not permitted`. Also blocked over ssh: `ls`/write in the share and `~/Windows` (the WebDAV mount), `~/Desktop`, `~/Documents`, `~/Downloads`, `~/Library/Mail`, `Messages`, `Safari`, `AddressBook`. `sudo` (root) is blocked the same way, and so are jobs started through `launchctl submit` in the system and the `gui/501` domain, so no workaround exists without a TCC grant. `~`, `/tmp` and a project in `~/devserver` work (E3 passed from there). macOS attributes ssh sessions to `/usr/libexec/sshd-keygen-wrapper`, which the Remote Login switch below grants Full Disk Access (Apple's design; not read from the guest's TCC log).
- **Options:**
  - (a) In the guest, turn on System Settings > General > Sharing > Remote Login (i) > "Allow full disk access for remote users" (macOS 13 and later). It gives Full Disk Access to ssh sessions. Effect: every ssh login to the guest can read all of the user's data. The guest sshd is reachable only from this PC (`127.0.0.1:2322` via QEMU) and only with WSMac's key. One switch, kept across reboots. An agent then re-runs the C0 probe.
  - (b) As (a), but WSMac turns it on for the user: `wsmac --enable-file-access` (C3) drives the Settings switch through WSMac's guest automation after an explicit consent prompt. Same effect as (a); breaks when Apple moves the switch; needs a later phase (P3/P4) to build and test.
  - (c) No grant. `wsmac` works in `~` and other unprotected folders; share files are reached only by macOS apps or by copying (`wsmac cat > ~/x < file`). The share workflow stays broken for ssh; document it.
  - (d) A configuration profile (PPPC) granting `SystemPolicyAllFiles` to `sshd-keygen-wrapper`: macOS honours that only from MDM, which WSMac does not have. Not viable.
- **Recommendation:** (a) now in the test VM, so the share checks can be re-run, and (b) as the product path with a clear consent text. (c) leaves the main use case broken.
- **Decision (owner, 2026-12-08):** "Turn it on by default, but have something like WSL settings." Implemented on `feature/settings-fda` (T1): setup asks for the switch once, right after macOS is ready (it can be skipped). Settings > Files and `wsmac --enable-file-access` open the Sharing pane and show the state. The user turns the switch on; WSMac never writes TCC.db and never clicks the switch (L-314). T2 is open.
- **Date:** 2026-12-08

- **What:** S2.7 iOS Simulator spike (P2 Tasks G1 and G2). Please do two things.
  1. **Download Xcode.** Sign in at https://developer.apple.com/download/all/ with your own Apple ID. Download the newest `Xcode_<version>.xip` that supports macOS 26.7.3 (Xcode 26.x). Save it to `H:\Downloads\xcode\`, a new folder that contains nothing else.
  2. **Answer one question.** May the spike accept the Xcode licence inside the WSMac **test** VM? It would accept it through `wsm-install.sh` (`xcodebuild -license accept`). Agents never accept licences without your yes.
- **Why:** The spike installs Xcode in the WSMac test VM. It then checks whether the iOS Simulator boots and renders with reims Metal. The result decides the shape of P7: Simulator integration, or iPhone USB passthrough.
  - The guest reports Metal 3 on the Intel UHD 630. The GTX 1050 Ti is refused by metal2vulkan (TD-52), so the spike tests the UHD 630, not the 1050 Ti the spec names.
  - Agents never handle Apple credentials (spec section 10). No Apple ID goes into the VM, because the iOS Simulator runtime downloads without one.
- **Options:**
  - (a) Download Xcode and allow the licence acceptance: the spike runs completely.
  - (b) Download Xcode but do not allow the licence: the spike stops after preflight, and you accept the licence yourself in the guest.
  - (c) Skip S2.7 for now: P7 stays undecided, and the rest of P2 is unaffected.
- **Recommendation:** (a). Xcode stays installed in the test VM afterwards, because P4 needs it. The spike takes about 1 day of agent time plus about 20 GB of downloads (Xcode and the iOS runtime). The VM has 100 GiB free.
- **Date:** 2026-12-06

- **What:** WSMac setup from `dist` (P0 Task B6 Step 3), then Steps 4-6.
- **Why:** The owner authorised agents to accept the WSMac setup licences on 2026-12-06, but the agent permission system denied the `/api/setup/begin` call that accepts them. An agent also could not copy the macOS installer out of WSM's storage (denied). Everything else is ready: `dist/WSMac-0.1.0-win64` is packaged; its runtime storage is already set to `H:\WSMac-runtime\WSMac-Runtime` (junctions for `vms`, `installers`, `cache\tmp`, as the storage picker makes them); WSM's VM is stopped and WSM's daemon still runs on 17421.
- **Options:** (a) Owner starts `H:\Coding\WSMac\dist\WSMac-0.1.0-win64\bin\WsmacManager.exe`, chooses Full compatibility, checks that Runtime storage shows `H:\WSMac-runtime\WSMac-Runtime`, and selects Install (this accepts Apple's macOS licence; download about 19.7 GB from Apple, about 75 min plus install). Keep WSM's VM stopped meanwhile: RAM allows only one VM (L-05). If setup stops at about 42% with `rvg_graphics_device_create`, pin the GPU (L-01) in a `cmd` window: `set REIMS_CTL_CONFIG_DIR=H:\Coding\WSMac\dist\WSMac-0.1.0-win64\runtime\config\reims-ctl`, `set XDG_DATA_HOME=H:\Coding\WSMac\dist\WSMac-0.1.0-win64\runtime`, `set XDG_CACHE_HOME=H:\Coding\WSMac\dist\WSMac-0.1.0-win64\cache`, then `H:\Coding\WSMac\dist\WSMac-0.1.0-win64\cache\cargo\bin\reims-ctl.exe set wsmac-default --gpu 2`, and select Try again. Never touch `wsm-default`. (b) Owner adds a permission rule so the agent may call `/api/setup/begin`, and the agent runs Step 3.
- **Recommendation:** (a), then tell the agent to continue with Steps 3 (Terminal and Calculator check), 4, 5 and 6. Do not re-run `packaging/build-release.ps1` while the junctions exist (L-13).
- **Date:** 2026-12-06

- **What:** Owner: review docs/LEGAL.md (T3 sign-off gates the alpha).
- **Why:** The P8.1 legal notice is a draft ("Status: draft, pending owner review"). The first alpha release needs your sign-off.
- **Options:** Approve as is, edit, or get a lawyer's review.
- **Recommendation:** Review before any alpha.
- **Date:** 2026-12-06

- **What:** Owner: decide how the alpha meets GPL/LGPL source duties for QEMU's firmware submodules and the MSYS2 DLLs (L-802).
- **Why:** The P8.2 source bundle holds QEMU, reims-vgpu, metal2vulkan, reims-util and all patches, but not the SeaBIOS/EDK2/iPXE submodule sources or the MSYS2 CLANG64 DLL sources (GLib, GTK 3, GnuTLS, GMP and others).
- **Options:** (a) Add the submodule archives and matching MSYS2 source packages to the bundle (MSYS2 versions must first be determined). (b) Ship a written offer for those parts. (c) Get legal advice.
- **Recommendation:** (a) for the submodules now; decide (a) or (b) for the MSYS2 DLLs before the alpha.
- **Date:** 2026-12-06

- **What:** Two visual checks of `wsmac --integrate` (P2 F2 Step 5, T3), once a WSMac build with `wsmac.exe` is installed. (1) Run `wsmac --integrate`, open Windows Terminal, and check that the dropdown shows "WSMac (macOS)" and that it opens a zsh prompt. (2) In VS Code, run "Remote-SSH: Connect to Host..." and choose `wsmac`; a remote window should open. Afterwards, `wsmac --integrate --remove` takes both out again.
- **Why:** Agents cannot see the Terminal dropdown or the VS Code window. The fragment, the ssh block and the relay are tested on temp copies only (L-216).
- **Options:** Check now, or with the other P2 checks in B4.
- **Recommendation:** With B4.
- **Date:** 2026-12-07

## Done

- **What:** Add nlohmann/json 3.12.0 (MIT, Copyright (c) 2013-2025 Niels Lohmann) to `THIRD_PARTY_NOTICES.md` (P8a).
- **Why:** P1 Task A2 vendors `vendor/nlohmann/json.hpp` with its licence in `vendor/nlohmann/LICENSE.MIT`. Agents in P1 do not edit `THIRD_PARTY_NOTICES.md` (owned by P8a, spec section 9).
- **Options:** Add the entry during P8a, or now on the P8a branch.
- **Recommendation:** Add it in P8a; copy the text from `vendor/nlohmann/LICENSE.MIT`.
- **Date:** 2026-12-06
- **Done:** P8a 2026-12-08, row added to `THIRD_PARTY_NOTICES.md`.

- **What:** Ship `wsmac.exe` (P2 A2) in the release: add it to the exe list in `packaging/build-release.ps1` and to the installer, and put `bin\` on the user PATH so `wsmac` works from any console (P8a).
- **Why:** P2 builds `build/dev/bin/Release/wsmac.exe` (name from `wsm::product::kUserCliExe`), but `packaging/` is owned by P8a, so P2 agents do not edit it. Without this, `dist/` and the installer do not contain the CLI.
- **Options:** Add it in P8a, or now on the P8a branch.
- **Recommendation:** Add it in P8a together with the PATH entry; the T2 steps of P2 (A2 Step 6, B4) can use the dev build until then.
- **Date:** 2026-12-06
- **Done:** P8a 2026-12-08 (`f5879b1`): staged by `build-release.ps1`; the installer adds `bin\` to the user PATH (L-809).

- **What:** Push upstream main to origin once: `git push origin upstream/main:refs/heads/main` from `H:\Coding\WSMac`.
- **Why:** Agents never push `main`. The P0 PR (Task B6) needs `main` on origin to equal `upstream/main`, and origin is empty. B2-B5 continue without it. B6 checks `git ls-remote origin main` before opening the PR.
- **Options:** Owner pushes now, or after reviewing the phase branch.
- **Recommendation:** Push now; it is a plain mirror of upstream 0.2.6 (`92e4b99`).
- **Date:** 2026-12-06
- **Outcome:** done 2026-12-06. Claude pushed it with owner approval; `origin/main` equals `upstream/main` `92e4b99`.
- **What:** T2 check of P6 U1 (TD-51, L-04) on a build of `phase/P6-ui-input`, with no setup done (a fresh data root on `H:`). (1) In the setup wizard, choose "Choose storage location…", create a new folder in the picker, select it, and press Install: setup must start without restarting WSMac. Then cancel setup. (2) Stop wsmacd (or end `wsmacd.exe` in Task Manager) and press Install once: the wizard must show "WSMac couldn't start setup. …", and Install must work again after wsmacd is back. (3) Optional: press Install twice quickly: one setup only.
- **Why:** The owner saw "Install does nothing" on WSM 0.2.5/0.2.6. U1 fixed three code paths that give that result (L-04), but agents had no VM and could not reproduce the original report, so the root cause on 0.2.5 is not confirmed.
- **Options:** Check now on the alpha build, or with the other P6 T2 checks in Z1.
- **Recommendation:** With the alpha build. If (1) still does nothing, start WsmacManager with `WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS=--remote-debugging-port=9222` and send the console from `http://127.0.0.1:9222/json`, plus `logs
untime.log`.
- **What:** T2 check of P6 U5 (L-117 Force quit button). In the VM run `tccutil reset AppleEvents`, open TextEdit with unsaved text, close its last window and deny the macOS prompt. The Manager must show "TextEdit didn't confirm it quit. It is still running." with Force quit and Dismiss. Force quit must first say "Unsaved changes in TextEdit will be lost."; Cancel goes back. Confirming ends TextEdit. Repeat and press Dismiss: TextEdit keeps running and the row goes.
- **Why:** U5 is tested on a fake page only (T1); the row's look and the real force quit need the VM.
- **Options:** Check with the U1 check, or in Z1.
- **Recommendation:** With the U1 check.
