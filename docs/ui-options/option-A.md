# Option A: "Fluent" (Windows 11 native)

WSMac looks like the WSL Settings app and other Windows 11 inbox apps. The Mac apps are the
guest; the Manager is a good Windows citizen.

## Principles

1. Native first: Mica-tinted background, Segoe UI Variable, Fluent control shapes, Windows accent.
2. One card per setting: title, one-line description, control on the right, applies badge under.
3. Calm: neutral greys, accent only on the selected nav item, primary buttons and "on" switches.
4. Expanders for detail (proxy server and bypass open under the proxy card).

## Palette

| Token | Light | Dark | Use |
| --- | --- | --- | --- |
| `--bg` (Mica fallback) | `#F3F3F3` | `#202020` | window |
| `--layer` | `#FBFBFB` | `#272727` | page area |
| `--card` | `#FFFFFF` | `#2D2D2D` | setting cards |
| `--card-hover` | `#F9F9F9` | `#323232` | |
| `--stroke` | `#E5E5E5` | `#3A3A3A` | card and field borders |
| `--ink` | `#1B1B1B` | `#FFFFFF` | text |
| `--ink-2` | `#5F5F5F` | `#C5C5C5` | descriptions |
| `--accent` | `#005FB8` | `#60CDFF` | Windows default; replaced by the user's Windows accent |
| `--on-accent` | `#FFFFFF` | `#000000` | |
| `--ok` / `--warn` / `--bad` | `#0F7B0F` / `#9D5D00` / `#C42B1C` | `#6CCB5F` / `#FCE100` / `#FF99A4` | badges, errors |
| `--focus` | `#000000` outer + `#FFFFFF` inner | `#FFFFFF` outer + `#000000` inner | Fluent two-tone focus |

Measured (WCAG 2): body text on card 17.2:1 light, 13.8:1 dark; descriptions 6.4:1 light, 8.0:1
dark; accent as text 6.3:1 light, 7.7:1 dark; ok/warn/bad on a light card 5.4, 5.3, 5.7:1.

## Type, spacing, radius

- Segoe UI Variable (already in `--display`/`--text`). Title 28/36 semibold, page title 20/28
  semibold, card title 14/20 regular, description 12/16, badge 11/14 semibold.
- 4 px grid. Card padding 16 x 14, gap between cards 4 px (Fluent stacks), between groups 24 px.
  Nav item 36 px tall.
- Radius: controls 4 px, cards 8 px, window content 8 px (Windows 11 values).

## Controls

- **Toggle:** 40 x 20 pill, 1 px `--ink-2` border when off with a 12 px knob; filled `--accent`
  with a `--on-accent` knob when on. Label "On"/"Off" left of it, as in Windows Settings.
- **Number box:** 120 px field, 4 px radius, bottom border 2 px `--accent` on focus, spin buttons
  inside on the right, unit after it ("GB").
- **Dropdown:** 160 px min, chevron right, 4 px radius, popup as a flyout with 4 px radius.
- **Card:** `--card`, 1 px `--stroke`, 8 px radius; icon slot 20 px on the left; expander chevron
  on the right when it has detail.
- **Nav item:** 36 px row, 16 px glyph + label; selected = `--card-hover` fill plus a 3 x 16 px
  `--accent` pill on the left edge.
- **Banner:** InfoBar: full-width, 8 px radius, tinted `--warn` at 10 %, icon, title bold, message,
  action button on the right, close X.

## Pros and cons

- Pros: matches WSL Settings, so the owner's reference fits directly; least surprise for Windows
  users; closest to today's tokens (Segoe, accent blue), so the cheapest; Windows accent and High
  Contrast behave as users expect.
- Cons: generic, little brand identity; Mica exists only on Windows 11 22H2+ (the owner's test PC
  runs Windows 10 19045, so it sees the solid `--bg` fallback); on Windows 11 real Mica needs the
  host to set `DWMSBT_MAINWINDOW` and a transparent WebView2 background (small host change); the
  current aurora and glass look goes away.

## Cost

4 to 5 days: tokens and theme 0.5, nav shell 1, controls 1, pages and library restyle 1.5, a11y
and screenshots 1. Optional real Mica in the host: +0.5 day.

## Mockup: Settings > Network

```
 WSMac Settings                              -   []   x
+---------------------+--------------------------------+
| [ Find a setting  ] | Network                        |
|                     |                                |
|   General           | +----------------------------+ |
|   Appearance        | | Localhost forwarding       | |
| | Network           | | macOS servers open on      | |
|   Ports             | | localhost.     On  [===o]  | |
|   Storage           | | Next start                 | |
|   Resources         | +----------------------------+ |
|   Interop           | | Ports not to forward       | |
|   Devices           | | [ 5432, 6379           ]   | |
|   macOS instances   | | Next start                 | |
|   Developer         | +----------------------------+ |
|   About             | | Proxy        [ Manual  v ] | |
|                     | | Server  [proxy.corp:8080 ] | |
|                     | | Bypass  [*.corp; intranet] | |
|                     | | wsmac now, macOS next start| |
|                     | +----------------------------+ |
|                     |                                |
|                     | (i) Changes apply the next     |
|                     |     time macOS starts.         |
|                     |              [Restart macOS]   |
+---------------------+--------------------------------+
```

## Mockup: app library home

```
 WSMac                                       -   []   x
+------------------------------------------------------+
|  Mac apps  6                   [+ Install app]  [*]  |
|  (o) macOS is running                Sleep           |
|                                                      |
|  +--------+  +--------+  +--------+  +--------+      |
|  |  ____  |  |  ____  |  |  ____  |  |  ____  |      |
|  | |    | |  | |    | |  | |    | |  | |    | |      |
|  | |____| |  | |____| |  | |____| |  | |____| |      |
|  | Editor |  | Notes  |  | Paint  |  | Player |      |
|  |   *    |  |        |  |   *    |  |        |      |
|  +--------+  +--------+  +--------+  +--------+      |
|  +--------+  +--------+                              |
|  |  ____  |  |  ____  |                              |
|  | |    | |  | |    | |                              |
|  | |____| |  | |____| |                              |
|  | Mail   |  | Term   |                              |
|  +--------+  +--------+                              |
|                                                      |
|  +------------------------------------------------+  |
|  | Drop a .dmg, .pkg, .zip or .app to install     |  |
|  +------------------------------------------------+  |
+------------------------------------------------------+
```

`*` under a tile = the app is running. `[*]` in the header = Settings.
