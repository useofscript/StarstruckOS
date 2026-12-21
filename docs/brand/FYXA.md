# Fyxa, the StarstruckOS mascot

Fyxa is a robot bunny girl: white plating, cyan-striped ears, glowing blue
eyes and headphone-style ear caps. She came over from the
[Sysfix](https://github.com/Guts-Bolts/Sysfix) project, where her design
started (see its `MASCOT.md`).

## Credit

All of her pictures are Script's own art. StarstruckOS uses them unchanged:
the only edits are cutting each one out of its background, cropping and
scaling. Nothing is redrawn. If you want her for something outside
StarstruckOS, ask Script first.

## Files

| File in `assets/brand/fyxa` | What it is | Where it shows |
|---|---|---|
| `fyxa-head.png` | Her head icon (the Sysfix design) | Small icon spots (24 px badge) |
| `fyxa-waving-waist.png` | Waving hello, cropped at the waist | Welcome window |
| `fyxa-lying.png` | Lying on her side | Settings > About |
| `fyxa-standing.png` | Standing with open hands | README |
| `fyxa-standing-top.png` | The same, top half only | Settings > Fyxa |
| `fyxa-wrench.png` | Holding a wrench | Full picture, for later use |
| `fyxa-wrench-waist.png` | The same, cropped below her hand on her hip | Settings > Updates |

The cutouts are made on your own computer by
`scripts/brand/fyxa_cutout.py` (OpenCV). No online background remover is
used.

## How she gets into the OS

`scripts/brand/fyxa_sprite.py` turns each picture into a run-length sprite
in `kernel/x86_64/mascot_art.c`. That file is generated and committed, so a
normal build needs no Python. Each sprite keeps up to 255 colour and
see-through steps, so her edges stay smooth.

- About 36 KB in total, all read-only data in the kernel image.
- Nothing is decoded into RAM. The desktop draws the runs straight into the
  frame (`kernel/x86_64/mascot.c`).
- `kernel/tests/mascot_test.c` keeps the total under 48 KiB and checks that
  each sprite is trimmed to what she covers.

## How she is placed

These are Script's picks:

- **Cropped pictures peek up from a window's bottom edge**, with no
  reflection. This applies to the welcome window, Settings > Fyxa and
  Settings > Updates. A cropped picture has no feet, so a reflection under
  it always looks like she is floating.
- **Whole pictures rest on a glass floor** with
  `starstruck_sprite_draw_on_floor`: a soft contact shadow under her
  outline, and a reflection that starts right under every part of her
  that reaches down. This applies to Settings > About.

## First-boot setup screens

The setup screens belong to the Security & recovery work and do not show
Fyxa yet. When they do, use these:

- **Welcome step:** `fyxa-waving-waist.png`, peeking up from the bottom edge
  as in the desktop's welcome window.
- **The step that turns Fyxa's helper on or off:** `fyxa-head.png`, next to
  the choice.
- **Small icons:** the `starstruck_mascot_badge` sprite (24 px).

Draw her with `kernel/x86_64/mascot.h` so the setup screens stay within the
same art budget.
