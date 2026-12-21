#include "mascot.h"

int starstruck_sprite_valid(const struct starstruck_sprite *sprite)
{
    uint32_t offset = 0U, row, column;

    if (sprite == 0 || sprite->palette == 0 || sprite->runs == 0 ||
        sprite->width == 0U || sprite->height == 0U ||
        sprite->palette_count == 0U || sprite->palette_count > 256U ||
        sprite->height > STARSTRUCK_MASCOT_MAX_HEIGHT)
        return 0;
    for (row = 0U; row < sprite->height; ++row) {
        column = 0U;
        while (column < sprite->width) {
            uint8_t length, index;
            if (offset + 2U > sprite->run_bytes)
                return 0;
            length = sprite->runs[offset];
            index = sprite->runs[offset + 1U];
            offset += 2U;
            if (length == 0U || index >= sprite->palette_count ||
                column + length > sprite->width)
                return 0;
            column += length;
        }
    }
    return offset == sprite->run_bytes;
}

int starstruck_sprite_draw(
    struct starstruck_renderer2d *renderer,
    const struct starstruck_sprite *sprite, int32_t x, int32_t y)
{
    uint32_t offset = 0U, row, column;

    if (renderer == 0 || !starstruck_sprite_valid(sprite))
        return 0;
    for (row = 0U; row < sprite->height; ++row) {
        column = 0U;
        while (column < sprite->width) {
            uint8_t length = sprite->runs[offset];
            uint8_t index = sprite->runs[offset + 1U];
            offset += 2U;
            if (index != 0U) {
                uint32_t argb = sprite->palette[index];
                uint8_t alpha = (uint8_t)(argb >> 24);
                if (alpha == 255U)
                    starstruck_renderer2d_fill(renderer, x + (int32_t)column,
                        y + (int32_t)row, length, 1U, argb & 0xFFFFFFU);
                else if (alpha != 0U)
                    starstruck_renderer2d_blend(renderer, x + (int32_t)column,
                        y + (int32_t)row, length, 1U, argb & 0xFFFFFFU, alpha);
            }
            column += length;
        }
    }
    return 1;
}

int starstruck_sprite_draw_hovering(
    struct starstruck_renderer2d *renderer,
    const struct starstruck_sprite *sprite, int32_t x, int32_t y,
    uint32_t gap, uint32_t reflect_rows, uint8_t start_alpha)
{
    uint32_t row_offsets[STARSTRUCK_MASCOT_MAX_HEIGHT];
    uint32_t offset = 0U, row, column, r;
    int64_t bottom;

    if (!starstruck_sprite_draw(renderer, sprite, x, y))
        return 0;
    if (reflect_rows > sprite->height)
        reflect_rows = sprite->height;
    if (reflect_rows == 0U || start_alpha == 0U)
        return 1;

    /* Index each encoded row once. Reflection must use Fyxa's sprite pixels,
     * not a framebuffer rectangle that may contain text or other windows. */
    for (row = 0U; row < sprite->height; ++row) {
        row_offsets[row] = offset;
        column = 0U;
        while (column < sprite->width) {
            uint8_t length = sprite->runs[offset];
            offset += 2U;
            column += length;
        }
    }

    bottom = (int64_t)y + sprite->height;
    if (bottom > INT32_MAX || bottom < INT32_MIN)
        return 1;
    for (r = 0U; r < reflect_rows; ++r) {
        uint32_t source_row = (uint32_t)sprite->height - 1U - r;
        uint64_t remaining = (uint64_t)reflect_rows - r;
        uint8_t fade = (uint8_t)(((uint64_t)start_alpha * remaining * remaining) /
            ((uint64_t)reflect_rows * reflect_rows));
        int64_t dest_y = bottom + gap + r;
        if (dest_y > INT32_MAX)
            break;
        if (fade == 0U)
            continue;
        offset = row_offsets[source_row];
        column = 0U;
        while (column < sprite->width) {
            uint8_t length = sprite->runs[offset];
            uint8_t index = sprite->runs[offset + 1U];
            offset += 2U;
            if (index != 0U) {
                uint32_t argb = sprite->palette[index];
                uint8_t source_alpha = (uint8_t)(argb >> 24);
                uint8_t alpha = (uint8_t)(((uint32_t)source_alpha * fade) / 255U);
                int64_t dest_x = (int64_t)x + column;
                if (alpha != 0U && dest_x >= INT32_MIN && dest_x <= INT32_MAX)
                    starstruck_renderer2d_blend(renderer, (int32_t)dest_x,
                        (int32_t)dest_y, length, 1U, argb & 0xFFFFFFU, alpha);
            }
            column += length;
        }
    }
    return 1;
}

/* Colour of the contact shadow: the deep navy of the desktop's ink. */
#define FLOOR_SHADOW_RGB 0x0A1630U
/* How many columns each side the floor line is smoothed over. */
#define FLOOR_SMOOTH 4

