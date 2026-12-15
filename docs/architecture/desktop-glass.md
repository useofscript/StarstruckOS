# Desktop visual design: glass shell

Status: design accepted for the desktop shell. Implemented so far, all in
`kernel/x86_64/renderer2d.c`: the blur and reflection primitives
(`starstruck_renderer2d_frost`, `starstruck_renderer2d_reflect`), the centered
glass taskbar with mirrored icons, its liquid-glass sheen and rim light, and
the drawn night wallpaper. Everything else in this document is a plan, not a
shipped feature.

Mockup: the "StarstruckOS glass desktop" design canvas (desktop with the
aurora lake wallpaper, start menu, Explorer, Terminal, gadgets, and the three
render tiers).

## 1. Goals

- A "liquid glass" look in the spirit of the Windows 7 Aero era: translucent,
  blurred window frames and taskbar, a bright top edge on every glass surface,
  soft shadows, a round start orb.
- Taskbar apps float on a reflective pane: each icon stands on a glass floor
  and a mirrored, fading copy of the icon shows underneath it.
- The start orb and the pinned apps sit together in the middle of the
  taskbar. Weather sits on the left, the tray and clock on the right.
- "Liquid" glass, not flat frosted plastic: a curved sheen on the upper half,
  a bright rim along the edges, a faint diagonal light streak, and colours
  behind the glass made a little richer, not just greyer.
- The look must cost almost nothing on modest hardware and must degrade to a
  plain framebuffer with no GPU driver at all (the only display path today).
- No effect may ever be required for the desktop to work. Every effect has a
  cheaper fallback that keeps the same layout and hit-testing.

## 2. Visual language

| Element | Recipe |
| --- | --- |
| Glass body | Blur of what is behind (box blur, radius 6 at full resolution), then a sky-blue tint (`#9CD2F5`, alpha about 28%) |
| Sheen | White over the upper half, alpha about 31% at the top edge fading to clear, inset to follow the rounded corners |
| Top edge | 1-2 px white line at alpha about 86%, inset by the corner radius |
| Rim light | 1 px pale cyan (`#A8E6FF`, alpha about 55%) along the lower edge, as if light passes through the glass |
| Colour boost | Full glass tier only: what is behind the glass is shown about twice as saturated and slightly brighter, like light bent through thick glass |
| Light streak | Full glass tier only: a faint diagonal white band across large panels |
| Gloss | White, alpha about 27%, over the upper half of icons and caption buttons |
| Reflective floor | Lower band of the taskbar, white at alpha about 14%, with a 1 px brighter line where icons "stand" |
| Reflection | The icon's bottom rows mirrored downward from the floor line, as far below it as the icon floats above it (one row). Faint, starting at about 38% alpha, and fading fast on a squared curve to clear over 9 rows, then softened by a radius-1 blur so it reads as glass, not as a second copy of the icon. Clipped to the floor band |
| Shadow | Dark navy (`#0A2440`) at low alpha, offset down 5 px, under every glass surface |
| Close button | Red gradient with a soft red glow on hover, as in the mockup |
| Corners | 14-18 px on the taskbar and windows, 9 px on icons |

Text on glass is dark navy with a white glow, or white with a dark shadow on
the darker glass of the taskbar, so it stays readable over any wallpaper.

### 2.1 Taskbar layout

- One full-width bar on the bottom edge. The orb and pinned apps form one
  group centred on the screen; the group stays centred as apps are added.
- Sizes are kept slim (Script found the first pass "too bulky", with too
  much headroom). The shelf is 48 px tall and sits 12 px above the bottom
  edge, with 24 px of glass either side of the group. Icon tiles are 32 px
  with 10 px gaps; the orb is 36 px. The mockup's taskbar is 62 px because it
  also shows hover boxes and running glows; the OS will grow to match only
  when those are built.
- Each app slot holds the icon tile, a hover highlight (a lighter
  glass square behind it), a glow on the floor for running apps, and the
  reflection below the floor line.
