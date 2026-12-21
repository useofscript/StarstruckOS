#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mascot.h"

#define SCREEN_W 320U
#define SCREEN_H 240U

static struct starstruck_framebuffer_info screen_info(void)
{
    struct starstruck_framebuffer_info value = {
        0xE0000000ULL, (uint64_t)SCREEN_W * SCREEN_H * 4ULL,
        SCREEN_W, SCREEN_H, SCREEN_W, STARSTRUCK_PIXEL_FORMAT_BGRX8,
        0U, 0U, 0U, 0U
    };
    return value;
}

static uint32_t art_bytes(const struct starstruck_sprite *sprite)
{
    return (uint32_t)sprite->palette_count * 4U + sprite->run_bytes;
}

static void test_art_is_well_formed(void)
{
    assert(starstruck_sprite_valid(&starstruck_mascot_welcome));
    assert(starstruck_sprite_valid(&starstruck_mascot_about));
    assert(starstruck_sprite_valid(&starstruck_mascot_standing));
    assert(starstruck_sprite_valid(&starstruck_mascot_wrench));
    assert(starstruck_sprite_valid(&starstruck_mascot_badge));
    /* The sizes the layouts were built around (mascot.h). */
    assert(starstruck_mascot_welcome.width == 135U && starstruck_mascot_welcome.height == 150U);
    assert(starstruck_mascot_about.width == 137U && starstruck_mascot_about.height == 76U);
    assert(starstruck_mascot_standing.width == 104U && starstruck_mascot_standing.height == 160U);
    assert(starstruck_mascot_wrench.width == 46U && starstruck_mascot_wrench.height == 56U);
    assert(starstruck_mascot_badge.width == 20U && starstruck_mascot_badge.height == 24U);
    /* Keep all of Fyxa's in-OS art small: under 48 KiB of read-only data,
     * read straight from the kernel image and never copied into RAM. (Was
     * 40 KiB; raised for the standing and wrench poses Script asked for.
     * The sharper encoder brought the total down to about 36 KB.) */
    assert(art_bytes(&starstruck_mascot_welcome) + art_bytes(&starstruck_mascot_about) +
        art_bytes(&starstruck_mascot_standing) + art_bytes(&starstruck_mascot_wrench) +
        art_bytes(&starstruck_mascot_badge) < 48U * 1024U);
}

/* Does this row of the sprite draw anything? */
static int row_has_ink(const struct starstruck_sprite *sprite, uint32_t want)
{
    uint32_t offset = 0U, row, column;
    for (row = 0U; row < sprite->height; ++row)
        for (column = 0U; column < sprite->width; offset += 2U) {
            if (row == want && sprite->runs[offset + 1U] != 0U)
                return 1;
            column += sprite->runs[offset];
        }
    return 0;
}

static void test_art_has_no_clear_border(void)
{
    /* Each picture is trimmed to what she covers, so her lowest row is the
     * sprite's last row: the reflection then starts right at her feet, with
     * no see-through gap that would make her look like she floats. */
    const struct starstruck_sprite *all[5] = {
        &starstruck_mascot_welcome, &starstruck_mascot_about,
        &starstruck_mascot_standing, &starstruck_mascot_wrench,
        &starstruck_mascot_badge
    };
    uint32_t i;
    for (i = 0U; i < 5U; ++i) {
        assert(row_has_ink(all[i], 0U));
        assert(row_has_ink(all[i], all[i]->height - 1U));
    }
}

