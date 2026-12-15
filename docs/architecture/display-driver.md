# Display driver interface

**Status:** interface and GOP implementation in Rust, host-tested, written
2026-12-15. Not yet called by the kernel's boot path; the desktop still draws
through `renderer2d.c` straight into the GOP framebuffer. QEMU only.

Code: `rust/kernel/src/drivers/display.rs`. C helpers: `kernel/x86_64/display.h`.
Wider plan: `gpu-drivers.md`.

## Why

Today the desktop writes pixels into the firmware's GOP framebuffer and the
hardware shows them. That only works for a framebuffer the firmware set up.
A real display driver (virtio-gpu next, real GPUs much later) needs to be told
which part of the screen changed so it can copy or scan out only that part.
This interface gives every display driver the same small shape, so the desktop
draws the same way on all of them and the GOP framebuffer stays as the
fallback that always works.

## The contract

- **`DisplayMode`**: width, height, row stride (in pixels) and pixel format.
  `DisplayMode::from_info` accepts exactly what the bootloader's
  `starstruck_framebuffer_validate` accepts (`boot/uefi/framebuffer.c`).
  Formats are RGBX8, BGRX8, or a bitmask format with non-overlapping masks.
- **Colours** are `0x00RRGGBB` everywhere. `DisplayMode::encode` and
  `decode` convert to and from the device's format with the same rounding as
  `renderer2d.c`.
- **`ScanoutBuffer`**: the pixels the device shows. `put`, `get`, `fill` and
  `write_row` are clipped to the visible area (never the padding past the
  width, never past the mapping) and use volatile accesses, because the memory
  may be device memory. `fill` and `write_row` return the rectangle they
  actually changed.
- **`DisplayDevice`**: what a driver provides: `mode()`, `scanout()` and
  `flush(rect)`, meaning "this rectangle changed". Flush only what changed.
- **`DamageList<N>`**: a fixed-size list of changed rectangles for a frame.
  Overlapping or touching rectangles merge; when the list is full, the new one
  merges into the rectangle that grows least. It never allocates and never
  loses damage. `flush_to(device)` sends them and keeps any not yet sent if the
  device fails.
- **`GopDisplay`**: the firmware framebuffer as a `DisplayDevice`. Its
  `flush` does nothing, because the hardware already scans that memory out.

## For the desktop

The desktop can move to this interface without any visible change: wrap the
handoff framebuffer in `GopDisplay`, draw, record what changed in a
`DamageList`, and flush it at the end of each frame. On the GOP framebuffer
flushing is free; on virtio-gpu it becomes the copy to the screen, so drawing
only what changed is what keeps later drivers fast. The C helpers
`starstruck_rust_display_mode_valid` and `starstruck_rust_display_encode` let
C code use the same rules in the meantime.

## Tests

- Rust host tests (`cargo test ... drivers::display`): mode rules, encoding,
  rectangle maths, damage merging, clipped scanout writes, error handling.
- `make test-x64-display`: a C test that checks the Rust mode rules against
  `starstruck_framebuffer_validate` over 200,000 generated framebuffer
  descriptions, and the Rust pixel encoding against what `renderer2d.c`
  writes, for RGBX8, BGRX8, RGB565 and a 10-bit bitmask format.

## Limits

- One scanout, 32-bit pixels only, no mode changes, no page flipping or
  vertical-sync yet. These come with virtio-gpu.
- No driver behind this interface sends data anywhere.
