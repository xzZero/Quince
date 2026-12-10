# UI settings redesign: Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Status (2026-12-08):** the owner chose **option A (Fluent)**; B "Orchard" comes later as a
theme (Task UI-B). Work runs on `feature/ui-plan` (not `feature/ui-settings`) in
`H:\Coding\WSMac-ui`. Configure with `-DWSM_WEBVIEW2_DIR=H:/Coding/WSMac/third_party/webview2`
(the SDK lives in the main checkout); build with `-- -m:1`.

- **Done:** UI-1 (`51e73cd`); UI-2 to UI-7 and the UI-9 contrast test (T1); UI-8 needs nothing
  for option A (Mica on Windows 11 stays optional). Full ctest after the merge: 66 of 66 pass.
- **Left:**
  - UI-9 Steps 2 to 4 and UI-10: T2/T3 on the owner's PC when the VM is free.
  - UI-11 STATUS rows. `docs/settings.md` is already updated.
  - UI-B Orchard theme: done T1 on `feature/ui-orchard-theme` (2026-12-09); T3 owner review of
    the screenshots in `H:\Coding\alpha-t2\orchard\` and of the page glyphs.
- **Merged** `origin/feature/dynamic-resources` up to `dba1b87` (backend D1, D2, R1, M1 to M4, J1, C1).
  Storage and Resources use its final "API for the UI":
  - Delete old copy only after `proven`, with `old_copy_bytes`.
  - Disk use and the 80 % warning from `used_bytes`, `used_source` and `nearly_full`; a
    `grow_failed` notice.
  - The disk cap is editable as `resources.maxDiskSize` through the `.wsmacconfig` POST. This
    closes the earlier contract gap.
  - Their plan Task U1 is covered here.
  - Job progress and Cancel (`POST /api/jobs/cancel`); a cancelled move is shown as "Cancelled.",
    not as an error.
  - Disk "restart" follows the disk route's `running`.
  - Resources: the Manager no longer restarts macOS itself; a failed restart shows wsmacd's
    error, which says whether `restored` holds.
- **Added** `POST /api/settings/wsmacconfig/open` and the Developer "Open file" button.

**Goal:** Settings becomes a WSL-Settings-style view with a left navigation and one page per area
(General, Appearance, Network, Ports, Storage, Resources, Interop, Devices, macOS instances,
Developer, About), save-on-change controls with inline validation and "applies" badges, a
restart banner, a theme setting (light, dark, follow Windows, accent), and the chosen visual style
on Settings and the app library.

**Architecture:** Plain HTML, CSS and JS in `src/wsm-manager/` (no framework, no build step, no new
fonts or libraries). Settings moves from the drawer (`aside#settings`) to a full view in the same
window, switched by `location.hash` (`#settings/<page>`). Every existing control keeps its `id`
so `app.js` handlers and the existing JS tests keep working. One new wsmacd route,
`/api/settings/theme`, stored like `ui-scale`. All other settings use the routes that exist on
`efa53ca`.

**Tech Stack:** plain JS/CSS, WebView2, C++20 for the one route, nlohmann/json, node for JS tests
on `tests/js/fake_dom.js` (no npm).

**Spec:** [../specs/2026-12-08-ui-settings-design.md](../specs/2026-12-08-ui-settings-design.md)
(IA section 3, behaviour section 4, `.wsmacconfig` sync section 5). Style:
`docs/ui-options/option-<X>.md` for the chosen X.

**Baseline:** `origin/feature/settings-fda` `efa53ca`. Names read there: `app.js` (`api`,
`apiJob`, `setSettings`, `restartRuntime`, `refreshResources`, `refreshGpu`, `refreshUpdate`,
`refreshUiScale`, `refreshIdleShutdown`, `refreshShareDrives`, `refreshWsmacConfig`,
`saveConfig`, `refreshFileAccess`, `refreshAutoStart`, `refreshClipboard`, `refreshUsbDevices`,
`toast`, `renderApps`, `checkUnconfirmedQuits`), `wsmd_routes.cpp` (`/api/settings/ui-scale`
writes `runtime\config\ui-scale`; `/api/settings/wsmacconfig` with `kWsmacSettableKeys`;
`/api/forwards`; `/api/instances`; `/api/versions`; `/api/settings/resources` returns
`restart_needed`), `product.hpp` (`kUpdaterEnabled = false`), tests `tests/js/settings_test.js`,
`quit_notice_test.js` and their registration in `tests/CMakeLists.txt`. Locate code by symbol.

