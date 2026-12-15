#ifndef STARSTRUCK_X86_64_FONT_H
#define STARSTRUCK_X86_64_FONT_H

#include <stdint.h>

/*
 * Pre-drawn UI fonts (docs/architecture/desktop-fonts.md). The tables in
 * font_atlas.h are made at build time by scripts/gen-font-atlas.py, so the
 * kernel only copies small anti-aliased pictures: no font engine, no heap.
 *
 * Each glyph is a box of width x height coverage values, 4 bits each (0 is
 * empty, 15 is solid), packed two per byte, high nibble first, every row
 * starting on a new byte. `left` is how far the box starts right of the pen
 * and `top` how far its first row is above the baseline.
 */
struct starstruck_font_glyph {
    uint8_t advance;
    int8_t left;
    int8_t top;
    uint8_t width;
    uint8_t height;
    uint8_t reserved;
    uint16_t offset;
};

struct starstruck_font_face {
    uint8_t pixel_size;
    uint8_t cap_height;
    uint8_t ascent;
    uint8_t descent;
    const struct starstruck_font_glyph *glyphs;
    const uint8_t *bits;
};

/* Glyphs cover U+0020-U+007E, then U+00A0-U+00FF. */
#define STARSTRUCK_FONT_GLYPH_COUNT 191U

/* The table index for a code point, or the '?' glyph when there is none. */
static inline uint32_t starstruck_font_index(uint32_t codepoint)
{
    if (codepoint >= 32U && codepoint <= 126U) return codepoint - 32U;
    if (codepoint >= 160U && codepoint <= 255U) return 95U + codepoint - 160U;
    return (uint32_t)'?' - 32U;
}

#endif
