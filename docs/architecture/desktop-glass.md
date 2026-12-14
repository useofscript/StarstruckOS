# Desktop visual design: glass shell

Status: design accepted for the desktop shell; first rendering pieces implemented
(`starstruck_renderer2d_frost`, `starstruck_renderer2d_reflect`, glass taskbar in
`kernel/x86_64/renderer2d.c`). Everything else in this document is a plan, not a
shipped feature.

Mockup: the "StarstruckOS glass desktop" design canvas (desktop, start menu,
windows, and the three render tiers).

## 1. Goals

- A "liquid glass" look in the spirit of the Windows 7 Aero era: translucent,
  blurred window frames and taskbar, a bright top edge on every glass surface,
  soft shadows, a round start orb.
- Taskbar apps float on a reflective pane: each icon stands on a glass floor
  and a mirrored, fading copy of the icon shows underneath it.
- The look must cost almost nothing on modest hardware and must degrade to a
  plain framebuffer with no GPU driver at all (the only display path today).
- No effect may ever be required for the desktop to work. Every effect has a
  cheaper fallback that keeps the same layout and hit-testing.

## 2. Visual language

| Element | Recipe |
| --- | --- |
| Glass body | Blur of what is behind (box blur, radius 6 at full resolution), then a pale cyan tint (`#D9F5FF`, alpha about 36%) |
| Top edge | 1-2 px white line at alpha about 75%, inset by the corner radius |
| Gloss | White, alpha about 27%, over the upper half of icons and caption buttons |
| Reflective floor | Lower band of the taskbar, white at alpha about 14%, with a 1 px brighter line where icons "stand" |
| Reflection | The icon's bottom rows mirrored downward, starting at about 47% alpha and fading linearly to clear over 11 rows |
| Shadow | Dark navy (`#0A2440`) at low alpha, offset down 5 px, under every glass surface |
| Close button | Red gradient with a soft red glow on hover, as in the mockup |
| Corners | 14-18 px on the taskbar and windows, 9 px on icons |

Colours are tuned for both the bright default wallpaper and the dark night
wallpaper in the mockup. Text on glass is dark navy with a white glow, so it
stays readable over any wallpaper.

## 3. How the renderer draws it cheaply

All drawing today is software rendering into the GOP framebuffer
(`renderer2d.c`), integer-only (the kernel builds with `-mno-sse`).

### 3.1 Blur (`starstruck_renderer2d_frost`)

- Separable box blur: one horizontal pass per row, one vertical pass per
  column, done in place on the pixels already drawn.
- Each pass uses a sliding window with a running sum, so the cost is the same
  for every radius: about 4 reads/writes per pixel per pass.
- The window's overwritten pixels live in a fixed ring on the stack
  (`STARSTRUCK_RENDERER2D_MAX_BLUR_RADIUS` = 8, so 17 entries). No heap, no
  frame-sized scratch buffer.
- Edges repeat the border pixel, so the glass never darkens at its rim.
- The rectangle is clipped to the screen and both corners are checked against
  the mapped framebuffer size before any pixel is touched.

Cost today: the taskbar is about 330 x 64 pixels, so one blur is roughly
21,000 pixels x 2 passes. That is small next to the full-screen wallpaper
redraw the desktop already does.

### 3.2 Reflection (`starstruck_renderer2d_reflect`)

- Copies the icon's bottom rows upside down below it and blends them with a
  linearly falling alpha. It reads pixels that were just drawn, so it mirrors
  whatever the icon is: future real icons get correct reflections for free.
- The destination may not overlap the source (refused), which keeps the copy
  safe to do in place.
- Cost: icon width x 11 rows per icon. Cheap enough to keep on every tier.

### 3.3 Planned: making blur nearly free

The current desktop repaints the whole screen on each change. The next steps,
in order:

1. **Back buffer.** Draw into an ordinary RAM buffer and copy changed rows to
   the framebuffer. Framebuffer memory is slow to read, and the blur and
   reflection both read pixels.
2. **Cached wallpaper blur.** The wallpaper only changes when the user picks a
   new one or the screen size changes. Blur it once at quarter resolution
   (one pixel per 2 x 2 block), keep that copy, and let glass surfaces sample
   it. Most glass sits over the wallpaper most of the time, so this removes
   nearly all per-frame blur work.
3. **Damage tracking.** Only redraw rectangles that changed (cursor, a window
   that moved, the clock). The compositor (`compositor.c`) already keeps
   bounded surfaces; give each a dirty rectangle.
4. **Live blur only where needed.** Blur behind a window frame only when that
   frame sits over another window, and only inside the dirty area.

### 3.4 Render tiers

The shell picks a tier at start-up and the user can override it in Settings.
Layout, sizes and hit-testing never change between tiers.

| Tier | When | Glass | Reflections |
| --- | --- | --- | --- |
| Full glass | A GPU driver with blending is present (future) | Live blur of everything behind | Yes |
| Normal | Software rendering, the default today | Cached wallpaper blur; live blur only over other windows | Yes |
| Low power | Very small RAM, battery saver, or a frame takes too long | Flat tint, no blur | Yes (they cost almost nothing) |

If a frame takes longer than its budget several times in a row, the shell
steps down a tier by itself and says so once in Settings. It never steps up
by itself.

## 4. Build order

Each item is one small pull request with host tests, in this order:

1. Done: blur and reflection primitives, glass taskbar with mirrored icons.
2. Back buffer for the desktop renderer, with row-level copies to the screen.
3. Cached quarter-resolution wallpaper blur and sampling from it.
4. Glass window frames: blurred caption bar and borders, caption buttons with
   gloss, the close-button glow; update `aero_window` and `app_window`.
5. Start orb and start menu (two columns: apps on white, places on glass),
   matching the mockup and the existing desktop manager's app IDs.
6. Taskbar running-app glow and hover highlight, driven by the desktop
   manager's state.
7. Damage tracking in the compositor so only changed areas are redrawn.
8. Tier selection and automatic step-down, plus a Settings switch.
9. Real icon artwork (small, palette-friendly bitmaps) to replace the colour
   tiles; the reflection code needs no change.

## 5. Limits and honest notes

- No GPU acceleration exists yet; "Full glass" is a future tier.
- Blur is a box blur, not a Gaussian. Two box passes would look softer and
  can be added if it is worth the cost.
- Today the frost reads from the framebuffer itself. Until the back buffer
  lands, this is slower on real hardware than in host tests.
- Performance numbers above are pixel counts, not measured timings. Measure
  on real hardware before quoting frame times.