## Global Constraints

- Branch `feature/ui-settings`, from `origin/feature/ui-plan` (this plan) merged with the latest
  `origin/feature/settings-fda`. Worktree `H:\Coding\WSMac-ui-impl`. Push only `feature/*`.
  Never push `main` or tags, never force-push. The owner merges.
- Build and test (worktree root):
  - Configure: `H:/Tools/CMake/bin/cmake.exe -S . -B build/dev -G "Visual Studio 17 2022" -A x64`
  - Build: `H:/Tools/CMake/bin/cmake.exe --build build/dev --config Release --parallel 2`
  - Test: `H:/Tools/CMake/bin/ctest.exe --test-dir build/dev -C Release --output-on-failure`
  - One JS test alone: `node tests/js/<name>_test.js src/wsm-manager/app.js`
- New JS tests: one file per task in `tests/js/`, registered in `tests/CMakeLists.txt` inside the
  existing `if(WSM_TEST_NODE)` block as `wsmac_manager_<area>_js_tests`. Extend `fake_dom.js` only
  when a test needs it (for example `location.hash`, `focus` events), with a one-line comment.
- Keep every existing element `id` that a test or handler uses. Remove only the per-field Save
  buttons (`cfg-exclude-ports-save`, `cfg-proxy-server-save`, `cfg-proxy-bypass-save`,
  `cfg-user-default-save`) and the disabled "Light" mode button; update `settings_test.js` in the
  same task.
- UI copy: short, plain English, sentence case, no exclamation marks (P6 rule).
- No Apple assets, icons, fonts or trademarks in any option. Icons are inline SVG drawn for WSMac.
- Storage move, disk grow and live memory change belong to the storage/resources design. This plan
  only adds their empty card slots and the badge contract. If those routes land first, wire them in
  Task UI-6 using the route's `applies`/`restart_needed`.
- Test tiers: T1 = ctest; **T2** = real VM on the owner's PC, one VM at a time, host idle (L-18);
  **T3** = HUMAN-QUEUE for the owner. Report T1-only results as "not verified on a real VM".

## Review Focus

1. **A failed save must not look saved.** The control reverts to the server value and shows the
   error (UI-4 `failed_save_reverts`).
2. **Hand edits are never overwritten silently.** Re-read on focus; an unsaved field keeps the
   user's text and shows the file value (UI-5 `hand_edit_conflict`).
3. **Restart banner truth.** It shows only after a next-start change while macOS runs, and goes
   away after macOS restarts (UI-5 `banner_after_restart_change`).
4. **Keyboard and screen reader.** Every page reachable and every control operable without a mouse;
   switches expose `role="switch"` and `aria-checked` (UI-3, UI-9).
5. **Theme contrast.** Every text and control pair passes in light and dark for the chosen option
   (UI-9 `contrast_test.js`).

---

### Task UI-0: Start

**Files:** `docs/roadmap/STATUS.md`

- [ ] **Step 1:** Record the owner's choice (A, B or C) and the date in STATUS.md, with a link to
  the option file. Any owner notes on the option become requirements in Tasks UI-2 and UI-8.
- [ ] **Step 2:** Create the branch and worktree (Global Constraints). Merge
  `origin/feature/settings-fda` if it moved past `efa53ca`; re-check the Baseline names with
  `git grep -n "setSettings\|saveConfig\|kWsmacSettableKeys\|/api/forwards" -- src`.
- [ ] **Step 3:** Configure, build, full ctest. Expected: all pass.
- [ ] **Step 4: Commit** `chore(ui): start the settings redesign (option <X>)` and push.

### Task UI-1: Theme route

**Files:**
- Modify: `src/wsm-runtime/src/wsmd_routes.cpp` (next to `/api/settings/ui-scale`)
- Test: `tests/wsmac_wsmd_routes_tests.cpp`

**Interfaces:**
- `GET /api/settings/theme` returns `{"theme":"system"|"light"|"dark","accent":"system"|"#rrggbb","accent_system":"#rrggbb"}`.
  Defaults: `system`, `system`. `accent_system` from `DwmGetColorizationColor` (opaque RGB).
