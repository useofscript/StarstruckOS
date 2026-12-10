#include <assert.h>
#include <stdint.h>
#include "framebuffer.h"

static struct starstruck_framebuffer_info valid_info(void)
{
    struct starstruck_framebuffer_info info = {
        0xE0000000ULL, 1920ULL * 1080ULL * 4ULL,
        1920U, 1080U, 1920U, STARSTRUCK_PIXEL_FORMAT_BGRX8,
        0U, 0U, 0U, 0U
    };
    return info;
}

int main(void)
{
    struct starstruck_framebuffer_info info = valid_info();
    struct starstruck_framebuffer_mapping mapping;

    assert(starstruck_framebuffer_validate(&info));
    assert(starstruck_framebuffer_mapping_range(&info, &mapping));
    assert(mapping.physical_base == info.physical_base);
    assert((mapping.byte_size % STARSTRUCK_FRAMEBUFFER_PAGE_SIZE) == 0U);
    assert(mapping.byte_size >= info.byte_size);

    info.pixels_per_scanline = info.width - 1U;
    assert(!starstruck_framebuffer_validate(&info));
    info = valid_info();
    info.byte_size = 1U;
    assert(!starstruck_framebuffer_validate(&info));
    info = valid_info();
    info.physical_base = 0xE0000001ULL;
    assert(!starstruck_framebuffer_validate(&info));
    info = valid_info();
    info.pixel_format = STARSTRUCK_PIXEL_FORMAT_UNKNOWN;
    assert(!starstruck_framebuffer_validate(&info));
    info = valid_info();
    info.pixel_format = STARSTRUCK_PIXEL_FORMAT_BITMASK;
    info.red_mask = 0x00FF0000U;
    info.green_mask = 0x0000FF00U;
    info.blue_mask = 0x000000FFU;
    info.reserved_mask = 0x000000FFU;
    assert(!starstruck_framebuffer_validate(&info));
    info.reserved_mask = 0xFF000000U;
    assert(starstruck_framebuffer_validate(&info));
    return 0;
}