- The renderer today draws the start orb (36 px, left of the icons) and the
  five pinned tiles as one centred group on a glass shelf. The sizes live in
  `desktop_layout.h` and both `desktop_layout.c` and the renderer use them, so
  clicks land where things are drawn. Screens narrower than 420 px keep the
  five tiles with no orb.
- Open apps are marked the way Windows users expect. An open app gets a
  faint glass plate behind its tile (40 px wide, inside the shelf) and a
  small 8 px bar under it; the app whose window is on screen gets a
  brighter plate, a 16 px white bar and a glow rising from the bottom in a
  lighter shade of its own tile colour. A minimized app keeps the dim plate
  and bar. The desktop manager reports this as a running mask and a focused
  slot (`starstruck_desktop_manager_running_mask` / `_focused_slot`), and
  `starstruck_renderer2d_desktop_background_taskbar` draws it. Nothing is
  drawn under apps that are not open, so the plain desktop is unchanged.
- Hovering an icon gives it a soft glass highlight, like Windows 7: on an
  app that is not open, a faint plate with a bright top edge and a pale glow
  rising from the floor; on an open app, a brighter version of its plate.
  Hovering the start orb makes the ball glow: a pale blue halo, a brighter
  core and more light from below (its reflection follows by itself).
- The kernel hit-tests on every pointer move
  (`starstruck_desktop_hover_target`: a dock icon, the orb or a caption
  button) and redraws only when the target changes, both the old spot and
  the new one. For icons and the orb it redraws just the taskbar strip, the
  shelf plus 4 px above it (the orb's halo) and the 12 px below it
  (`starstruck_desktop_taskbar_damage`), into the back buffer with the
  renderer's clip, and copies only those rows to the screen. That is about a
  sixth of a full redraw. When a window, the open start menu or their
  shadows reach into the strip (`starstruck_desktop_taskbar_redraw_alone`),
  or there is no back buffer, it does a full redraw instead. The renderer
  takes the orb and caption hover as `starstruck_renderer2d_set_hover_control`,
  so the long app-window call did not grow.

### 2.1.1 Start menu

- The orb opens a 360 x 240 glass panel just above the shelf, starting next
  to the orb (moved left to stay on screen; shorter on short screens). A
  second press on the orb, or any click outside the panel, closes it; that
  click does nothing else. Clicks on the panel's empty space keep it open.
- Top: a white search pill. Left: a white pane with a PINNED list of the four
  working apps (Files, Browser, Terminal, App Store), each a row with a colour
  tile, the name and a short note, on 38 px rows. A row launches its app and
  closes the menu. The panel is only as tall as its rows need.
  Right: a darker glass column with the user's avatar and name.
- Not built yet, though the mockup shows them: typing to search, the
  Photos, Music, Settings and Recovery tiles, the Recent list, the places
  links and the Shut down button. They appear when the features behind them
  exist, so nothing in the menu is a dead button.

### 2.1.2 App windows

- Title bar 28 px, with the app's name on the left in dark navy and the
  caption buttons on the right: minimize (26 x 18), maximize (26 x 18) and
  close (40 x 18, red), 2 px apart, as on Windows. Clicking the title bar
  drags the window (each drag step redraws only the area the window left
  and entered; see build step 7); maximize fills the screen down to 16 px
  above the shelf.
- A 4 px glass frame surrounds the white app body, so apps get almost the
  whole window instead of sitting inside a wide border.
- Hovering a caption button gives it brighter glass and a soft glow around
  it, pale blue for minimize and maximize and a stronger warm red for close.
  Only the window's title bar is redrawn (`starstruck_desktop_caption_damage`,
  the whole bar, since its glass is blurred as one piece), unless the
  taskbar or the open start menu reach into it
  (`starstruck_desktop_caption_redraw_alone`).
- Not built yet: double-click to maximize, keyboard shortcuts (Alt+F4,
  Win+Up/Down), resizing from the edges, a right-click menu on the title
  bar, and pressed states on the buttons.

### 2.2 Wallpaper