- `POST /api/settings/theme {"theme","accent"}`: both optional; `theme` one of the three,
  `accent` `system` or `#` plus 6 hex digits. Anything else: 400 `{"ok":false,"error"}`. Writes
  `runtime\config\theme` as two lines `theme=<v>` and `accent=<v>` (same folder as `ui-scale`).

- [ ] **Step 1: Failing tests:** `theme_default` (GET on an empty root: `system`/`system`, and
  `accent_system` matches `^#[0-9a-f]{6}$`), `theme_round_trip` (POST `dark` + `#3fb6ff`, then
  GET), `theme_rejects_bad` (`"blue"`, `"#12345"`, `"#gggggg"` each give 400 and leave the file
  unchanged).
- [ ] **Step 2: Run** `wsmac_wsmd_routes_tests`. Expected: FAIL (404).
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run** the tests, then full ctest. Expected: PASS.
- [ ] **Step 5: Commit** `feat(settings): theme and accent route`.

### Task UI-2: Tokens and theme switching

**Files:**
- Modify: `src/wsm-manager/styles.css`, `src/wsm-manager/app.js`, `src/wsm-manager/setup.html`
- Test: `tests/js/theme_test.js` (new)

**Interfaces:**
- `styles.css`: the chosen option's tokens. Light values in `:root`, dark values in
  `:root[data-theme="dark"]` and in `@media (prefers-color-scheme: dark) { :root[data-theme="system"] {...} }`.
  Replaces today's unconditional dark `:root` block. Option C: dark is the shipped default
  (`theme` default stays `system`; the owner can ask for `dark`).
- `app.js`: `applyTheme({theme, accent, accent_system})` sets `document.documentElement.dataset.theme`
  and, unless accent is `system` and the option ignores the Windows accent (B and C use their own
  accent; A uses it), sets `--accent` on the root. Called at load and after a POST.
- `setup.html` loads the same `styles.css` tokens, so setup follows the theme.
- `@media (forced-colors: active)` keeps borders and focus rings with system colours.
- `@media (prefers-reduced-motion: reduce)`: transitions limited to opacity.

- [ ] **Step 1: Failing test** `theme_test.js`: load `app.js` with a fetch that answers
  `/api/settings/theme` with `dark` + `#3fb6ff`; expect `documentElement.dataset.theme === "dark"`
  and, for option A, `--accent` set (fake `style.setProperty` records calls; extend `fake_dom.js`
  to keep them). Then the Appearance control posts `light` and the dataset follows.
- [ ] **Step 2: Run.** Expected: FAIL.
- [ ] **Step 3: Implement** tokens, then `applyTheme`. Register the test.
- [ ] **Step 4: Run** the test, then full ctest. Expected: PASS.
- [ ] **Step 5: Commit** `style(manager): option <X> tokens, light and dark themes`.

### Task UI-3: Settings shell, navigation and keyboard

**Files:**
- Modify: `src/wsm-manager/index.html`, `src/wsm-manager/app.js`, `src/wsm-manager/styles.css`
- Test: `tests/js/settings_nav_test.js` (new); update `tests/js/settings_test.js` if it opens the drawer

**Interfaces:**
- `aside#settings` becomes `section#settings` (full view; `#library` is hidden while it shows).
  It holds `nav#settings-nav` (a `ul` of `a[href="#settings/<page>"]`) and one
  `section.page[data-page="<page>"]` per IA page, each with an `h2` (`tabindex="-1"`).
- Pages: `general`, `appearance`, `network`, `ports`, `storage`, `resources`, `interop`,
  `devices`, `instances`, `developer`, `about`. Existing rows move into them as spec section 3
  maps them (ids unchanged).
- `showSettings(page)`: shows the view, marks the nav link `aria-current="page"`, hides other
  pages, focuses the page `h2`, calls only that page's `refresh*` functions (replaces the 13 calls
  in `setSettings`), stores the page in `sessionStorage` for the next open. `setSettings(true)`
  becomes `showSettings(last || "general")`; `setSettings(false)` returns to the library and focuses
  `#open-settings`.
