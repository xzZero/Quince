# Option B: "Orchard" (macOS-inspired)

The Manager feels like the Mac it hosts: a settings window in the spirit of a modern Mac's system
settings, with a sidebar of coloured icon tiles and grouped inset lists. All styling, icons and
names are original to WSMac: no Apple assets, icons, fonts or trademarks (no SF Pro, no SF
Symbols, no system-settings icons, no Apple wording such as "Launchpad").

## Principles

1. Grouped inset lists: rows inside rounded groups, hairline separators, small caps-free group
   headers above, footnotes below.
2. Colour lives in the sidebar icons only: each page has a coloured rounded tile with a white
   glyph drawn for WSMac. The content stays neutral.
3. Values sit on the right of a row in secondary text; editing happens in place.
4. Generous spacing, soft translucency on the sidebar, centred page title in a toolbar.

## Palette

| Token | Light | Dark | Use |
| --- | --- | --- | --- |
| `--bg` | `#ECECEE` | `#1E1E20` | window |
| `--sidebar` | `#E3E3E6` at 85 % | `#2A2A2D` at 85 % | translucent sidebar |
| `--group` | `#FFFFFF` | `#2C2C2F` | inset groups |
| `--sep` | `#DCDCE0` | `#3A3A3E` | row separators |
| `--ink` | `#1D1D1F` | `#F5F5F7` | text |
| `--ink-2` | `#6E6E73` | `#A1A1A6` | values, footnotes |
| `--accent` | `#0060E0` | `#5AA0FF` | links, focus, accent text |
| `--accent-fill` | `#0060E0` | `#0060E0` | switch on, selected nav (white label on it) |
| `--on-accent` | `#FFFFFF` | `#FFFFFF` | |
| Icon tiles | General `#8E8E93`, Appearance `#5E5CE6`, Network `#0A84FF`, Ports `#30B0C7`, Storage `#8E8E93`, Resources `#34C759`, Interop `#FF9F0A`, Devices `#5AC8FA`, Instances `#AF52DE`, Developer `#3A3A3C`, About `#636366` | same, 10 % brighter | sidebar only |
| `--ok` / `--warn` / `--bad` | `#1A7F37` / `#A05A00` / `#D70015` | `#32D74B` / `#FFB340` / `#FF6961` | |
| `--focus` | `#0060E0`, 3 px | `#5AA0FF`, 3 px | focus ring (solid, so it keeps 3:1) |

Measured (WCAG 2): body text on group 16.8:1 light, 12.8:1 dark; `--ink-2` 5.1:1 light, 5.4:1
dark; `--accent` as text 5.6:1 light, 5.2:1 dark; white on `--accent-fill` 5.6:1; ok/warn/bad on
a light group 5.1, 5.3, 5.4:1. White glyph on the lightest tile (`#5AC8FA`) is 1.9:1, so tiles
are decorative (`aria-hidden`) and every nav item has a text label.

## Type, spacing, radius

- Segoe UI Variable (no Apple fonts). Page title 15/20 semibold centred in the toolbar, group header
  13/16 semibold `--ink-2`, row title 13/18 regular, footnote 12/16.
- 8 px grid. Row height 44 px (keeps touch and 150 % scaling comfortable), group padding 0 x 12,
  gap between groups 20 px. Sidebar 220 px; icon tile 22 px.
- Radius: controls 6 px, rows inside groups square, groups 10 px, icon tiles 6 px, window 10 px.

## Controls

- **Toggle:** 38 x 22 pill, grey `#D1D1D6` / `#48484A` off, `--accent-fill` on, white knob with a soft
  shadow.
- **Number box:** value right-aligned in the row with a small stepper (up/down halves, 6 px radius)
  next to it; the field becomes editable on click.
- **Dropdown:** pop-up button: value + up/down chevrons, no border until hover.
- **Card:** an inset group of rows; a row = title left, value/control right, optional chevron to a
  sub-page (for Shared folders, Instances).
- **Nav item:** 32 px row, icon tile + label; selected = `--accent-fill`, white label.
- **Banner:** yellow-tinted inset group at the top of the page with a glyph, one line, and a
  "Restart macOS" button on the right.

## Pros and cons

- Pros: tells the product story (macOS on Windows) at first glance; inset lists read well and
  scale well; sidebar colours make pages easy to find; strong identity.
- Cons: looks foreign next to other Windows apps and the WSL reference; must be drawn carefully to
  stay original (legal review of the icon set); the colourful sidebar needs an a11y check (labels
  carry meaning, not colour); more custom controls than A.

## Cost

5 to 6 days: tokens and theme 0.5, sidebar and icon set (11 original SVG glyphs) 1.5, inset-list
controls and steppers 1.5, pages and library 1.5, a11y and screenshots 1.

## Mockup: Settings > Network

```
+-------------------+----------------------------------+
| ( Search        ) |  < >         Network             |
|                   |                                  |
| [#] General       |  .----------------------------.  |
| [#] Appearance    |  | Localhost forwarding  (  o)|  |
|>[#] Network      <|  |----------------------------|  |
| [#] Ports         |  | Ports not to forward       |  |
| [#] Storage       |  |             5432, 6379   > |  |
| [#] Resources     |  '----------------------------'  |
| [#] Interop       |   macOS servers open on          |
| [#] Devices       |   localhost. Applies at the      |
| [#] Instances     |   next start.                    |
| [#] Developer     |                                  |
| [#] About         |  Proxy                           |
|                   |  .----------------------------.  |
|                   |  | Mode             Manual  ^v|  |
|                   |  |----------------------------|  |
|                   |  | Server    proxy.corp:8080  |  |
|                   |  |----------------------------|  |
|                   |  | Bypass   *.corp; intranet  |  |
|                   |  '----------------------------'  |
|                   |   wsmac uses it at once; macOS   |
|                   |   at the next start.             |
+-------------------+----------------------------------+
```

`[#]` = a coloured icon tile (colour per page, from the palette). `>...<` = selected row.

## Mockup: app library home

```
+------------------------------------------------------+
|  o o o     Mac apps           ( Search apps )  [+] * |
+------------------------------------------------------+
|                                                      |
|    .------.    .------.    .------.    .------.      |
|    |      |    |      |    |      |    |      |      |
|    |      |    |      |    |      |    |      |      |
|    '------'    '------'    '------'    '------'      |
|     Editor      Notes       Paint       Player       |
|       .                       .                      |
|                                                      |
|    .------.    .------.                              |
|    |      |    |      |                              |
|    |      |    |      |                              |
|    '------'    '------'                              |
|      Mail        Term                                |
|                                                      |
|                                                      |
|  .------------------------------------------------.  |
|  | macOS is running              Sleep  Shut down |  |
|  '------------------------------------------------'  |
+------------------------------------------------------+
```

`o o o` = three neutral grey window dots drawn by WSMac (not the Mac traffic-light colours; the
real Windows caption buttons stay on the right of the title bar). `.` under an icon = running.
`[+]` = Install app, `*` = Settings.
