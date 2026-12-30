# Fonts

LVGL's built-in fonts have no accents, so these were converted from IBM Plex and Font Awesome Free (both
under the SIL Open Font License, texts in this folder) with `lv_font_conv` 1.5.3:

```
lv_font_conv --font FONT.ttf -r RANGE --size SIZE --bpp 4 --format lvgl --lv-include lvgl.h --no-compress --lv-font-name NAME -o NAME.c
```

| File | Font | Size | Range |
|---|---|---|---|
| `ui_font_clock` | IBM Plex Mono ExtraLight | 112 | `0x2D,0x30-0x3A` |
| `ui_font_title` | IBM Plex Mono Medium | 34 | text |
| `ui_font_mono` | IBM Plex Mono Medium | 20 | text |
| `ui_font_body` | IBM Plex Sans Regular | 26 | text |
| `ui_font_icons` | Font Awesome 6 Solid | 44 | `0xF164,0xF165,0xF0E7,0xF130,0xF1EB` |

text = `0x20-0x7E,0xA0-0xFF,0x2013,0x2014,0x2018,0x2019,0x201C,0x201D,0x2022,0x2026`
