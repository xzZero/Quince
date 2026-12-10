# Title-bar fixtures (P6 G1, TD-23)

Crops of streamed macOS windows, binary PPM (RGB; the test turns them into BGRA with alpha
255). Each crop starts at the window's top-left corner unless noted, at scale 1 (one frame pixel
per guest point). Button centres were measured as the centroid of the button's colour and
checked by eye; `wsmac_window_pixels_tests` accepts 2 px.

| Fixture | macOS | Source | Title bar | Minimize (yellow) | Zoom (green) |
|---|---|---|---|---|---|
| `sonoma_light_terminal` | 14.8.9 (23J631) | P3 V2 T2 frame `son-term` | light, active | 33.5, 13.5 | 53.5, 13.5 |
| `sonoma_dark_calculator` | 14.8.9 | P3 V2 T2 frame `son-calc` | dark, active | 33.5, 13.5 | 53.5, 13.5 |
| `sequoia_light_terminal` | 15.8.3 (24H241) | P3 V2 T2 frame `seq-term` | light, active | 33.5, 13.5 | 53.5, 13.5 |
| `sequoia_light_settings` | 15.8.3 | vmfix check3 guest screen, System Settings | light sidebar, active | 45.5, 25.5 | 65.5, 25.5 |
| `sequoia_dark_calculator` | 15.8.3 | P3 V2 T2 frame `seq-calc` | dark, active | 38.5, 18.5 | 58.5, 18.5 (disabled, grey) |
| `sequoia_light_terminal_inactive` | 15.8.3 | vmfix check3 guest screen | light, inactive (grey buttons) | none | none |
| `sequoia_dark_calculator_inactive` | 15.8.3 | vmfix check3 guest screen | dark, inactive; System Settings covers its right part | none | none |
| `tahoe_light_terminal` | 26 | A2-5 T2 host screen capture of the streamed window | light, active (close hovered) | 38.5, 15.5 | 61.5, 15.5 |
| `tahoe_dark_calculator` | 26 | alpha.2 gate G4-8 frame | dark, active, toolbar | 48.5, 25.5 | 71.5, 25.5 (disabled, grey) |

Calculator draws a dark window in light appearance too, so the dark rows are dark title bars,
not the system's dark appearance. Fixtures still missing (T2 capture steps in the P6 plan, G1
Step 1): Terminal or TextEdit in dark appearance on each version, a Graphite accent, an inactive
Sonoma and Tahoe window, and a scale-2 (HiDPI) frame.

The crops hold no personal data: the guest user is the test account `wsm`, titles are app names.