The default wallpaper is a night scene: deep blue sky, an aurora curtain,
stars, a moon, two mountain ridges and a still lake that mirrors them. The
renderer draws a simple version of it with integer maths
(`draw_night_wallpaper`): the same picture on every redraw, no files, no
image decoder. The mockup uses a more detailed painted version of the same
scene. Showing real picture files as wallpaper needs an image decoder, which
does not exist yet.

## 3. How the renderer draws it cheaply

All drawing today is software rendering (`renderer2d.c`), integer-only (the
kernel builds with `-mno-sse`). The desktop draws each frame into a back
buffer in RAM and then copies it to the GOP framebuffer in one pass
(`starstruck_renderer2d_present_rows`), so blur and blending read cached RAM
and the user never sees a half-drawn frame.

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

Cost today: the taskbar is about 294 x 48 pixels, so one blur is roughly
14,000 pixels x 2 passes; the open start menu adds 360 x 240, about 86,000. That is small next to the full-screen wallpaper
redraw the desktop already does.

### 3.2 Reflection (`starstruck_renderer2d_reflect`)

- Copies the icon's bottom rows upside down below it and blends them with a
  linearly falling alpha. It reads pixels that were just drawn, so it mirrors
  whatever the icon is: future real icons get correct reflections for free.
- The destination may not overlap the source (refused), which keeps the copy
  safe to do in place.
- The fade is squared, not linear: bright at the floor line, mostly gone
  half-way down. A linear fade left a hard-looking band under each icon.
- After all icons are drawn, the reflection band gets one radius-1 blur.
- Cost: icon width x 9 rows per icon, plus one small blur across the icon
  row. Cheap enough to keep on every tier.

### 3.3 Making blur nearly free

The desktop still repaints the whole screen on each change. The steps, in
order:

1. **Back buffer (done).** The desktop draws into an ordinary RAM buffer and
   copies the finished rows to the framebuffer. Framebuffer memory is slow to
   read, and the blur and reflection both read pixels. The buffer is one
   screen's worth of RAM (width x height x 4 bytes, rounded up to pages:
   about 4 MiB at 1280 x 800, 8 MiB at 1920 x 1080), mapped at a fixed kernel
   window (`0x610000000000`, at most 16 MiB). If it cannot be allocated or
   mapped, the kernel logs that it was skipped and draws straight to the
   screen as before. Today every redraw copies the whole frame; damage
   tracking (step 3) will copy only the rows that changed.
2. **Cheaper wallpaper and primitives (done).** Host timing at 1280 x 800
   showed the blur is a small part of a redraw: about 0.2 ms for the taskbar
   or a title bar and 1.1 ms for the open start menu, against 9 ms for the
   wallpaper and taskbar. Most of the cost was call overhead: the wallpaper
   blended several hundred thousand single pixels per redraw, each one
   clipping a rectangle first, and fills and rounded rectangles went
   through a per-pixel call too. Fills now write whole rows with the colour
   encoded once, rounded rectangles and the wallpaper blend each pixel
   directly, and circles blend one span per row. The pixels are exactly the
   same as before. Wallpaper and taskbar went from 8.9 ms to 4.5 ms, and
   the full scene (wallpaper, taskbar, a window, the open start menu) from
   18.0 ms to 9.6 ms. Caching the drawn wallpaper would make it a single
   copy, but costs one more screen of RAM (4 MiB at 1280 x 800), so it is
   left for a tier that has the memory. A cached blur of the wallpaper
   alone would save under 1.5 ms, so it is not worth its RAM yet.
3. **Damage tracking.** Only redraw rectangles that changed (cursor, a window
   that moved, the clock). The compositor (`compositor.c`) already keeps
   bounded surfaces; give each a dirty rectangle.
   *First part done:* the renderer has a clip rectangle
   (`starstruck_renderer2d_set_clip` / `clear_clip`). The desktop can redraw
   its whole scene with the clip set to the area that changed, and only that
   area is touched: every primitive writes only inside the clip, blur and
   reflection read only inside it, and the wallpaper skips whole rows and
   columns outside it. The result inside the clip is exactly what a full
   redraw gives, provided every blurred or reflected surface that touches the
   clip lies wholly inside it (the taskbar does; a host test checks this
   pixel for pixel). Redrawing just the taskbar this way does about a sixth
   of the work of a full redraw on a 1280 x 800 screen (host timing: 1.9 ms
   against 11.4 ms). Dirty rectangles per surface come later.