static void test_bad_runs_are_refused(void)
{
    static const uint32_t palette[2] = { 0x00000000U, 0xFF203455U };
    static const uint8_t good[] = { 2, 1, 1, 0,   3, 1 };          /* 3 x 2 */
    static const uint8_t zero_length[] = { 0, 1, 3, 1,   3, 1 };
    static const uint8_t bad_index[] = { 3, 2,   3, 1 };
    static const uint8_t past_row[] = { 4, 1,   2, 1 };
    static const uint8_t short_data[] = { 3, 1 };
    static const uint8_t extra_data[] = { 3, 1,   3, 1,   1, 1 };
    struct starstruck_sprite sprite = { 3U, 2U, 2U, palette, good, sizeof(good) };
    uint32_t pixels[SCREEN_W * SCREEN_H];
    struct starstruck_framebuffer_info info = screen_info();
    struct starstruck_renderer2d renderer;
    uint32_t i;

    assert(starstruck_sprite_valid(&sprite));
    sprite.runs = zero_length; sprite.run_bytes = sizeof(zero_length);
    assert(!starstruck_sprite_valid(&sprite));
    sprite.runs = bad_index; sprite.run_bytes = sizeof(bad_index);
    assert(!starstruck_sprite_valid(&sprite));
    sprite.runs = past_row; sprite.run_bytes = sizeof(past_row);
    assert(!starstruck_sprite_valid(&sprite));
    sprite.runs = short_data; sprite.run_bytes = sizeof(short_data);
    assert(!starstruck_sprite_valid(&sprite));
    sprite.runs = extra_data; sprite.run_bytes = sizeof(extra_data);
    assert(!starstruck_sprite_valid(&sprite));
    assert(!starstruck_sprite_valid(0));

    /* A bad sprite draws nothing at all. */
    memset(pixels, 0, sizeof(pixels));
    assert(starstruck_renderer2d_init(&renderer, pixels, info.byte_size, &info));
    sprite.runs = past_row; sprite.run_bytes = sizeof(past_row);
    assert(starstruck_sprite_draw(&renderer, &sprite, 10, 10) == 0);
    for (i = 0U; i < SCREEN_W * SCREEN_H; ++i)
        assert(pixels[i] == 0U);

    /* The good one: two navy pixels, a gap, then a full navy row. */
    sprite.runs = good; sprite.run_bytes = sizeof(good);
    assert(starstruck_sprite_draw(&renderer, &sprite, 10, 10) == 1);
    assert(pixels[10 * SCREEN_W + 10] == 0x203455U);
    assert(pixels[10 * SCREEN_W + 11] == 0x203455U);
    assert(pixels[10 * SCREEN_W + 12] == 0U);
    assert(pixels[11 * SCREEN_W + 12] == 0x203455U);
    assert(starstruck_sprite_draw(0, &sprite, 10, 10) == 0);
}

static void test_draw_stays_in_its_box_and_clip(void)
{
    const struct starstruck_sprite *fyxa = &starstruck_mascot_welcome;
    struct starstruck_framebuffer_info info = screen_info();
    struct starstruck_renderer2d renderer;
    uint32_t *pixels = calloc(SCREEN_W * SCREEN_H, sizeof(uint32_t));
    uint32_t x, y, drawn = 0U;
    const int32_t left = 40, top = 30;

    assert(pixels != 0);
    assert(starstruck_renderer2d_init(&renderer, pixels, info.byte_size, &info));
    assert(starstruck_sprite_draw(&renderer, fyxa, left, top) == 1);
    for (y = 0U; y < SCREEN_H; ++y)
        for (x = 0U; x < SCREEN_W; ++x)
            if (pixels[y * SCREEN_W + x] != 0U) {
                assert(x >= (uint32_t)left && x < (uint32_t)left + fyxa->width);
                assert(y >= (uint32_t)top && y < (uint32_t)top + fyxa->height);
                ++drawn;
            }
    /* She fills a good part of her box, and the background was cut away:
     * the top corners, beside her ears, are clear. */
    assert(drawn > (uint32_t)fyxa->width * fyxa->height / 3U);
    assert(pixels[top * SCREEN_W + left + fyxa->width - 1U] == 0U);
    assert(pixels[top * SCREEN_W + left] == 0U);

    /* With a clip on her left half, the right half stays untouched. */
    memset(pixels, 0, SCREEN_W * SCREEN_H * sizeof(uint32_t));
    starstruck_renderer2d_set_clip(&renderer, left, top, fyxa->width / 2U, fyxa->height);
    assert(starstruck_sprite_draw(&renderer, fyxa, left, top) == 1);
    starstruck_renderer2d_clear_clip(&renderer);
    for (y = 0U; y < SCREEN_H; ++y)
        for (x = left + fyxa->width / 2U; x < SCREEN_W; ++x)
            assert(pixels[y * SCREEN_W + x] == 0U);

    /* Partly off screen is fine: it is clipped, not refused. */
    assert(starstruck_sprite_draw(&renderer, fyxa, (int32_t)SCREEN_W - 20, -50) == 1);
    free(pixels);
}

