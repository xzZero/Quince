# WSMac Manager: Settings redesign and visual style (design)

**Date:** 2026-12-08. **Status:** waiting for the owner to pick a style (A, B or C). No UI code yet.
**Branch:** `feature/ui-plan`, from `origin/feature/settings-fda` `efa53ca`.
**Plan:** [../plans/2026-12-08-UI-settings.md](../plans/2026-12-08-UI-settings.md).
**Style options:** [option A](../../ui-options/option-A.md), [option B](../../ui-options/option-B.md),
[option C](../../ui-options/option-C.md).

## 1. Owner request

> "I want to have a setting like WSL to configure proxy, port, network, storage, theme and so on.
> For the UI style, prepare me 3 options, no UI coding yet, after choosing which one, you can code."

The reference is the "WSL Settings" app in Windows 11: a WinUI 3 window with a left navigation
(Memory and processor, File system, Networking, Optional features, Developer, About), one card per
setting with a toggle or number box, and Fluent/Mica styling.

## 2. Today (baseline)

Read from `src/wsm-manager/` on `efa53ca`:

- One window. The home is the app library (`#library`: header with status pill, "Install app",
  gear button; a tile shelf; an empty state; a drop overlay).
- Settings is a right-side drawer (`aside#settings`) over a scrim. It is one long scroll of
  `section.group` cards: Runtime, macOS account, USB devices, Files, Network, Command line,
  Updates, Troubleshooting, then an About line.
- Toggles are `button.btn` with `aria-pressed` and the text On/Off. Text settings are an input and
  a separate Save button per field. `select` for dropdowns.
- `styles.css` defines tokens in `:root` (ink, glass, brand blue `#3156ff` to cyan `#19b5f2`,
  radius 8/12/18/24, Segoe UI Variable). The dark values are set in a second `:root` block with
  no media query, so the Manager is always dark today (`color-scheme: dark`).
- `setSettings(true)` refreshes every section at once (13 `refresh*` calls).

Problems the redesign fixes: one long drawer has no navigation or search; Save buttons per field;
no light theme or theme choice; "applies when" is only in prose; no ports view; storage, instances
and diagnostics are scattered.

## 3. Information architecture

Settings becomes a full window view with a left navigation (all three styles keep this shape; they
differ in look and density). The library stays the home. The gear opens Settings at the last page
used; `Esc` or Back returns to the library. Deep link: `#settings/<page>` (for the tray and for
"Open settings" links in toasts).

