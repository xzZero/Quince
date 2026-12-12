# P6 keyboard walk (UI-9 Step 2, owner, about 20 min)

Use the keyboard only. Do not touch the mouse or the touchpad. Orca is not part of beta.1 (0.1.x).
There is no input-injection tool on the host, so an agent cannot do this walk. The T1 checks
(`a11y_test.js`, `settings_keyboard_test.js`) already pass; this walk is the live pass.

## Script

1. Press `Super`, type "Quince", press Enter. The Manager opens with focus in a sensible place.
2. Library: press Tab through every control until focus leaves the page. Shift+Tab back. Note any control you skip or cannot see focus on.
3. If more than one macOS instance exists, check the runtime card line "Instance: <name>" is read as text and is not a Tab stop.
4. Tab to the Settings button and press Enter. Settings opens and focus moves into it.
5. Use the nav arrows (Up and Down, or Tab then Enter) to visit every page in the table below.
6. On each page change one control with the keyboard (Space or Enter on a switch or button, arrows on a select) and check the result shows.
7. Trigger the restart banner (Resources, change the memory value), Tab to it, dismiss it with its button.
8. Press Esc. You leave Settings and are back on the library.
9. Press `Ctrl+Q`. The Manager quits.

## Result table

Mark each cell: yes, no, or a short note.

| Page | Reachable by keyboard | Focus ring visible | Control changed | Result |
|---|---|---|---|---|
| Library | | | n/a | |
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
| Ctrl+Q quits | | | n/a | |

Notes become fixes before Z1, each with a failing JS test first.
