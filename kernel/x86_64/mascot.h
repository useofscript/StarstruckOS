#ifndef STARSTRUCK_X86_64_MASCOT_H
#define STARSTRUCK_X86_64_MASCOT_H

#include <stdint.h>
#include "renderer2d.h"

#define STARSTRUCK_MASCOT_MAX_HEIGHT 256U

/*
 * Fyxa, the StarstruckOS mascot (docs/brand/FYXA.md).
 *
 * Her pictures are Script's own art (assets/brand/fyxa), cut out of their
 * backgrounds and turned into run-length sprites by
 * scripts/brand/fyxa_sprite.py. Each row is a list of
 * (length, palette index) byte pairs; index 0 is clear. A palette entry is
 * 0xAARRGGBB. The tables are const, so they live in the kernel image's
 * read-only data and nothing is decoded into RAM: drawing walks the runs and
 * fills or blends each one straight into the frame.
 */
struct starstruck_sprite {
    uint16_t width;
    uint16_t height;
    uint16_t palette_count;
    const uint32_t *palette;
    const uint8_t *runs;
    uint32_t run_bytes;
};

/* Waving hello, cropped at the waist (Script's pick): the welcome window (135 x 150). */
extern const struct starstruck_sprite starstruck_mascot_welcome;
/* Lying on her side, from Script's picture: Settings > About (137 x 76). */
extern const struct starstruck_sprite starstruck_mascot_about;
/* Standing with open hands (Script's pick): the Fyxa page in Settings (101 x 200). */
extern const struct starstruck_sprite starstruck_mascot_standing;
/* Holding a wrench (Script's pick), cropped below her hand on her hip:
 * Settings > Updates, peeking up from the bottom corner (46 x 56). */
extern const struct starstruck_sprite starstruck_mascot_wrench;
/* The same head icon for small icon spots (20 x 24). */
extern const struct starstruck_sprite starstruck_mascot_badge;

/*
 * Check that a sprite's runs are well formed: every run is 1..255 long,
 * every index is in the palette, and the runs fill each row exactly. Returns
 * 1 when it is safe to draw. Drawing checks this as it goes as well.
 */
int starstruck_sprite_valid(const struct starstruck_sprite *sprite);

/*
 * Draw a sprite with its top-left corner at (x, y). Clear runs are skipped,
 * opaque runs are filled and soft edges are blended, so the result honours
 * the renderer's clip rectangle like every other drawing call. Returns 0 and
 * draws nothing when the sprite is malformed.
 */
int starstruck_sprite_draw(
    struct starstruck_renderer2d *renderer,
    const struct starstruck_sprite *sprite, int32_t x, int32_t y);

/*
 * Draw a sprite so it seems to hover: the sprite at (x, y), then a gap of
 * `gap` pixels, then a vertically mirrored copy of the sprite's own non-clear
 * pixels fading out over `reflect_rows` rows. Transparent parts remain
 * transparent, so the background and UI behind the sprite are never reflected.
 */
int starstruck_sprite_draw_hovering(
    struct starstruck_renderer2d *renderer,
    const struct starstruck_sprite *sprite, int32_t x, int32_t y,
    uint32_t gap, uint32_t reflect_rows, uint8_t start_alpha);

#endif