static void test_reflection_can_start_right_at_her_feet(void)
{
    /* With no gap, the row under her lowest row is already reflection. */
    const struct starstruck_sprite *fyxa = &starstruck_mascot_standing;
    struct starstruck_framebuffer_info info = screen_info();
    struct starstruck_renderer2d renderer;
    uint32_t *pixels = calloc(SCREEN_W * SCREEN_H, sizeof(uint32_t));
    const int32_t left = 20, top = 10;
    uint32_t x, under = 0U;

    assert(pixels != 0);
    assert(starstruck_renderer2d_init(&renderer, pixels, info.byte_size, &info));
    assert(starstruck_sprite_draw_hovering(&renderer, fyxa, left, top, 0U, 30U, 130U) == 1);
    for (x = 0U; x < fyxa->width; ++x)
        under |= pixels[(uint32_t)(top + (int32_t)fyxa->height) * SCREEN_W + (uint32_t)left + x];
    assert(under != 0U);
    free(pixels);
}

static void test_on_the_floor_her_reflection_touches_her(void)
{
    /* Lying Fyxa: under every column that reaches the floor, the very next
     * row already has her reflection (or shadow), and nothing at all is
     * drawn outside her box or past the reflection. */
    const struct starstruck_sprite *fyxa = &starstruck_mascot_about;
    struct starstruck_framebuffer_info info = screen_info();
    struct starstruck_renderer2d renderer;
    uint32_t *pixels = calloc(SCREEN_W * SCREEN_H, sizeof(uint32_t));
    const int32_t left = 30, top = 20;
    const uint32_t rows = 28U;
    uint32_t x, y, under = 0U;

    assert(pixels != 0);
    assert(starstruck_renderer2d_init(&renderer, pixels, info.byte_size, &info));
    assert(starstruck_sprite_draw_on_floor(&renderer, fyxa, left, top, rows, 150U) == 1);
    for (x = 0U; x < fyxa->width; ++x)
        under |= pixels[(uint32_t)(top + (int32_t)fyxa->height) * SCREEN_W + (uint32_t)left + x];
    assert(under != 0U);
    for (y = 0U; y < SCREEN_H; ++y)
        for (x = 0U; x < SCREEN_W; ++x) {
            uint32_t p = pixels[y * SCREEN_W + x];
            if (x < (uint32_t)left || x >= (uint32_t)left + fyxa->width ||
                y < (uint32_t)top || y >= (uint32_t)top + fyxa->height * 2U + rows)
                assert(p == 0U);
        }
    assert(starstruck_sprite_draw_on_floor(0, fyxa, left, top, rows, 150U) == 0);
    free(pixels);
}

