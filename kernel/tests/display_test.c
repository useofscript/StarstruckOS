/*
 * Checks the Rust display interface against the C code it must agree with:
 * mode validation against the bootloader's starstruck_framebuffer_validate,
 * and pixel encoding against what renderer2d.c writes.
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include "display.h"
#include "framebuffer.h"
#include "renderer2d.h"

_Static_assert(sizeof(struct starstruck_framebuffer_info) == 48, "framebuffer info ABI");

static uint64_t state = 0x9E3779B97F4A7C15ULL;

static uint64_t next(void)
{
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return state;
}

static uint32_t pick_u32(const uint32_t *choices, uint32_t count)
{
    return choices[next() % count];
}

static uint64_t pick_u64(const uint64_t *choices, uint32_t count)
{
    return choices[next() % count];
}

#define COUNT(a) ((uint32_t)(sizeof(a) / sizeof((a)[0])))

static struct starstruck_framebuffer_info random_info(void)
{
    static const uint64_t bases[] = {
        0U, 0x1000U, 0x1001U, 0x80000000U, 0xE0000000U,
        0x00007FFFFFFFF000ULL, 0x0000800000000000ULL, 0xFFFFFFFFFFFFF000ULL};
    static const uint32_t sizes[] = {
        0U, 1U, 640U, 1024U, 4096U, 16384U, 16385U, 32768U, 32769U, UINT32_MAX};
    static const uint32_t formats[] = {0U, 1U, 2U, 3U, 3U, 3U, 4U, UINT32_MAX};
    static const uint32_t masks[] = {
        0U, 0xFFU, 0xFF00U, 0xFF0000U, 0xFF000000U, 0xF800U, 0x07E0U, 0x001FU,
        0x1FF00U, 0x80U, UINT32_MAX};
    struct starstruck_framebuffer_info value;
    uint64_t needed;
    value.physical_base = pick_u64(bases, COUNT(bases));
    value.width = pick_u32(sizes, COUNT(sizes));
    value.height = pick_u32(sizes, COUNT(sizes));
    value.pixels_per_scanline = (next() & 1U) ? value.width : pick_u32(sizes, COUNT(sizes));
    needed = (uint64_t)value.pixels_per_scanline * value.height * 4U;
    switch (next() % 5U) {
    case 0: value.byte_size = needed; break;
    case 1: value.byte_size = needed - 4U; break;
    case 2: value.byte_size = needed + 4096U; break;
    case 3: value.byte_size = UINT64_MAX; break;
    default: value.byte_size = next(); break;
    }
    value.pixel_format = pick_u32(formats, COUNT(formats));
    value.red_mask = pick_u32(masks, COUNT(masks));
    value.green_mask = pick_u32(masks, COUNT(masks));
    value.blue_mask = pick_u32(masks, COUNT(masks));
    value.reserved_mask = pick_u32(masks, COUNT(masks));
    return value;
}

static void validation_matches_bootloader(void)
{
    uint32_t i, accepted = 0U;
    assert(starstruck_rust_display_mode_valid(NULL) == 0U);
    for (i = 0U; i < 200000U; ++i) {
        struct starstruck_framebuffer_info value = random_info();
        int c = starstruck_framebuffer_validate(&value);
        uint32_t rust = starstruck_rust_display_mode_valid(&value);
        if ((uint32_t)c != rust) {
            fprintf(stderr, "mismatch: base %llx size %llx %ux%u stride %u fmt %u masks %x %x %x %x: C %d Rust %u\n",
                (unsigned long long)value.physical_base, (unsigned long long)value.byte_size,
                value.width, value.height, value.pixels_per_scanline, value.pixel_format,
                value.red_mask, value.green_mask, value.blue_mask, value.reserved_mask, c, rust);
            assert(0);
        }
        accepted += rust;
    }
    /* The generator must exercise both answers. */
    assert(accepted > 1000U);
    assert(accepted < 199000U);
}

static void check_encoding(struct starstruck_framebuffer_info value)
{
    static uint32_t pixels[64U * 48U];
    struct starstruck_renderer2d renderer;
    uint32_t i;
    assert(starstruck_renderer2d_init(&renderer, pixels, sizeof(pixels), &value));
    for (i = 0U; i < 4096U; ++i) {
        uint32_t rgb = (uint32_t)next() & 0x00FFFFFFU;
        uint32_t rust = 0U;
        if (i < 3U) rgb = i == 0U ? 0U : (i == 1U ? 0x00FFFFFFU : 0x00808080U);
        pixels[0] = 0xDEADBEEFU;
        starstruck_renderer2d_pixel(&renderer, 0, 0, rgb);
        assert(starstruck_rust_display_encode(&value, rgb, &rust) == 1U);
        assert(rust == pixels[0]);
    }
}

static void encoding_matches_renderer(void)
{
    struct starstruck_framebuffer_info value = {
        0xE0000000ULL, 64ULL * 48ULL * 4ULL, 64U, 48U, 64U,
        STARSTRUCK_PIXEL_FORMAT_BGRX8, 0U, 0U, 0U, 0U};
    uint32_t out = 7U;
    check_encoding(value);
    value.pixel_format = STARSTRUCK_PIXEL_FORMAT_RGBX8;
    check_encoding(value);
    value.pixel_format = STARSTRUCK_PIXEL_FORMAT_BITMASK;
    value.red_mask = 0xF800U;
    value.green_mask = 0x07E0U;
    value.blue_mask = 0x001FU;
    check_encoding(value);
    value.red_mask = 0x3FF00000U;
    value.green_mask = 0x000FFC00U;
    value.blue_mask = 0x000003FFU;
    value.reserved_mask = 0xC0000000U;
    check_encoding(value);
    value.pixel_format = 9U;
    assert(starstruck_rust_display_encode(&value, 0x00FFFFFFU, &out) == 0U);
    assert(out == 7U);
}

int main(void)
{
    validation_matches_bootloader();
    encoding_matches_renderer();
    puts("display interface parity tests passed");
    return 0;
}