- `hashchange` drives it: `#settings/<page>` opens a page; an unknown page opens `general`.
- Keys: in the nav, ArrowUp/ArrowDown/Home/End move focus, Enter opens; `Ctrl+F` focuses
  `#settings-search` (filters nav links and row titles by text; no match shows "No settings
  match"); `Esc` closes a menu or dialog first, else leaves Settings; `Alt+ArrowLeft` = back.
- Below 900 CSS px width the nav becomes a top `select`-style page menu (CSS only plus the same
  links).

- [ ] **Step 1: Failing tests** in `settings_nav_test.js`: `opens_last_page`, `unknown_page_is_general`,
  `nav_arrow_keys` (ArrowDown moves focus to the next link), `refresh_only_current_page` (opening
  `network` fetches `/api/settings/wsmacconfig` and not `/api/usb/devices`), `esc_returns_to_library`,
  `search_filters` ("proxy" leaves only Network visible).
- [ ] **Step 2: Run.** Expected: FAIL.
- [ ] **Step 3: Implement** markup, then `showSettings`, keys, search. Register the test.
- [ ] **Step 4: Run** the new test, `settings_test.js`, `quit_notice_test.js`, then full ctest.
  Expected: PASS.
- [ ] **Step 5: Commit** `feat(manager): settings pages with navigation and search`.

### Task UI-4: Save on change, inline validation, switches

**Files:** Modify `src/wsm-manager/index.html`, `src/wsm-manager/app.js`; update `tests/js/settings_test.js`.

**Interfaces:**
- Toggles (`auto-start-toggle`, `clipboard-toggle`, `idle-shutdown-toggle`, `cfg-*` toggles,
  `update-auto`) become `button role="switch" aria-checked`, with `aria-labelledby` (row title) and
  `aria-describedby` (row description and badge). One helper `bindSwitch(el, get, post)` replaces
  the repeated On/Off code: busy = disabled; on failure revert to the last server value and show
  the error under the row (`.row-error`, `role="status"`).
- Text and number fields save on `change` (blur or Enter), through `saveConfig` for
  `.wsmacconfig` keys. The 4 per-field Save buttons are removed.
- Client checks before POST, for quick feedback only: `network.excludePorts` (comma list of
  1-65535), resources number ranges from the GET (`max_cpus`, `max_mib`). A refused value from
  wsmacd shows its `error` the same way. Invalid field: `aria-invalid="true"`, the text stays.
- Resources: memory and CPU become number boxes (GB, cores); the Apply button goes; the POST runs
  on change as a job (existing `apiJob`).

- [ ] **Step 1: Update** `settings_test.js` first: post on `change` instead of Save clicks;
  add `failed_save_reverts` (the 400 for `70000` leaves the field text, sets `aria-invalid`, shows
  the error, and a switch whose POST fails returns to its old `aria-checked`), `client_rejects_port`
  (`"80, x"` shows the error with no POST), `switch_roles` (each switch has `role="switch"` and an
  accessible name).
- [ ] **Step 2: Run.** Expected: FAIL.
- [ ] **Step 3: Implement.**
- [ ] **Step 4: Run** the JS tests, then full ctest. Expected: PASS.
- [ ] **Step 5: Commit** `feat(manager): settings save on change with inline errors`.

### Task UI-5: Applies badges, restart banner, unsaved changes, file sync

**Files:** Modify `src/wsm-manager/app.js`, `src/wsm-manager/index.html`, `src/wsm-manager/styles.css`.
Test: `tests/js/settings_sync_test.js` (new).

**Interfaces:**
- Badge per row: `.badge[data-applies="now"|"restart"|"job"]`, text "Applies now", "Next start",
  "Runs in the background". `.wsmacconfig` rows take it from the GET `applies` map; other rows from
  spec section 3 (constants in `app.js`).
- `#restart-banner` (`role="region"`, `aria-label="Restart needed"`): shown after a POST whose
  reply says `applies: "restart"` or `restart_needed: true` while `/api/vm/status` says running.
  Buttons: "Restart macOS" (`restartRuntime()`), "Later" (hides it for this session). Hidden when
  the runtime state goes to stopped or starts again.
- Unsaved field: a dot on its nav link; leaving Settings asks with `confirm()` "Discard the change
  to <setting>?".
- File sync: re-read `GET /api/settings/wsmacconfig` on page open and on window `focus`. A field
  being edited (focused or invalid) keeps its text and shows "Changed in the file: <value>" with a
  "Use file value" link. `warnings` show on the page of their key and all on Developer.

- [ ] **Step 1: Failing tests:** `badges_from_get`, `banner_after_restart_change` (POST
  `network.localhostForwarding` with the VM running shows the banner; with it stopped, no banner),
  `banner_clears_after_restart`, `hand_edit_conflict` (GET returns a new `proxy.server` while the
  field holds an unsaved edit: the edit stays, the note shows; without an edit the field updates),
  `unsaved_marks_nav`.
- [ ] **Step 2: Run.** Expected: FAIL.
- [ ] **Step 3: Implement.** Register the test.
- [ ] **Step 4: Run** the JS tests, then full ctest. Expected: PASS.
- [ ] **Step 5: Commit** `feat(manager): applies badges, restart banner and file sync`.

### Task UI-6: New and moved pages

**Files:** Modify `src/wsm-manager/index.html`, `src/wsm-manager/app.js`. Test: `tests/js/settings_pages_test.js` (new).

**Interfaces:**
- **Appearance:** theme radio group (System, Light, Dark), accent swatches (System plus the
  option's presets, each a radio with a name), Mac app size (`ui-scale-select`, moved).
- **Ports:** `refreshPorts()` polls `GET /api/forwards` every 3 s while the page shows, stops
  when it hides. Rows: port, "Open" (`http://localhost:<port>` through `POST /api/fs/open` only if
  that route accepts URLs; otherwise copy to clipboard and say so), and a switch that adds or
  removes the port in `network.excludePorts` via `saveConfig` (badge Next start). Excluded ports
  show greyed. Empty: "No ports are forwarded. Start a server in macOS, such as npm run dev."
- **Storage:** data location row from `GET /api/system/storage` (drive, bus, slow warning), Free
  up space (`free-space`, moved), shares and automount (moved), file access (moved), and an empty
  `#storage-disk-slot` for the storage design (hidden until its routes exist).
- **Resources:** memory and CPU number boxes, host summary, memory meter, GPU (moved). The
  disabled "Light" mode button is removed; one line says "Full compatibility mode."
- **macOS instances:** P6 U2's list (`GET /api/instances`, Make default), versions from
  `GET /api/versions`, the runtime password block (moved), CLI line for create/import/remove.
  If U2 already landed on the base branch, move its section; do not write it twice.
- **General:** runtime row, start with Windows, clipboard, idle shutdown; Updates row shows "Updates
  are turned off in this build." and hides Check/Auto while `/api/update/status` returns the
  disabled error (`kUpdaterEnabled` false).
- **Developer:** diagnostic report (P6 U4 if landed, else today's `export-report`), Repair,
  the `.wsmacconfig` path (shown, not opened: `/api/fs/open`
  only reveals drives in Finder) and config warnings. No latency table (dropped: not needed for
  settings).
- **About:** version, licences link, "WSMac is not affiliated with Apple."

- [ ] **Step 1: Check** `POST /api/fs/open` in `wsmd_routes.cpp`: what paths it accepts (URL or
  file only). Record the answer in the Ports bullet above before coding.
- [ ] **Step 2: Failing tests:** `ports_list_and_toggle` (forwards `[3000, 5432]`, exclude `5432`;
  turning 3000 off posts `excludePorts` `"5432,3000"`), `ports_poll_stops_when_hidden`,
  `updates_disabled_note`, `instances_make_default_disabled_while_running`, `appearance_posts_theme`.
- [ ] **Step 3: Run.** Expected: FAIL.
- [ ] **Step 4: Implement.** Register the test.
- [ ] **Step 5: Run** the JS tests, then full ctest. Expected: PASS.
- [ ] **Step 6: Commit** `feat(manager): ports, storage, appearance and instance pages`.

### Task UI-7: Library home in the chosen style

**Files:** Modify `src/wsm-manager/index.html` (classes only, ids kept), `src/wsm-manager/styles.css`,
`src/wsm-manager/app.js` (`renderApps` only for option C).

**Interfaces:**
- A: tile grid on the `--bg` layer, header as in option A's mockup.
- B: centred large-icon grid, toolbar with app search (`#app-search`, filters by name), runtime
  status in a bottom group.
- C: `renderApps` renders a `table` (`NAME`, `VERSION`, `STATE`) with roving focus (Up/Down,
  Enter opens, Delete opens the uninstall confirm), a filter box (`/`), and the status bar.
- All: the drop overlay, empty state, quit notices (P6 U5) and context menu keep working.

- [ ] **Step 1: Failing test** (B and C only, in `settings_pages_test.js` or a new
  `library_test.js`): the filter hides non-matching apps; for C, Enter on a row calls
  `/api/apps/launch` with its id.
- [ ] **Step 2: Implement**, then run the JS tests and full ctest. Expected: PASS.
- [ ] **Step 3: Commit** `style(manager): app library in option <X>`.

### Task UI-8: Option-specific extras

Do only the chosen option's item.

- **A:** none required. Optional, if the owner wants real Mica on Windows 11: in the Manager host,
  `DwmSetWindowAttribute(DWMWA_SYSTEMBACKDROP_TYPE, DWMSBT_MAINWINDOW)` plus a transparent WebView2
  background; Windows 10 keeps the solid `--bg`. T2 on a Windows 11 machine only if one exists;
  otherwise "not verified".
- **B:** 11 original SVG page glyphs in `index.html` (inline `symbol`s), drawn for WSMac; add a
  line to `docs/LEGAL.md` that they are original. T3: owner confirms they do not resemble Apple's.
- **C:** command palette: `#palette` dialog, `Ctrl+K` opens it, input is `role="combobox"` with
  `aria-controls` a `role="listbox"`; entries are the pages, every setting row (by title and
  `.wsmacconfig` key) and actions (restart macOS, export diagnostics, open `.wsmacconfig`, install
  app, open port N from `/api/forwards`). Status bar `#statusbar` (`role="status"`) with instance,
  CPU, memory, ports count, proxy mode, pending restarts. Test `palette_test.js`:
  `ctrl_k_opens`, `filters_by_key` ("excludeports" finds the Network row), `enter_runs_action`,
  `esc_restores_focus`.

- [ ] **Step 1:** Failing test (C), or the checklist above (A, B).
- [ ] **Step 2: Implement**, run tests, full ctest.
- [ ] **Step 3: Commit** `feat(manager): option <X> extras`.

### Task UI-B: Orchard theme (option B, later)

The owner wants option B added later as a second look, with no change to the page structure.

**Files:** `src/wsm-manager/styles.css`, `src/wsm-manager/index.html` (icon symbols only),
`src/wsm-manager/app.js` (`applyTheme`), `src/wsm-runtime/src/wsmd_routes.cpp`
(`/api/settings/theme` gains `"style":"fluent"|"orchard"`), `docs/LEGAL.md`,
`tests/js/contrast_test.js`, `tests/wsmac_wsmd_routes_tests.cpp`.

- [x] Route: `style` field, validated like `theme`; test round trip and refusal.
- [x] `applyTheme` sets `data-style` on `<html>` (and in `setup.js`); Appearance gets a "Style"
  dropdown (Fluent, Orchard).
- [x] Tokens: `:root[data-style="orchard"]` and `:root[data-style="orchard"][data-theme="dark"]`
  with option B's palette, type, spacing (44 px rows, 10 px group radius, 220 px sidebar).
- [x] List-group styling under `[data-style="orchard"]`: consecutive `.row`s in a page join into
  one inset group (square inner corners, hairline separators, group header above, footnote
  below); values right-aligned; nav selection uses `--accent-fill`.
- [x] 11 original SVG page glyphs as inline `<symbol>`s, referenced from the nav links and shown
  only by the orchard style (each in a coloured tile, `aria-hidden`). Drawn for WSMac; a line in
  `docs/LEGAL.md` says so. T3: the owner confirms they do not resemble Apple's.
- [x] `contrast_test.js` checks the orchard token sets too.
- Done notes (2026-12-09): option B's text tokens are a little darker than its table (light
  `--ink-2` #5e5e63, `--link` #0058cc, sidebar #e8e8eb) so every pair keeps 4.5:1 on every
  surface; switches keep their On/Off text; the number-box stepper, sub-page chevrons and the
  library's window dots are not drawn (they would need markup changes). Screenshots come from
  headless Edge 158 (the WebView2 runtime's engine) on a mock API, not from a running Manager.
- A2-6 notes (2026-12-10, post-alpha plan): the leftovers are drawn, CSS only under
  `[data-style="orchard"]`, no markup or tab-order change: number boxes show a stepper (the
  field's own spin button, always visible, masked in `--ink-2`; top half up, bottom half down,
  arrows unchanged); a row link to another page (Developer > Repair) ends in a chevron in its
  text colour; the library title has three neutral `--ink-2` window dots. There are no settings
  sub-pages yet (Shared folders is a section, Instances a page), so Repair is the only chevron.
  `tests/js/a11y_test.js` checks tab order, names, roles, focus rings and that every Orchard rule
  is scoped. The headless Edge walk (both styles, light and dark) found two keyboard gaps, fixed
  for both styles: the app tile menu had no arrow keys and Esc lost focus
  (`library_menu_test.js`), and tile names began with the fallback icon letter ("E Editor"; the
  icon area is now `aria-hidden`). Narrator: owner script
  `docs/roadmap/reports/A2-6-narrator-script.md`.

### Task UI-9: Accessibility check

**Files:** Create `tests/js/contrast_test.js`. Modify `tests/CMakeLists.txt`. Report:
`docs/roadmap/reports/UI-a11y.md`.

- [ ] **Step 1: Contrast test (T1).** `contrast_test.js` reads `styles.css`, takes the token values
  of the light and the dark block, and checks the pairs (WCAG 2 relative luminance): `--ink`,
  `--ink-2`, `--accent` (as text) on each surface token at least 4.5:1; `--focus` and control
  borders on surfaces at least 3:1; `--on-accent` on the accent fill at least 4.5:1. The option
  files list measured values; the test pins them. Run. Expected: PASS (fix tokens, not the test).
- [ ] **Step 2: Keyboard walk (T2).** (A2-6: automated in headless Edge, both styles; see notes
  under UI-B. The hands-on walk stays with the owner.) With the mouse unplugged: open Settings, visit every page,
  change one control per page, trigger and dismiss the restart banner, leave with Esc. Every focus
  ring is visible. Record pass or fail per page.
- [ ] **Step 3: Narrator (T2).** Narrator reads each nav link with "current page", each switch as
  "switch, on/off" with its title, and each inline error after a bad port list.
- [ ] **Step 4: High contrast (T2).** Windows High Contrast (Aquatic): every control and focus ring
  visible.
- [ ] **Step 5: Commit** `test(manager): contrast check and accessibility report`.

### Task UI-10: Screenshots and owner review (T2, T3)

**Files:** `docs/roadmap/reports/UI-settings/` (PNG), `docs/roadmap/HUMAN-QUEUE.md`.

- [ ] **Step 1: T2 screenshots:** library, Settings > Network, Storage, Resources, Ports (with one
  forwarded port), Appearance, the restart banner, an inline error; each in light and dark at
  100, 125 and 150 % Windows scaling. At 150 % on 1366 x 768 nothing scrolls sideways.
- [ ] **Step 2: T2 behaviour:** turn off localhost forwarding in the UI, restart macOS from the
  banner, `wsmac nc -l 8123`: `Test-NetConnection localhost -Port 8123` fails; turn it on again,
  it succeeds. Hand-edit `.wsmacconfig` `proxy.server` in Notepad while Settings is open; switch
  back to WSMac: the new value shows.
- [ ] **Step 3: T3:** HUMAN-QUEUE "UI settings visual review" with the screenshot folder. Owner
  notes become fixes before UI-11.
- [ ] **Step 4: Commit** `docs(ui): settings screenshots`.

### Task UI-11: Docs and close

**Files:** `docs/settings.md`, `docs/roadmap/STATUS.md`.

- [ ] **Step 1:** Update `docs/settings.md` "Where" column to the new page names (Settings >
  Network, Ports, Storage, Resources, Interop, Appearance) and add the theme setting.
- [ ] **Step 2:** STATUS rows with commit hashes; T2/T3 results or "not verified on a real VM".
- [ ] **Step 3:** Full ctest. Expected: PASS. Push `feature/ui-settings`.
- [ ] **Step 4: Commit** `docs(ui): settings redesign done`.
