# Desktop fonts

All desktop text is drawn from pre-drawn, anti-aliased letter tables
("glyph atlases") built from free fonts at build time. The kernel has no
TrueType code.

## Faces

| Face | Font | Pixel size | Used by |
| --- | --- | --- | --- |
| `ui` | Arimo Regular | 12 px | `starstruck_renderer2d_text(..., 1U)`: menus, labels, window titles, apps |
| `heading` | Arimo Regular | 20 px | `starstruck_renderer2d_text(..., 2U)` and up: page titles |
| `mono` | Cousine Regular | 12 px, 7 px cells | `starstruck_renderer2d_text_mono`: the terminal |

Each face has the printable ASCII letters (32 to 126) and Latin-1
(160 to 255), 191 glyphs. Text is UTF-8; anything else draws as `?`.

## Memory and speed

- Each pixel of a letter is a 4-bit coverage value (16 levels of
  smoothing). Rows are packed two pixels per byte.
- All three faces together are about 30 KB of read-only data in the
  kernel image (ui ~6 KB, heading ~13 KB, mono ~6 KB, plus 8 bytes per
  glyph record). Nothing is allocated at run time and nothing is loaded
  at startup; there is no font cache.
- Drawing blends each covered pixel through the same `blend_at` path as
  the rest of the renderer, so clip rectangles and the back buffer work
  unchanged.

## Helpers

- `starstruck_renderer2d_text_width(text, scale)`: width of the widest
  line in pixels. Use it instead of counting characters; letters have
  different widths now.
- `starstruck_renderer2d_text_fit(..., max_width)`: draws text cut with
  `...` so it never goes past `max_width`.
- `starstruck_renderer2d_text_mono(...)`: fixed `STARSTRUCK_RENDERER2D_MONO_ADVANCE`
  (7 px) per character.

`y` is the top of the line, as before: the `ui` baseline sits 8 px below
it and lines are 15 px apart.

## Text style

UI text is written in sentence case ("Check for updates"), like Windows
and most Linux desktops, not all capitals. Names keep their capitals
(StarstruckOS, Task Manager, File Explorer) and so do short forms
(PC, USB, MiB, Ctrl).

## Rebuilding the tables

```
python3 scripts/gen-font-atlas.py > kernel/x86_64/font_atlas.h
```

Needs Python 3 with Pillow (FreeType). The output is committed, so a
normal build does not need Python or Pillow. Font sources, licences and
checksums are in `third_party/fonts/README.md`.