Applies column: **now** = takes effect at once; **next start** = the next time macOS starts
(WSL's "restart required"); **WSMac restart** = after wsmacd restarts; **job** = runs as a
background job with progress; **TBD** = owned by the storage/resources design (another agent).

### 3.1 General

| Setting | Control | API | Applies |
| --- | --- | --- | --- |
| Runtime state, Sleep, Shut down | status row + 2 buttons | `GET /api/vm/status`, `POST /api/vm/sleep`, `/api/vm/stop`, `/api/vm/start` | now |
| Start with Windows | toggle | `GET/POST /api/settings/auto-start` | now |
| Share the clipboard | toggle | `GET/POST /api/settings/clipboard` | now |
| Free memory when idle | toggle | `GET/POST /api/settings/idle-shutdown` | now |
| Tray icon | note only: the tray is always on (it is the Quit path, TD-14); no setting | none | n/a |
| Updates | note: "Updates are turned off in this build. Install new versions by hand." The Check/Auto rows are hidden while `kUpdaterEnabled` is false (`/api/update/status` returns the "disabled" error) and come back in P8 | `GET /api/update/status` | n/a |

### 3.2 Appearance

| Setting | Control | API | Applies |
| --- | --- | --- | --- |
| Theme: Light, Dark, Follow Windows (default) | 3-way segmented / radio | new `GET/POST /api/settings/theme` (`{"theme":"system"|"light"|"dark","accent":"system"|"#rrggbb"}`), stored in `runtime\config\theme` like `ui-scale` | now |
| Accent: Windows accent (default) or a WSMac preset | swatch row | same route | now |
| Mac app size (Auto, 100 to 250 %) | dropdown | `GET/POST /api/settings/ui-scale` | now |

"Follow Windows" uses `prefers-color-scheme` in the WebView; the Windows accent is not visible to
CSS, so the route returns it (`accent_system`, read from `DwmGetColorizationColor` or the
`UISettings` accent) and the Manager sets `--accent`. Theme is a Manager setting, not a
`.wsmacconfig` key: it is per-user UI state, like WSL Settings' own theme.

### 3.3 Network

| Setting | Control | API | Applies |
| --- | --- | --- | --- |
| Localhost forwarding | toggle | `.wsmacconfig` `network.localhostForwarding` | next start |
| Ports not to forward | text box with chips (validated list 1-65535) | `network.excludePorts` | next start |
| Proxy mode: Automatic, Manual, Off | dropdown | `proxy.mode` | wsmac: now; macOS: next start |
| Proxy server | text box (Manual only) | `proxy.server` | wsmac: now; macOS: next start |
| No proxy for | text box (Manual only) | `proxy.bypass` | wsmac: now; macOS: next start |
| Effective proxy (read-only) | info line: what Automatic found | new field in `GET /api/settings/wsmacconfig` (`proxy_effective`), optional | n/a |

### 3.4 Ports

| Item | Control | API | Applies |
| --- | --- | --- | --- |
| Forwarded ports now | list: port, "Open" link (`http://localhost:<port>`), per-port switch | `GET /api/forwards` (`{"ports":[...]}`), polled every 3 s while the page is visible | n/a |
| Per-port switch | toggle; Off adds the port to `network.excludePorts`, On removes it | `POST /api/settings/wsmacconfig` `network.excludePorts` | next start |
| Excluded ports | the same list, shown greyed with "Excluded" | `GET /api/settings/wsmacconfig` | n/a |

Feasibility: a live per-port stop needs a new forwarder call (not in wsmacd today). The plan uses
the exclude list only, and the switch says "Stops forwarding at the next start". A live stop is a
follow-up if the owner wants it (P2 E2 owner of `forwarded_ports`).

### 3.5 Storage

| Setting | Control | API | Applies |
| --- | --- | --- | --- |
| Data location (drive, bus, slow-disk warning) | info row + "Move..." button | `GET /api/system/storage`; move: **TBD** (storage design) | TBD, job |
| Disk size: used / capacity bar, "Grow disk..." | meter + number box (GB) | **TBD** (storage design) | TBD, job |
| Free up space | button | `POST /api/vm/compact` | job, next idle |
| Shared folders (list, add, remove, read-only) | list with Add folder / remove / mode | `GET/POST /api/shares`, `POST /api/shares/add-folder` | next start |
| Shared folders in macOS (automount) | toggle | `automount.enabled` | next start |
| File access for the command line | status (`on`/`off`/`unknown`) + "Open Mac settings" + "Check" | `GET /api/settings/file-access`, `POST /api/settings/file-access/open` | now (set in macOS) |

The Storage page reserves a "Disk" card slot for the storage design. That card must show the
applies badge the route returns, and must run as a job with progress and Cancel where possible.

### 3.6 Resources

| Setting | Control | API | Applies |
| --- | --- | --- | --- |
| Memory (GB) | number box, step 1 GB, min 4, max `max_mib/1024` | `GET/POST /api/settings/resources` (job) | next start today; "now" if the resources design adds live memory change (**TBD**) |
| CPU cores | number box, min 2, max `max_cpus` | same | next start |
| Host summary (PC memory, cores) | info line | same GET (`host_mib`, `host_cpus`) | n/a |
| Memory in use (meter) | meter | `GET /api/vm/status` (as `#rt-mem` today) | n/a |
| Graphics (Auto or GPU n) | dropdown | `GET/POST /api/settings/gpu` | next start |
| Mode (Full; Light later) | read-only note; the disabled Light button is removed | none | n/a |

The POST returns `restart_needed`; the page shows the badge from it rather than guessing.

### 3.7 Interop (Command line)

| Setting | Control | API | Applies |
| --- | --- | --- | --- |
| Open Windows apps from macOS | toggle | `interop.enabled` | now |
| Allowed Windows apps | read-only chips + "Edit .wsmacconfig" link | `interop_allow` in GET | file only (security boundary) |
| Windows apps on the macOS PATH | toggle | `interop.appendWindowsPath` | next start |
| Default macOS user | text box | `user.default` | now |

### 3.8 Devices

| Setting | Control | API | Applies |
| --- | --- | --- | --- |
| USB devices (iPhone, iPad, Bluetooth adapter) | list with Attach/Detach, Refresh | `GET /api/usb/devices`, `POST /api/usb/attach`, `/api/usb/detach` | now |

Not in the owner's list, but it exists today and needs a home.

### 3.9 macOS instances

| Item | Control | API | Applies |
| --- | --- | --- | --- |
| Instance list: name, macOS, state, Default badge | list | `GET /api/instances` | n/a |
| Make default | button (disabled for the default and while a VM runs; 409 shown) | `POST /api/instances/default` | now (when stopped) |
| macOS versions (supported or "not verified") | read-only list | `GET /api/versions` | n/a |
| Create, import, export, remove | one line with the `wsmac` commands (CLI only, as P6 U2) | none | n/a |
| Runtime password (show, change) | as today | existing routes used by `#runtime-password` | now |

### 3.10 Developer and diagnostics

| Item | Control | API | Applies |
| --- | --- | --- | --- |
| Diagnostic report | button, then "Saved to <path>" + Show in folder | `POST /api/diagnostics/export` (job), `POST /api/fs/open` | job |
| Repair the runtime | link to `/setup` | none | n/a |
| Open `.wsmacconfig` | the path, and an "Open file" button | `POST /api/settings/wsmacconfig/open`: wsmacd opens only the user's own file (no path in the request) with its Windows handler, else Notepad; a missing file is created with a comment header. Token-only, never the guest | n/a |
| Config warnings | list from GET `warnings` | `GET /api/settings/wsmacconfig` | n/a |

### 3.11 About

Version (from `/api/update/status` `current`), licences (`docs/LEGAL.md` bundle), project link,
"WSMac is not affiliated with Apple" line.

### 3.12 Library home (not a settings page)

Header: product mark, "Mac apps" + count, status pill (runtime state, action link), Install app,
Settings. Body: app shelf, quit notices with Force quit (P6 U5), empty state, drop overlay. The
three styles restyle these; they keep every control and `id` the tests use.

## 4. Behaviour rules

**Save model.** Toggles, dropdowns and segmented controls save on change (WSL Settings does the
same). Text and number fields save on blur or Enter, never per keystroke; there are no per-field
Save buttons. While a save runs, the control shows a busy state and is disabled; on failure it
reverts to the server value and shows the error.

**Validation.** Client checks are only for fast feedback (port list syntax, number range from the
GET); wsmacd's parser stays the authority (trust boundary). The error shows under the field, in
plain words, with `aria-invalid="true"` and `aria-describedby` pointing to it, for example
"70000 is not a port. Use 1 to 65535." The field keeps the typed text so the user can fix it.

**Unsaved changes.** A text field with an edit that has not saved (invalid, or focus still in it)
marks its nav item with a dot. Leaving Settings with one asks "Discard the change to <setting>?"
(Discard / Keep editing). Nothing else can be unsaved because everything else saves on change.

**Applies badges and the restart banner.** Each setting shows its badge: "Applies now", "Next
start" or "Job". After any next-start change while macOS runs, a banner shows at the top of
Settings: "Some changes apply the next time macOS starts." with "Restart macOS now" (calls the
existing `restartRuntime()`, which warns about open apps) and "Later". The banner stays until
macOS restarts (`/api/vm/status` start time changes) and is per session, not stored.

**Hand edits of `.wsmacconfig`.** See section 5.

**Keyboard.** Tab order: nav, then page content top to bottom. In the nav: Up/Down move, Home/End,
Enter/Space opens the page and moves focus to its heading. `Ctrl+F` focuses settings search
(filters nav items and setting titles). `Esc`: closes a menu or dialog first, else leaves Settings.
`Alt+Left` goes back. Every control is reachable and works with Space/Enter; number boxes take
Up/Down and PageUp/PageDown.

**Accessibility.**
- Nav is `nav` + a list of links with `aria-current="page"`; each page is a `section` with an `h2`
  that receives focus on navigation.
- Toggles become `button role="switch" aria-checked` (or `input type="checkbox" role="switch"`),
  each labelled by its setting title and described by its description and badge.
- Visible focus ring on every control: 2 px outline in `--focus`, offset 2 px, never removed.
- Contrast: body text and control text at least 4.5:1, focus ring and control borders at least
  3:1, in both themes and for every accent preset (checked in the plan, Task UI-9).
- Status and errors use `role="status"` / `aria-live="polite"`; the restart banner is
  `role="region"` with a label, not an alert.
- `prefers-reduced-motion`: no transitions beyond opacity. `forced-colors` (Windows High Contrast):
  system colours, borders kept.

**Scaling (100 / 125 / 150 %).** WebView2 follows Windows DPI. Layout uses CSS px that scale with
it, so no DPI code. Breakpoints by window width in CSS px: at 900 px and more, nav and page side by
side; below 900 px, the nav collapses to a top bar with a page menu (WSL Settings does the same).
At 150 % on a 1366 x 768 screen the window is about 910 x 512 CSS px: no horizontal scroll, every
card readable. These three scales are checked in T2 screenshots.

## 5. `.wsmacconfig` mapping and sync

`.wsmacconfig` is WSMac's `.wslconfig`. Keys in the Manager map one to one:

| Page | Key | Notes |
| --- | --- | --- |
| Network | `[network] localhostForwarding`, `excludePorts` | |
| Network | `[proxy] mode`, `server`, `bypass` | |
| Storage | `[automount] enabled` | |
| Interop | `[interop] enabled`, `appendWindowsPath` | |
| Interop | `[interop] allow` | read-only in the UI |
| Interop | `[user] default` | |

Not in the file (wsmacd or `reims-ctl` state): auto-start, clipboard, idle shutdown, ui-scale,
theme, resources, GPU, shares, instances. This matches WSL, where `.wslconfig` holds VM settings
and the Settings app keeps its own UI state. Moving resources into `.wsmacconfig` (as WSL's
`memory=`, `processors=`) is an option for the resources design; not done here.

Sync rules (existing route behaviour, kept):
- The Manager writes one key at a time; wsmacd changes only that line and keeps comments, order
  and unknown keys (temp file plus `MoveFileExW`).
- New: the Manager re-reads `GET /api/settings/wsmacconfig` when Settings opens, when a page
  opens, and when the window regains focus (`visibilitychange`/`focus`). A hand edit made while
  Settings is open shows on the next focus. No file watcher (smallest change; a watcher is only
  worth it if the owner reports stale values).
- If a field has an unsaved edit and the re-read shows a different file value, the field keeps the
  user's edit and shows "Changed in the file: <value>. Use file value". No silent overwrite in
  either direction.
- File `warnings` (bad hand edits) show on the page of their key, and all of them on Developer.
- "Open file" on Developer opens the file; the read-only `interop.allow` row points there.

## 6. Style options and comparison

Each option has its own file with palette, type, controls, pros and cons, cost and two mockups.

| | A. Fluent native | B. macOS-inspired | C. Dev console |
| --- | --- | --- | --- |
| Feel | Like WSL Settings, a native Windows 11 app | Like a Mac's System Settings, the "Mac on Windows" story | A developer tool: dense, keyboard-first |
| Navigation | Left nav, text + small glyph, selection pill | Sidebar with coloured icon tiles, inset grouped lists | Narrow nav with counts, command palette (`Ctrl+K`) |
| Density | Medium (cards 64-68 px rows) | Medium-low (44 px rows, airy) | High (28-32 px rows) |
| Default theme | Follow Windows | Follow Windows | Dark (follows Windows if chosen) |
| Library home | Tile grid on Mica | Large icon grid, centred, toolbar search | Table of apps with state, filter box |
| Fits Windows look | Best | Least (deliberately) | Neutral (like VS Code / Windows Terminal) |
| Risk | Low; closest to today's tokens | Must stay original (no Apple assets); can feel foreign on Windows | Can feel cold to non-developers |
| Cost (estimate) | 4-5 days | 5-6 days | 6-7 days (palette, table, keyboard model) |

Shared by all three (in the plan, not per option): the IA, behaviour rules, the theme route, the
`.wsmacconfig` sync and the tests. Only `styles.css` tokens, control CSS, a few markup classes and
the library layout differ.

## 7. Decisions and assumptions

- Settings becomes a full view in the same window, not a second window (no new host code).
- No framework, no build step, no new fonts or icon packs: icons are inline SVG drawn for WSMac
  (P6 constraint and anti-goal: no Apple assets).
- Storage move, disk grow and live memory change are designed by another agent; this design only
  reserves their cards and the badge contract (`applies` or `restart_needed` from the route).
- Owner input needed: pick A, B or C. Optional: whether the disabled "Light" mode button goes
  (proposed: yes) and whether a live per-port stop is wanted (proposed: not now).
