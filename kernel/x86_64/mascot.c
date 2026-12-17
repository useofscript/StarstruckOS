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
