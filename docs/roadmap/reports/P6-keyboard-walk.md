# P6 keyboard walk (UI-9 Step 2, owner, about 20 min)

Use the keyboard only. Do not touch the mouse or the touchpad. Orca is not part of beta.1 (0.1.x).
There is no input-injection tool on the host, so an agent cannot do this walk. The T1 checks
(`a11y_test.js`, `settings_keyboard_test.js`) already pass; this walk is the live pass.

## Script

1. Press `Super`, type "Quince", press Enter. The Manager opens with focus in a sensible place.
2. Library: press Tab through every control until focus leaves the page. Shift+Tab back. Note any control you skip or cannot see focus on.
3. Under the library title, the line "macOS instance: <name>" names the instance (with several: "· Default" or "· Default is <name>" and the count). It is text, not a Tab stop. If more than one instance exists, the General runtime card line "Instance: <name>" is also text only.
3a. On an app tile press the menu key (or Shift+F10): the menu opens with focus on Open. Up and Down move, Tab closes it and moves on from the tile, Esc closes it and focus goes back to the tile.
3b. Tab to System Apps, press Enter: focus is in the dialog and Tab and Shift+Tab stay in it. On a system app you installed, open its menu (menu key): it works inside the dialog, and Esc closes only the menu. Esc again closes the dialog and focus is back on the System Apps tile.
4. Tab to the Settings button and press Enter. Settings opens and focus moves into it.
5. Use the nav arrows (Up and Down, or Tab then Enter) to visit every page in the table below.
6. On each page change one control with the keyboard (Space or Enter on a switch or button, arrows on a select) and check the result shows.
7. Trigger the restart banner (Resources, change the memory value), Tab to it, dismiss it with its button.
8. Ctrl+F, type a word, press Esc: the search clears and you stay in Settings. Press Esc again: you leave Settings and focus is on the Settings button.

## Result table

Mark each cell: yes, no, or a short note.

| Page | Reachable by keyboard | Focus ring visible | Control changed | Result |
|---|---|---|---|---|
| Library | | | n/a | |
| Tile menu (menu key, Tab, Esc) | | | n/a | |
| System Apps dialog (trap, Esc, focus back) | | | n/a | |
| General | | | | |
| Appearance | | | | |
| Keyboard | | | | |
| Network | | | | |
| Ports | | | | |
| Storage | | | | |
| Resources | | | | |
| SSH | | | | |
| Interop | | | | |
| Devices | | | | |
| macOS instances | | | | |
| Developer | | | | |
| About | | | | |
| Restart banner (dismiss) | | | n/a | |
| Esc leaves Settings | | | n/a | |

Notes become fixes before Z1, each with a failing JS test first.

## Browser walk (agent, 2026-12-12)

Chromium (Claude browser pane) against a throwaway mock of quinced serving `src/wsm-manager`; keys sent as real key presses. Not WebKitGTK and not GNOME: the table above stays the owner's.

- Library Tab order: Install app, Quit Quince, Settings, app tiles, System Apps, suggestions, Add app; then it wraps. Ring visible on each.
- Tile menu: Shift+F10 opens it with focus on Open; Down moves; Esc closes it with focus on the tile. Before the fix, Shift+F10 opened nothing in this browser.
- System Apps: Enter opens it with focus on Close; Shift+Tab from Close wraps to the last tile (trapped); the menu of a registered system app opens inside the dialog; Esc closes the menu only, then the dialog; focus returns to the System Apps tile.
- Settings: Enter on the gear focuses the page heading; Tab order is page controls, Back, search, nav links. Every page opened from its nav link; every control reached showed the 2 px ring. Esc in a filled search clears it; Esc again leaves with focus on the gear.
- Not walked: the restart banner (the mock has no resources), Remove on a tile (the mock keeps the list), Narrator/Orca.
