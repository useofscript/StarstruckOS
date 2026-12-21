# Fyxa WRAITH icon sources

The app icon for Fyxa WRAITH, the built-in antivirus ([docs/security/WRAITH.md](../../../../../docs/security/WRAITH.md)).
A hooded reaper with a skull face holding a scythe, on a dark glass tile to match the desktop's glass style.

Installed icons follow the freedesktop icon theme layout under `usr/share/icons/hicolor/`, named `fyxa-wraith`:

| Size | Drawn from |
|---|---|
| `scalable` (SVG), 512, 256 | `../../hicolor/scalable/apps/fyxa-wraith.svg` (full detail) |
| 48, 32 | `fyxa-wraith-small.svg` (bigger skull and hood, no hand or cloak tatters, so it stays readable) |
| 16 | `fyxa-wraith-16.svg` (skull under the scythe blade, drawn on a 16 px grid) |

All three SVGs are hand-written vector art with no embedded images or scripts.
To re-export a PNG after editing, for example: `python3 -m cairosvg fyxa-wraith-small.svg -W 32 -H 32 -o out.png`.
