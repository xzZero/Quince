# Option C: "Console" (developer console)

WSMac is a developer tool (wsmac CLI, localhost forwarding, proxy, interop). This option makes
the Manager look like one: dense, dark-first, keyboard-first, with the `.wsmacconfig` keys shown
as they are in the file. Think Windows Terminal settings or a modern code editor, not a copy of
either.

## Principles

1. Show the truth: each setting row shows its `.wsmacconfig` key in monospace next to the plain
   label, so the UI and the file read the same.
2. Keyboard first: command palette (`Ctrl+K`) reaches every page, setting and action ("restart
   macOS", "open port 3000", "export diagnostics"); `/` filters.
3. Dense but readable: 32 px rows, one line per setting, description on hover/focus and under the
   focused row.
4. A status bar at the bottom: instance, CPU, memory, forwarded ports, proxy mode, pending restart.

## Palette

| Token | Dark (default) | Light | Use |
| --- | --- | --- | --- |
| `--bg` | `#0E1116` | `#F6F8FA` | window |
| `--panel` | `#161B22` | `#FFFFFF` | page, nav |
| `--raised` | `#1F2630` | `#EEF1F4` | rows on hover, inputs |
| `--line` | `#2B3340` | `#D5DAE0` | dividers |
| `--ink` | `#E6EDF3` | `#1F2328` | text |
| `--ink-2` | `#9AA6B2` | `#57606A` | descriptions, keys |
| `--accent` | `#3FB6FF` | `#0969DA` | focus, links, on-state (keeps WSMac's cyan) |
| `--key` | `#C9A2FF` | `#8250DF` | monospace `.wsmacconfig` keys |
| `--ok` / `--warn` / `--bad` | `#3FD68A` / `#E3B341` / `#FF7B72` | `#1A7F37` / `#9A6700` / `#CF222E` | state, badges |
| `--focus` | `#3FB6FF`, 2 px | `#0969DA`, 2 px | |

Measured (WCAG 2): body text on panel 14.6:1 dark, 15.8:1 light; `--ink-2` 7.0:1 dark, 6.4:1
light; `--key` 8.3:1 dark, 5.0:1 light; `--accent` 7.7:1 dark, 5.2:1 light; warn/bad on the dark
panel 8.9, 6.9:1.

## Type, spacing, radius

- Segoe UI Variable for labels; Cascadia Mono (ships with Windows 11 and Windows Terminal; Windows
  10 without Terminal falls back to Consolas) for keys, values, ports and the status bar. No bundled fonts.
- Sizes: page title 16/22 semibold, row 13/20, key 12/20 mono, status bar 12/22 mono.
- 4 px grid. Row 32 px, section gap 16 px, nav 180 px with right-aligned counts.
- Radius: controls 4 px, panels 6 px, palette 8 px. Thin 1 px borders, no shadows except the
  palette.

## Controls

- **Toggle:** checkbox-style switch `[x] true` / `[ ] false` (32 x 16 switch with the mono value
  after it), so it reads like the file.
- **Number box:** mono field, right-aligned, unit suffix, Up/Down step, invalid = `--bad` underline.
- **Dropdown:** inline radio set when 3 or fewer choices (`( ) auto (*) manual ( ) off`), else a
  mono select.
- **Card:** none: sections are `[section]` headers with rows under them, divided by `--line`.
- **Nav item:** 28 px, lowercase label, count on the right (ports, instances), `>` marker and
  `--accent` text when selected.
- **Banner:** one status-bar segment turns `--warn`: "restart pending (2)"; click or palette
  "restart macOS" applies. Also a 1-line strip above the page.
- **Command palette:** centred 560 px overlay, fuzzy search, grouped results, shortcut hints.

## Pros and cons

- Pros: fits the CLI and the `.wsmacconfig` model best; makes hand-edit sync visible (the key is
  on screen); fastest for power users; dark-first suits long dev sessions; distinct identity.
- Cons: colder for non-developers who only want to run a Mac app; furthest from the WSL Settings
  reference the owner named; the command palette and table library are new code (the largest
  JS change); dense rows need care at 150 % and for touch.

## Cost

6 to 7 days: tokens and theme 0.5, shell, status bar and nav 1, command palette 1.5 (index of
pages, settings, actions; keyboard model; tests), rows and inline controls 1, library table 1,
a11y (palette as `combobox` + `listbox`) and screenshots 1.

## Mockup: Settings > Network

```
 wsmac > settings > network             Ctrl+K   * run
----------------------------------------------------------
  general      | [network]                    next start
  appearance   |  Localhost forwarding  [x] true
 >network      |    localhostForwarding
  ports     12 |  Ports not to forward  5432,6379,70000
  storage      |    excludePorts
  resources    |    ! 70000 is not a port. Use 1-65535.
  interop      |
  devices      | [proxy]        wsmac: now  macOS: next
  instances  2 |  Mode    ( ) auto (*) manual ( ) off
  developer    |  Server  proxy.corp.example:8080
  about        |  Bypass  *.corp.example; intranet
               |
               | Effective in wsmac now:
               |  http_proxy=http://proxy.corp...:8080
               |
               | ~\.wsmacconfig  in sync   [open file]
----------------------------------------------------------
 tahoe  4 cpu  8 GB  12 ports  proxy:manual  ! restart 1
```

## Mockup: app library home

```
 wsmac > apps                           Ctrl+K   * run
----------------------------------------------------------
  / filter apps                     [+ install]  [,]

  NAME             VERSION    STATE
 >Editor           1.94.2     * running
  Notes            4.2        - closed
  Paint            2.0.1      * running
  Player           12.1       - closed
  Mail             16.0       - closed
  Term             3.4        - closed

  Enter open   Del uninstall   Ctrl+K commands

  drop .dmg .pkg .zip .app anywhere to install





----------------------------------------------------------
 tahoe  4 cpu  8 GB  12 ports  proxy:manual  ! restart 1
```

`* run` = runtime running. `[,]` = Settings (Ctrl+,). The status bar is the same on every view.
