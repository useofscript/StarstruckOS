#ifndef STARSTRUCK_X64_DISPLAY_H
#define STARSTRUCK_X64_DISPLAY_H

#include <stdint.h>
#include "boot_info.h"

/*
 * Display driver interface helpers, implemented in
 * rust/kernel/src/drivers/display.rs. The full interface (modes, scanout
 * buffer, damage flushes) is Rust; see docs/architecture/display-driver.md.
 * These exports let C code use the same mode rules and pixel encoding.
 */

/* 1 if `info` describes a valid mode (same rules as
 * starstruck_framebuffer_validate), else 0. Never writes. */
uint32_t starstruck_rust_display_mode_valid(const struct starstruck_framebuffer_info *info);

/* Converts 0x00RRGGBB to `info`'s pixel format, rounding like renderer2d.c.
 * Returns 1 and writes *pixel_out, or 0 and writes nothing. */
uint32_t starstruck_rust_display_encode(
    const struct starstruck_framebuffer_info *info, uint32_t rgb, uint32_t *pixel_out);

#endif
