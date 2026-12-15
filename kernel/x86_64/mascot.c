#include "mascot.h"

int starstruck_sprite_valid(const struct starstruck_sprite *sprite)
{
    uint32_t offset = 0U, row, column;

    if (sprite == 0 || sprite->palette == 0 || sprite->runs == 0 ||
        sprite->width == 0U || sprite->height == 0U ||
        sprite->palette_count == 0U || sprite->palette_count > 256U)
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
    int32_t bottom;

    if (!starstruck_sprite_draw(renderer, sprite, x, y))
        return 0;
    if (reflect_rows > sprite->height)
        reflect_rows = sprite->height;
    if ((int64_t)y + sprite->height + gap + reflect_rows > INT32_MAX)
        return 1;
    bottom = y + (int32_t)sprite->height;
    starstruck_renderer2d_reflect(renderer, x, bottom, sprite->width,
        bottom + (int32_t)gap, reflect_rows, start_alpha);
    return 1;
}
