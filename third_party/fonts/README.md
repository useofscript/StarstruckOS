# Fonts

StarstruckOS draws its text with two free fonts. Both are under the
SIL Open Font License 1.1 (see each folder's `OFL.txt`).

| Font | Used for | File | Source | SHA-256 |
| --- | --- | --- | --- | --- |
| Arimo | All desktop and app text | `arimo/Arimo[wght].ttf` | https://github.com/google/fonts/tree/main/ofl/arimo | `e43898b143ec826ac8cb4034816458a7047fbe0836558de2a1f8c6223ae3e0ca` |
| Cousine | The terminal (fixed width) | `cousine/Cousine-Regular.ttf` | https://github.com/google/fonts/tree/main/ofl/cousine | `1da22250675fc4c42fcf3a9736c44bc0570516105331443b663fd5cfbd1412fe` |

## Why these

- **Arial can't ship.** Arial belongs to Monotype and its licence doesn't
  allow putting it in an OS image. Arimo has the same letter widths and
  shape as Arial, so text looks and lines up the same.
- **Arimo rather than Liberation Sans.** They come from the same design.
  Liberation's licence reserves its font names, which makes shipping our
  own pre-drawn (bitmap) copies awkward. The Google Fonts release of Arimo
  reserves no names.
- **Cousine** is the matching fixed-width font (Courier New widths), so
  terminal columns line up.

The kernel never reads these `.ttf` files. `scripts/gen-font-atlas.py`
turns them into small pre-drawn letter tables in
`kernel/x86_64/font_atlas.h`. See `docs/architecture/desktop-fonts.md`.
