#include <assert.h>
#include <stdint.h>
#include "compositor.h"

static struct starstruck_framebuffer_info make_info(void)
{
    struct starstruck_framebuffer_info info = {
        0xE0000000ULL, 64ULL * 48ULL * 4ULL,
        64U, 48U, 64U, STARSTRUCK_PIXEL_FORMAT_BGRX8,
        0U, 0U, 0U, 0U
    };
    return info;
}

int main(void)
{
    uint32_t framebuffer[64U * 48U] = {0U};
    uint32_t red_pixels[20U * 20U];
    uint32_t green_pixels[20U * 20U];
    uint32_t blue_pixels[10U * 10U];
    struct starstruck_framebuffer_info info = make_info();
    struct starstruck_renderer2d renderer;
    struct starstruck_compositor compositor;
    struct starstruck_surface red = {
        red_pixels, 20U * 20U, 20U, 20U, 20U, 10, 10, 255U
    };
    struct starstruck_surface green = {
        green_pixels, 20U * 20U, 20U, 20U, 20U, 15, 15, 255U
    };
    struct starstruck_surface blue = {
        blue_pixels, 10U * 10U, 10U, 10U, 10U, -5, -5, 255U
    };
    uint64_t red_id, green_id, blue_id;
    size_t i;

    for (i = 0U; i < 20U * 20U; ++i) {
        red_pixels[i] = 0xFFFF0000U;
        green_pixels[i] = 0x8000FF00U;
    }
    for (i = 0U; i < 10U * 10U; ++i) blue_pixels[i] = 0xFF0000FFU;

    assert(starstruck_renderer2d_init(&renderer, framebuffer,
        sizeof(framebuffer), &info));
    starstruck_compositor_init(&compositor);
    assert(starstruck_compositor_add(&compositor, &red, &red_id));
    assert(starstruck_compositor_add(&compositor, &green, &green_id));
    assert(starstruck_compositor_validate(&compositor));

    starstruck_renderer2d_fill(&renderer, 0, 0, 64U, 48U, 0x000000U);
    assert(starstruck_compositor_present(&compositor, &renderer));
    assert(framebuffer[16U * 64U + 16U] == 0x007F8000U);

    assert(starstruck_compositor_raise(&compositor, red_id));
    starstruck_renderer2d_fill(&renderer, 0, 0, 64U, 48U, 0x000000U);
    assert(starstruck_compositor_present(&compositor, &renderer));
    assert(framebuffer[16U * 64U + 16U] == 0x00FF0000U);

    assert(starstruck_compositor_remove(&compositor, red_id));
    assert(starstruck_compositor_remove(&compositor, green_id));
    assert(!starstruck_compositor_remove(&compositor, red_id));
    assert(starstruck_compositor_add(&compositor, &blue, &blue_id));
    starstruck_renderer2d_fill(&renderer, 0, 0, 64U, 48U, 0x000000U);
    assert(starstruck_compositor_present(&compositor, &renderer));
    assert(framebuffer[0] == 0x000000FFU);
    assert(starstruck_compositor_remove(&compositor, blue_id));
    assert(starstruck_compositor_validate(&compositor));

    blue.pixel_count = 1U;
    assert(!starstruck_compositor_add(&compositor, &blue, &blue_id));
    assert(!starstruck_compositor_present(0, &renderer));

    {
        struct starstruck_framebuffer_info huge_info = make_info();
        struct starstruck_renderer2d huge_renderer = {0};
        struct starstruck_surface huge_surface = {
            blue_pixels, 16384ULL * 16384ULL,
            16384U, 16384U, 16384U, 0, 0, 255U
        };
        huge_info.width = 16384U;
        huge_info.height = 16384U;
        huge_info.pixels_per_scanline = 16384U;
        huge_info.byte_size = 16384ULL * 16384ULL * 4ULL;
        huge_renderer.pixels = framebuffer;
        huge_renderer.info = &huge_info;
        huge_renderer.mapped_bytes = huge_info.byte_size;
        assert(starstruck_compositor_add(&compositor, &huge_surface, &blue_id));
        assert(!starstruck_compositor_present(&compositor, &huge_renderer));
    }
    return 0;
}