int starstruck_sprite_draw_on_floor(
    struct starstruck_renderer2d *renderer,
    const struct starstruck_sprite *sprite, int32_t x, int32_t y,
    uint32_t reflect_rows, uint8_t start_alpha)
{
    /* Shadow strength for the first rows under her outline. */
    static const uint8_t shadow_rows[3] = { 46U, 22U, 8U };
    uint8_t lowest[STARSTRUCK_MASCOT_MAX_WIDTH];
    uint8_t reflects[STARSTRUCK_MASCOT_MAX_WIDTH];
    uint32_t offset, row, column, i;

    if (renderer == 0 || !starstruck_sprite_valid(sprite) ||
        sprite->width > STARSTRUCK_MASCOT_MAX_WIDTH ||
        sprite->height > STARSTRUCK_MASCOT_MAX_HEIGHT)
        return 0;
    if ((int64_t)y + sprite->height + reflect_rows + 3 > INT32_MAX ||
        (int64_t)x + sprite->width > INT32_MAX)
        return 0;
    if (reflect_rows > sprite->height)
        reflect_rows = sprite->height;

    /* Where her outline ends in each column (255 = nothing there). Her
     * outline is the floor: a pose is not flat (a hand can hang lower than
     * her legs), so mirroring every column about one line would leave a
     * see-through band between her body and its reflection. */
    for (column = 0U; column < sprite->width; ++column)
        lowest[column] = 255U;
    offset = 0U;
    for (row = 0U; row < sprite->height; ++row) {
        column = 0U;
        while (column < sprite->width) {
            uint8_t length = sprite->runs[offset];
            uint8_t index = sprite->runs[offset + 1U];
            offset += 2U;
            if (index != 0U && (sprite->palette[index] >> 24) >= 96U)
                for (i = 0U; i < length; ++i)
                    lowest[column + i] = (uint8_t)row;
            column += length;
        }
    }

    /* Smooth the floor into the lower envelope of her outline, so a thin
     * part that ends higher up (an ear's edge, a gap between fingers) does
     * not get a stray little reflection of its own. */
    {
        uint8_t raw[STARSTRUCK_MASCOT_MAX_WIDTH];
        for (column = 0U; column < sprite->width; ++column)
            raw[column] = lowest[column];
        for (column = 0U; column < sprite->width; ++column) {
            int32_t d;
            uint8_t best = 255U;
            if (raw[column] == 255U)
                continue;
            for (d = -FLOOR_SMOOTH; d <= FLOOR_SMOOTH; ++d) {
                int32_t c = (int32_t)column + d;
                if (c < 0 || c >= (int32_t)sprite->width || raw[c] == 255U)
                    continue;
                if (best == 255U || raw[c] > best)
                    best = raw[c];
            }
            lowest[column] = best;
            /* A column that ends well above the floor (the tip of a toe, an
             * ear's edge) is in the air: its mirror image would land as
             * loose specks, so only the floor shadow goes under it. */
            reflects[column] = (uint8_t)((uint32_t)best - raw[column] <= 2U);
        }
    }

    /* A soft contact shadow right under her outline. */
    for (column = 0U; column < sprite->width; ++column) {
        if (lowest[column] == 255U)
            continue;
        for (i = 0U; i < 3U; ++i)
            starstruck_renderer2d_blend(renderer, x + (int32_t)column,
                y + (int32_t)lowest[column] + 1 + (int32_t)i, 1U, 1U,
                FLOOR_SHADOW_RGB, shadow_rows[i]);
    }

    if (!starstruck_sprite_draw(renderer, sprite, x, y))
        return 0;
    if (reflect_rows == 0U || start_alpha == 0U)
        return 1;

    /* Her reflection, column by column, mirrored about the row where that
     * column of her ends: it starts on the very next row (no gap), brightest
     * where she touches and fading out over `reflect_rows` rows. Only her
     * own pixels are reflected, never what is behind her. */
    offset = 0U;
    for (row = 0U; row < sprite->height; ++row) {
        column = 0U;
        while (column < sprite->width) {
            uint8_t length = sprite->runs[offset];
            uint8_t index = sprite->runs[offset + 1U];
            offset += 2U;
            if (index != 0U) {
                uint32_t argb = sprite->palette[index];
                for (i = 0U; i < length; ++i) {
                    uint32_t c = column + i, depth, left;
                    uint8_t alpha;
                    if (lowest[c] == 255U || !reflects[c] || row > lowest[c])
                        continue;
                    depth = (uint32_t)lowest[c] - row;      /* 0 = touching */
                    if (depth >= reflect_rows)
                        continue;
                    left = reflect_rows - depth;
                    alpha = (uint8_t)(((uint64_t)(argb >> 24) * start_alpha * left * left) /
                        (255ULL * reflect_rows * reflect_rows));
                    if (alpha != 0U)
                        starstruck_renderer2d_blend(renderer, x + (int32_t)c,
                            y + (int32_t)lowest[c] + 1 + (int32_t)depth, 1U, 1U,
                            argb & 0xFFFFFFU, alpha);
                }
            }
            column += length;
        }
    }
    return 1;
}