static void test_hovering_leaves_a_gap_then_a_fading_reflection(void)
{
    const struct starstruck_sprite *fyxa = &starstruck_mascot_standing;
    struct starstruck_framebuffer_info info = screen_info();
    struct starstruck_renderer2d renderer;
    uint32_t *pixels = calloc(SCREEN_W * SCREEN_H, sizeof(uint32_t));
    const int32_t left = 20, top = 4;
    const uint32_t gap = 6U, rows = 30U;
    uint32_t x, y, first = 0U, last = 0U;
    int32_t bottom = top + (int32_t)fyxa->height;

    assert(pixels != 0);
    assert(starstruck_renderer2d_init(&renderer, pixels, info.byte_size, &info));
    assert(starstruck_sprite_draw_hovering(&renderer, fyxa, left, top, gap, rows, 120U) == 1);
    for (y = 0U; y < SCREEN_H; ++y)
        for (x = 0U; x < SCREEN_W; ++x) {
            uint32_t p = pixels[y * SCREEN_W + x];
            if ((int32_t)y >= bottom && (int32_t)y < bottom + (int32_t)gap)
                assert(p == 0U);                     /* the hover gap */
            if ((int32_t)y >= bottom + (int32_t)(gap + rows))
                assert(p == 0U);                     /* nothing past the fade */
            if (x < (uint32_t)left || x >= (uint32_t)left + fyxa->width)
                assert(p == 0U);
        }
    for (y = 0U; y < rows; ++y)
        for (x = 0U; x < fyxa->width; ++x)
            first |= pixels[(uint32_t)(bottom + (int32_t)(gap + y)) * SCREEN_W + (uint32_t)left + x];
    assert(first != 0U);                             /* the reflection is there */

    /* On a plain white square the fade is easy to see: each reflected row is
     * no brighter than the one above it, and the first is dimmer than her. */
    {
        static const uint32_t palette[2] = { 0x00000000U, 0xFFFFFFFFU };
        static const uint8_t runs[] = { 8, 1,  8, 1,  8, 1,  8, 1,  8, 1,  8, 1,  8, 1,  8, 1 };
        struct starstruck_sprite square = { 8U, 8U, 2U, palette, runs, sizeof(runs) };
        memset(pixels, 0, SCREEN_W * SCREEN_H * sizeof(uint32_t));
        assert(starstruck_sprite_draw_hovering(&renderer, &square, 100, 100, 2U, 8U, 120U) == 1);
        last = 0x1000U;
        for (y = 110U; y < 118U; ++y) {
            uint32_t level = pixels[y * SCREEN_W + 103U] & 0xFFU;
            assert(level <= last && level < 0xFFU);
            last = level;
        }
        assert((pixels[110U * SCREEN_W + 103U] & 0xFFU) > 0U);
        assert(pixels[108U * SCREEN_W + 103U] == 0U && pixels[109U * SCREEN_W + 103U] == 0U);
    }
    assert(starstruck_sprite_draw_hovering(0, fyxa, left, top, gap, rows, 120U) == 0);
    free(pixels);
}

static void test_reflection_only_contains_sprite_pixels(void)
{
    static const uint32_t palette[2] = { 0x00000000U, 0xFFFFFFFFU };
    /* Row 0: ink, clear, clear. Row 1: clear, ink, clear. */
    static const uint8_t runs[] = { 1, 1, 2, 0,  1, 0, 1, 1, 1, 0 };
    struct starstruck_sprite sprite = { 3U, 2U, 2U, palette, runs, sizeof(runs) };
    struct starstruck_framebuffer_info info = screen_info();
    struct starstruck_renderer2d renderer;
    uint32_t *pixels = malloc(SCREEN_W * SCREEN_H * sizeof(uint32_t));
    const uint32_t background = 0x224466U;
    const int32_t x = 12, y = 12;
    uint32_t i;

    assert(pixels != 0);
    for (i = 0U; i < SCREEN_W * SCREEN_H; ++i)
        pixels[i] = background;
    assert(starstruck_renderer2d_init(&renderer, pixels, info.byte_size, &info));
    assert(starstruck_sprite_draw_hovering(&renderer, &sprite, x, y, 0U, 2U, 180U) == 1);

    /* Row 2 mirrors source row 1: only x+1 may change. */
    assert(pixels[(y + 2) * SCREEN_W + x] == background);
    assert(pixels[(y + 2) * SCREEN_W + x + 1] != background);
    assert(pixels[(y + 2) * SCREEN_W + x + 2] == background);
    /* Row 3 mirrors source row 0: only x may change. */
    assert(pixels[(y + 3) * SCREEN_W + x] != background);
    assert(pixels[(y + 3) * SCREEN_W + x + 1] == background);
    assert(pixels[(y + 3) * SCREEN_W + x + 2] == background);
    free(pixels);
}

int main(void)
{
    test_art_is_well_formed();
    test_art_has_no_clear_border();
    test_bad_runs_are_refused();
    test_draw_stays_in_its_box_and_clip();
    test_reflection_can_start_right_at_her_feet();
    test_on_the_floor_her_reflection_touches_her();
    test_reflection_only_contains_sprite_pixels();
    test_hovering_leaves_a_gap_then_a_fading_reflection();
    puts("x86-64 mascot (Fyxa) tests passed");
    return 0;
}
