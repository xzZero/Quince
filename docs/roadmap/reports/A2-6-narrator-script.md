# A2-6 Narrator pass (owner script)

Post-alpha plan task A2-6. The automated checks (`tests/js/a11y_test.js` in CTest, and the
headless Edge walk in `H:\Coding\alpha-t2\orchard2\harness\a11y-walk.js`) cover tab order,
focus rings, roles and names in both styles. Only a person can confirm what Narrator says. This
script takes about 15 minutes. You need a WSMac Manager built from `feature/a2-orchard-leftovers`
or later, with macOS installed. macOS may be running or shut down.

Run it once with the Fluent style, then once with the Orchard style (step 9 switches the style).
Use the keyboard only. Write pass or fail per step, with what Narrator said when it was wrong.

Narrator keys: Ctrl+Win+Enter starts and stops Narrator. Caps Lock+Ctrl+Up arrow moves to the
parent item. Ctrl stops speech.

| # | Do | Narrator should say (wording may vary a little) |
| --- | --- | --- |
| 1 | Open the WSMac Manager. Press Ctrl+Win+Enter to start Narrator. | "WSMac, window". Then the "Install app" button. |
| 2 | Press Tab until focus is on an app tile. Then press Tab once more. | Each tile's app name, then "button". It also says "Open" for a running app. It must not say a single letter before the name (for example "E Editor"). |
| 3 | On an app tile, press Shift+F10. Press Down arrow, then Esc. | "Open, menu item", then "Uninstall, menu item". After Esc, focus is back in the library. |
| 4 | Tab to the Settings button (the gear) and press Enter. | "Settings, button" first. Then the General page heading: "General, heading level 2". |
| 5 | Tab to "Start with Windows" and press Space twice. | "Start with Windows, switch, off" (or "on"). Each Space says the new state. |
| 6 | Press Shift+Tab until you reach the page links on the left. Press Down arrow to "Resources" and press Enter. | Each link, for example "Network, link". The selected one says "current page". |
| 7 | Tab to "Memory". Press Up arrow once, then Down arrow once. | "Memory, spin button, 8" (your value), then the new value after each arrow. The Save buttons become available after the first arrow. In Orchard, the small up/down arrows beside the box are not read as separate items. |
| 8 | Open Network. Type `99999` in "Ports not to forward" and press Tab. | The error is read: "99999 is not a port. Use 1 to 65535." Fix the box (clear it) before you go on. |
| 9 | Open Appearance. Tab to "Style", press Alt+Down arrow, choose the other style, press Enter. | "Style, combo box, Fluent" (or Orchard). The look changes at once. The page heading keeps focus or the Style box keeps focus. |
| 10 | Open Developer. Tab to "Repair". Then press Esc. | "Repair, link". In Orchard the chevron after "Repair" is not read. Esc goes back to the library and Narrator reads the library. |

Also note, in either style: any control that Narrator reads without a name, any control that
focus skips or reaches twice, and any focus you cannot see. Record the results in STATUS P6
(row A2-6) or send them to the coordinator. Stop Narrator with Ctrl+Win+Enter.
