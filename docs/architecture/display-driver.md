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

## virtio-gpu (QEMU)

`rust/kernel/src/virtio/gpu.rs` is the first driver behind this interface
that needs `flush`. It drives QEMU's virtual graphics card in 2D mode only:

- It accepts no optional features (no 3D, no EDID) and uses one polled
  control queue of 8 entries, one command at a time, every wait bounded.
- It asks the device for its preferred size, then picks the largest mode
  that fits in the memory the kernel offers (`choose_mode`), so it never
  needs more RAM than it was given. One resource, BGRX8 (the GOP byte
  order), backed by one contiguous region that the CPU draws into.
- `flush(rect)` sends TRANSFER_TO_HOST_2D and RESOURCE_FLUSH for just that
  rectangle, so a small change costs a small copy.
- `shutdown` resets the device, which stops all DMA, before any memory is
  freed. Every response type and length is checked.

Memory: two 4 KiB pages plus the frame (`width * height * 4`, about 3 MiB at
1024x768).

At boot the desktop moves onto the first virtio-gpu device
(`move_screen_to_virtio_gpu` in `kernel/x86_64/kernel.c`, entry points
`starstruck_rust_virtio_gpu_screen_open`, `_flush` and `_close`). The kernel
gives the card one frame the size of the GOP screen (about 4 MiB at
1280x800), copies the boot splash into it and points the desktop's screen
renderer at that frame. The drawing code is unchanged: it still draws into
its back buffer and copies rows to the screen. After each copy, and after
each cursor move, the kernel tells the card which rectangle changed
(`screen_show`), so only that part is sent.

The GOP framebuffer stays as the fallback. The kernel keeps using it when
there is no virtio-gpu card, when the screen's layout is not BGRX8 with no
row padding, or when the card refuses to start. If a flush fails later, the
kernel copies the current frame back to the GOP framebuffer, closes the card
and carries on there. If the card will not reset, its frame and DMA pages are
kept out of use instead of being freed.

RAM: the extra frame is only allocated when a card is found and used. Machines
without virtio-gpu (including the perf-budget run) pay nothing.

## Tests

- Rust host tests (`cargo test ... drivers::display`): mode rules, encoding,
  rectangle maths, damage merging, clipped scanout writes, error handling.
- Rust host tests (`cargo test ... virtio::gpu`): the virtio-gpu driver
  against a simulated device that keeps its own copy of the picture, so the
  tests check what would be shown, plus mode choice, device errors, a
  silent device and bad memory.
- QEMU boot (`make test-uefi`, refusal run with `-device virtio-gpu-pci`):
  the kernel must print that the display moved to virtio-gpu, and must not
  print that it fell back. This proves QEMU accepted every command; nobody
  looks at the pixels, which is what the host tests are for.
- `make test-x64-display`: a C test that checks the Rust mode rules against
  `starstruck_framebuffer_validate` over 200,000 generated framebuffer
  descriptions, and the Rust pixel encoding against what `renderer2d.c`
  writes, for RGBX8, BGRX8, RGB565 and a 10-bit bitmask format.

## Limits

- One scanout, 32-bit pixels only, no mode changes, no page flipping or
  vertical-sync yet.
- No driver behind this interface sends data anywhere.
