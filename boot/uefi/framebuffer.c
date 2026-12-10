#include <stddef.h>
#include "framebuffer.h"

int starstruck_framebuffer_validate(const struct starstruck_framebuffer_info *info)
{
    uint64_t pixels, required, end;
    if (info == 0 || info->physical_base == 0U || info->byte_size == 0U ||
        (info->physical_base % STARSTRUCK_FRAMEBUFFER_PAGE_SIZE) != 0U ||
        info->width == 0U || info->height == 0U ||
        info->width > 16384U || info->height > 16384U ||
        info->pixels_per_scanline < info->width ||
        info->pixels_per_scanline > 32768U ||
        info->physical_base >= STARSTRUCK_FRAMEBUFFER_LOWER_CANONICAL_LIMIT ||
        info->byte_size > UINT64_MAX - info->physical_base)
        return 0;

    end = info->physical_base + info->byte_size;
    if (end > STARSTRUCK_FRAMEBUFFER_LOWER_CANONICAL_LIMIT)
        return 0;

    pixels = (uint64_t)info->pixels_per_scanline * (uint64_t)info->height;
    if (pixels > UINT64_MAX / 4U)
        return 0;
    required = pixels * 4U;
    if (required > info->byte_size)
        return 0;

    if (info->pixel_format == STARSTRUCK_PIXEL_FORMAT_RGBX8 ||
        info->pixel_format == STARSTRUCK_PIXEL_FORMAT_BGRX8)
        return 1;

    if (info->pixel_format == STARSTRUCK_PIXEL_FORMAT_BITMASK) {
        uint32_t masks[4];
        size_t i, j;
        masks[0] = info->red_mask;
        masks[1] = info->green_mask;
        masks[2] = info->blue_mask;
        masks[3] = info->reserved_mask;
        if (masks[0] == 0U || masks[1] == 0U || masks[2] == 0U)
            return 0;
        for (i = 0U; i < 4U; ++i) {
            for (j = i + 1U; j < 4U; ++j) {
                if ((masks[i] & masks[j]) != 0U)
                    return 0;
            }
        }
        return 1;
    }
    return 0;
}

int starstruck_framebuffer_mapping_range(
    const struct starstruck_framebuffer_info *info,
    struct starstruck_framebuffer_mapping *mapping)
{
    uint64_t rounded;
    if (mapping == 0 || !starstruck_framebuffer_validate(info))
        return 0;
    if (info->byte_size > UINT64_MAX - (STARSTRUCK_FRAMEBUFFER_PAGE_SIZE - 1U))
        return 0;
    rounded = (info->byte_size + STARSTRUCK_FRAMEBUFFER_PAGE_SIZE - 1U) &
        ~(STARSTRUCK_FRAMEBUFFER_PAGE_SIZE - 1U);
    if (rounded == 0U || rounded > UINT64_MAX - info->physical_base ||
        info->physical_base + rounded > STARSTRUCK_FRAMEBUFFER_LOWER_CANONICAL_LIMIT)
        return 0;
    mapping->physical_base = info->physical_base;
    mapping->byte_size = rounded;
    return 1;
}
