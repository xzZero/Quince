# KB: keyboard bindings in Settings (0.2.0-alpha.1)

Branch `feature/kb-keyboard-bindings`, from `release/0.1.0-beta.1` (992df52). Spec: post-alpha plan,
"Keyboard bindings in Settings (KB, 0.2.0-alpha.1)", with the owner's decisions of 2026-12-10.
KB-1 and KB-2 are done on the host (T1). KB-3 (T2) and the owner's T3 review are open.

## Design

- **Where the setting lives: `[keyboard]` in `%USERPROFILE%\.wsmacconfig`, one for all instances.**
  The plan says "per-instance `[keyboard]` section". The codebase has no per-instance place for
  `[section]` keys: `.wsmacconfig` is per user, and the per-instance settings (memory, cores,
  GPU) live in `vm.toml` through reims-ctl, which takes only its own keys. A per-instance file
  would need its own format, routes, and copies in export, import and clone. The keyboard
  settings describe the user's physical keyboard and habits, not the Mac, and only one macOS runs
  at a time. So the keys are `.wsmacconfig` keys, and they reuse the settable-key list, the
  route, the line-preserving writer and the Manager's config page code. Moving them to a
  per-instance file later only changes where they are read.
- **Mapping model** (`input_map.hpp`). `KeyboardMap` holds the preset (`windows-style` or
  `mac-style`), one override per key (left and right Ctrl, left and right Windows key, left and
  right Alt, Caps Lock; values `command`, `control`, `option`, `capsLock`, `escape`, `none`,
  `default`, as in macOS's own Modifier Keys panel) and the two switches. `windows-style` is
  `vk_to_qcode` unchanged; a test checks all 256 virtual keys. Right-hand keys send the
  right-hand Mac key.
- **Left and right keys.** Windows sends `VK_CONTROL` and `VK_MENU` for both sides. The
  compositor now resolves them with the extended-key bit (`VK_LCONTROL`/`VK_RCONTROL`,
  `VK_LMENU`/`VK_RMENU`). With `windows-style`, Right Ctrl now sends `meta_r` and Right Alt
  (AltGr) `alt_r`, as the existing `vk_to_qcode` table already said. Before, both sent the left
  key. macOS treats both sides alike for shortcuts and Option characters; KB-3 checks it.
- **No Command key.** `parse_wsmac_config` warns and uses the preset's keys when the overrides
  leave no key that sends Command. The Settings route parses the whole new file before it writes
  it and refuses such a change with 400.
- **`translateShortcuts`** (`KeyMapper`). When a Ctrl key that sends Control is held, a press of
  C, V, X, Z, A, S, F, W, T, N or Q sends Control up, Command down and the key. Its release sends
  the key up, Command up (unless a real Command key is held) and Control down again if Ctrl is
  still held. The mapper remembers which presses it translated, so other releases send nothing
  extra. AltGr (a fake Left Ctrl with Right Alt) is never translated, so AltGr+Q still types @.
  With `windows-style` Ctrl already sends Command, so the switch changes nothing there.
- **`captureSystemKeys`** (`system_keys.hpp`, hook in `compositor.cpp`). A `WH_KEYBOARD_LL` hook
  on the compositor's window thread. It exists only while the switch is on and an app window
  has keyboard focus. It is installed on `WM_SETFOCUS`, removed on `WM_KILLFOCUS` to a window
  that is not WSMac's, when the switch goes off, and when the window thread ends. The process
  ending also removes it. The pure decision `SystemKeyCapture::take` takes the Windows key, Win
  plus any key except L, Alt+Tab and Alt+Esc. It never takes a key while the foreground window is
  not the focused app window. It takes a release only when it took the press. Taken keys are
  posted to the focused window as normal key messages, so they follow the same key path. Win+L
  and Ctrl+Alt+Del are never taken. Alt+F4 still closes the window. Keys injected by other
  programs are passed on. Windows never sees a taken key, so `RootlessCompositor::key_down` adds
  the hook's held keys to `GetAsyncKeyState`; the runtime's held-key check uses it.
- **Applies without a restart.** wsmacd gives the mapping to the key path and the hook at start,
  from the Settings route after each saved `keyboard.*` key (`WsmdContext::apply_keyboard`), and
  when an app window gets focus (so a hand edit of the file applies too).
- **Setup and Recovery** (L-18, L-19) type through `ascii_to_qmp_key` and literal QEMU codes in
  the provisioner. They never read `[keyboard]`. A test pins that table and checks that
  `provisioner.cpp` and `qmp_unix.cpp` do not use the mapping.
- **Settings > Keyboard** (KB-2): a Layout picker, one picker per key with what the key sends
  now, the two switches, and a "Press a key" box with a status line ("macOS gets: Command + C").
- **mac-style turns Capture on** (L-603, owner decision 2026-12-11). Windows handles Win+letter
  hotkeys (Win+V, ...) before the window sees them, so in mac-style the Command shortcuts need
  `captureSystemKeys`. The Settings route, on a switch of `keyboard.preset` from another preset to
  `mac-style` with Capture off, sets `captureSystemKeys = true` in the same write and answers
  `capture_turned_on: true`; the page then shows "Send Windows shortcuts to macOS was turned on
  for the Mac layout." Only the switch does it, so the user can turn Capture off afterwards. Back
  to `windows-style` leaves Capture as it is (simple and predictable). A hand-edited file with
  mac-style and Capture off is left as it is.
  The box keeps keys from the page (Ctrl+F, Escape), but Tab leaves it. The page uses the
  existing row, switch, badge and group styles, so Fluent, Orchard, light and dark need no new
  CSS beyond the Orchard nav tile colour. Every control has a label, the result is a polite
  live region for Narrator, and there is no positive tabindex.

## Tests (T1)

Build: Release, `H:\Coding\WSMac-kb-build`, `cmake --build . --config Release -- -m:1` at below-normal
priority. `ctest -C Release`: **98 of 98 passed** (96 before KB plus `wsmac_system_keys_tests` and
`wsmac_manager_settings_keyboard_js_tests`).

Fail first: the tests were written against stubs (declarations that return nothing). Before the
implementation, `wsmac_config_tests`, `wsmac_input_map_tests` and `wsmac_system_keys_tests`
failed on their first KB check, `wsmac_wsmd_routes_tests` stopped on the missing
`keyboard.preset` value, and `settings_keyboard_test.js` failed on the missing page.

- `wsmac_input_map_tests`: presets (all 256 keys of `windows-style` equal `vk_to_qcode`;
  `mac-style`), overrides and names, the Command rule, translateShortcuts (each of the 11 keys,
  release order, AltGr, a held Command key, reset on focus loss, off, `windows-style`), and the
  fixed setup path (L-18, L-19).
- `wsmac_system_keys_tests` (new): the hook's decisions with no hook installed.
- `wsmac_config_tests`: `[keyboard]` parsing, warnings, the Command rule, settable keys.
- `wsmac_wsmd_routes_tests`: GET values and `keyboard_map`, POST applies at once, refusals
  (unknown key or value, no Command key) apply nothing and keep the file.
- `wsmac_manager_settings_keyboard_js_tests` (new): the page, the pickers, the switches, a
  refused change, the test box (translation, AltGr, Tab), the warnings, the markup for Narrator.
  `settings_nav_test` lists the new page.

## KB-3 T2 steps (per supported macOS: Tahoe, Sequoia, Sonoma)

Run them in VM lane 1 on an installed build, with a Mac app window (TextEdit, Terminal) focused.
Use Settings > Keyboard, and check that each change applies without a macOS restart.

1. **windows-style (default).** In TextEdit: Ctrl+C, Ctrl+V, Ctrl+Z copy, paste and undo.
   Ctrl+Tab switches apps (Command+Tab). Win+Left and Win+Right (Control+arrow) move between
   Spaces. Alt+E then E types é, and Alt+8 types •. Caps Lock types capitals and its light
   follows. Right Ctrl+C copies too (now `meta_r`).
2. **AltGr.** With a German or Croatian Windows layout, AltGr+Q types @ in both presets and with
   translateShortcuts on.
3. **mac-style.** Win+C, Win+V, Win+Z copy, paste and undo. Win+Tab is Command+Tab only with
   captureSystemKeys on (otherwise Windows takes it, see step 6). Ctrl+Left and Ctrl+Right move
   between Spaces. Ctrl+C in Terminal stops `sleep 100`. Option characters as in step 1.
4. **One override.** On mac-style, set Caps Lock to Escape: Caps Lock leaves insert mode in
   `vi`. Set Left Alt to Command and Left Windows key to Option: Alt+C copies. Then try to set
   Right Windows key to Nothing: Settings refuses it ("no Command key").
5. **translateShortcuts.** On mac-style with the switch on: Ctrl+C, Ctrl+V, Ctrl+Z, Ctrl+S,
   Ctrl+W, Ctrl+Q, Ctrl+T, Ctrl+N, Ctrl+F, Ctrl+A, Ctrl+X act as Command. Ctrl+Left still
   moves Spaces. Ctrl+C in Terminal copies (as Command+C) instead of stopping. Hold Ctrl, press C,
   then V: both act as Command. With the switch off: Ctrl+C is Control+C again.
6. **captureSystemKeys off (default).** Alt+Tab and Win+Tab switch Windows apps. The Windows key
   opens Start. Win+D shows the Windows desktop.
7. **captureSystemKeys on.** With a Mac app focused: Alt+Tab, Win+Tab, Win+D and the Windows key
   alone reach macOS, not Windows: in mac-style, Win+Tab is Command+Tab and switches Mac apps,
   and Win+D does not show the Windows desktop. Start does not open. **Win+L still locks Windows**, and
   after unlocking, no key is stuck in macOS (type a few letters). Ctrl+Alt+Del still opens the
   Windows security screen. Alt+F4 still closes the window. Click a Windows app: Alt+Tab and
   the Windows key work for Windows again at once (the hook is gone). Quit WSMac from the tray
   with the switch on: the Windows key and Alt+Tab work normally afterwards.
8. **Hand edit.** Change `[keyboard] preset` in `.wsmacconfig` with Notepad, then click a Mac
   app window: the new mapping applies without a restart.
9. **Setup and Recovery unchanged (L-18, L-19).** With mac-style, a Caps Lock override and both
   switches on, run a fresh setup of a test instance. Setup reaches Recovery (Command+R held),
   opens Recovery Terminal (Command+Shift+T) and types its script without dropped or changed
   characters, exactly as with the defaults.

### KB-3 T2 results: Tahoe (2026-12-10, lane 1)

Build `release/0.1.0-beta.1` d214c75 on the dev dist, `wsmac-default` (macOS 26.7.3). Evidence:
`H:\Coding\alpha-t2\b5-kb-t2\` (`kb-*.txt`, `SUMMARY.txt`). The agent's keys were real Windows
key events (SendInput) into a streamed Terminal running `cat > file`, read back over SSH, plus
`pbcopy`/`pbpaste`. Keys that Windows or the hook handle (the Windows key, Alt+Tab, Win+L,
Ctrl+Alt+Del) were pressed by the owner. Injected keys pass the captureSystemKeys hook by design,
so steps 6 and 7 are owner-only. Sequoia and Sonoma not run.

| Step | Result |
| --- | --- |
| 1 windows-style | PASS: Ctrl+V, Ctrl+A then Ctrl+C, Right Ctrl+V and Right Ctrl+A/C, Alt+E E (é), Alt+8 (•), Ctrl+Tab (Calculator came to the front). Caps Lock types capitals only when held about 0.4 s: macOS ignores a very short tap (a 40 ms tap typed lower case). The owner saw the Caps Lock light follow. Ctrl+Z not checked apart (same path as C and V). Win+Left/Right (Spaces): not observable, one Space. |
| 2 AltGr | FAIL against the text: with the German layout on the window, AltGr+Q typed œ (Option+Q of macOS's U.S. input source) in all four combinations (both presets, translateShortcuts on and off). It is never a shortcut, as designed; "@" needs a macOS input source that matches Windows' layout, or P6 N2 (L-602). |
| 3 mac-style | PASS: Alt+E E and Alt+8 as Option, Ctrl+V is Control+V (no paste), Ctrl+C stops `cat`. Win+V with captureSystemKeys off opened Windows' clipboard history instead of pasting (owner): Windows keeps its own Win+letter shortcuts (L-603). Ctrl+Left/Right: nothing visible (one Space). |
| 4 overrides | PASS: Caps Lock = Escape sends ESC (0x1B); Left Alt = Command and Left Windows key = Option: Alt+V pastes, Alt+A/C copies. Setting Right Windows key to Nothing was accepted, because Left Alt still sent Command; the refusal came when the last Command key went (Left Alt back to Option: 400 "this change leaves no Command key"). The step's text is corrected below. |
| 5 translateShortcuts | PASS: Ctrl+V pastes, Ctrl+A/Ctrl+C copies and `cat` keeps running, Ctrl held over two keys, Ctrl+N opens a Terminal window and Ctrl+W closes it. Off: Ctrl+C stops `cat` again. Ctrl+S, F, Q, T, X, Z not pressed one by one (T1). |
| 6 capture off | PASS (owner): Alt+Tab, the Windows key, Win+D and Win+Tab went to Windows. |
| 7 capture on | PASS (owner): Win+V pasted, Win+Tab switched Mac apps, the Windows key, Win+D and Alt+Tab stayed in macOS, **Win+L locked Windows**, typing after unlocking was normal, Ctrl+Alt+Del opened the security screen, Windows keys worked again after clicking a Windows app, Alt+F4 closed the window. The guest-side recording of this batch was lost (the Terminal running `cat` was closed); the owner's report is the evidence. Not run: the tray Quit with the switch on. |
| 8 hand edit | PASS: `preset = windows-style` written to the file; the mapping changed when focus came back to a Mac window from another window. Not when the Mac window already had focus (no new focus event), as designed. |
| 9 setup | NOT RUN (a fresh setup; out of scope for this run). |

`[keyboard]` was set back to the defaults afterwards.

Step 4's last sentence should read: "Then set Left Alt back to Option while Right Windows key is
Nothing: Settings refuses it (no Command key)."

## T3 (owner)

Settings > Keyboard in Fluent and Orchard, light and dark: layout, labels, keyboard-only use
(Tab through every control, change each picker with the arrow keys, toggle with Space), and
Narrator reading each picker's "Sends ..." text and the test box's result.

## Known limits

- The hook runs on the compositor's window thread. If that thread is busy for longer than
  Windows' hook timeout, Windows passes the key on (and may drop a hook that keeps timing out).
  The key then goes to Windows, as with the switch off.
- Whether Windows still locks on Win+L when the hook has taken the Windows key press is checked
  only in KB-3 step 7. The code never takes the L.
- The test box in the Manager shows keys that reach a WebView2 window. Keys that Windows keeps
  (the Windows key alone, Alt+Tab) do not reach it, because the hook only works for Mac app
  windows.