4. **Live blur only where needed.** Blur behind a window frame only when that
   frame sits over another window, and only inside the dirty area.

### 3.4 Render tiers

The shell picks a tier at start-up and the user can override it in Settings.
Layout, sizes and hit-testing never change between tiers.

| Tier | When | Glass | Reflections |
| --- | --- | --- | --- |
| Full glass | A GPU driver with blending is present (future) | Live blur of everything behind | Yes |
| Normal | Software rendering, the default today | Live blur, redrawn only where something changed; a cached wallpaper where RAM allows | Yes |
| Low power | Very small RAM, battery saver, or a frame takes too long | Flat tint, no blur | Yes (they cost almost nothing) |

If a frame takes longer than its budget several times in a row, the shell
steps down a tier by itself and says so once in Settings. It never steps up
by itself.

## 4. Build order

Each item is one small pull request with host tests, in this order:

1. Done: blur and reflection primitives, glass taskbar with mirrored icons;
   then the drawn night wallpaper and the taskbar's sheen and rim light.
2. Done: back buffer for the desktop renderer, with row-level copies to the
   screen.
3. Done: cheaper wallpaper and primitives (section 3.3, step 2). A cached
   wallpaper or wallpaper blur waits for a tier with spare RAM.
4. Done (first pass): glass window frames. A slim 28 px blurred title bar,
   a 4 px glass frame, and Windows-style caption buttons in the usual order
   (minimize, maximize, then a wider red close with a faint glow). Only the
   title bar is blurred, about 520 x 28 pixels per redraw, since the app body
   covers the rest. The app body is the `WINDOW_BODY_X/Y` offset in
   `desktop_layout.h`, and `kernel.c` maps clicks inside apps from it.
5. Done (first pass): start orb and start menu (apps on white, the user on
   glass), using the desktop manager's app IDs. Search, places and Shut down
   wait for the features behind them.
6. Done: taskbar marks for open and focused apps, driven by the desktop
   manager's state, and hover highlights on taskbar icons, the start orb
   and the window's caption buttons.
7. Damage tracking so only changed areas are redrawn. Done so far: the
   renderer's clip rectangle, used by hover to redraw only the taskbar
   strip or the window's title bar; dragging a window redraws only where it
   was and where it is now (16 px wider all round for its shadow), grown by
   `starstruck_desktop_expand_damage` to take in whole any glass surface it
   touches (taskbar strip, open start menu, title bar), since a clipped blur
   must see the whole surface to match a full redraw. Moves that arrive
   before the next redraw are merged into one area. Still to do: typing in
   apps and opening or closing menus.
8. Tier selection and automatic step-down, plus a Settings switch.
9. Real icon artwork (small, palette-friendly bitmaps) to replace the colour
   tiles; the reflection code needs no change.

## 5. Limits and honest notes

- No GPU acceleration exists yet; "Full glass" is a future tier.
- Blur is a box blur, not a Gaussian. Two box passes would look softer and
  can be added if it is worth the cost.
- The frost and reflections read from the RAM back buffer, not the
  framebuffer, except on the fallback path when the back buffer could not be
  set up.
- Timings above are host timings on a desktop CPU, useful for comparing
  before and after. Measure on real low-end hardware before quoting frame
  times.
- The drawn wallpaper blends very roughly half of the screen's pixels (the
  aurora and the lake reflection) on every full redraw. The large blended
  circles it replaced blended more than the whole screen, so it is cheaper,
  and since the faster primitives it costs about half what it did. A cached
  wallpaper would remove the rest at the price of a screen of RAM.
