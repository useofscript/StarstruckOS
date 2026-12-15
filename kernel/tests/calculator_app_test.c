#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "calculator_app.h"

#define SCREEN_W 640U
#define SCREEN_H 400U
/* The calculator's area inside a default app window. */
#define AREA_W 512U
#define AREA_H 258U

static struct starstruck_calc_state calc;

/* Type a whole line of keys, as the keyboard would. */
static void type(const char *keys)
{
    while (*keys != '\0')
        (void)starstruck_calc_type(&calc, *keys++);
}

static void expect(const char *keys, const char *shown)
{
    char out[32];
    starstruck_calc_init(&calc);
    type(keys);
    (void)starstruck_calc_display(&calc, out, sizeof(out));
    if (strcmp(out, shown) != 0) {
        fprintf(stderr, "keys \"%s\": shows \"%s\", wanted \"%s\"\n", keys, out, shown);
        assert(0);
    }
}

static void expect_format(int64_t value, const char *text)
{
    char out[32];
    (void)starstruck_calc_format(value, out, sizeof(out));
    if (strcmp(out, text) != 0) {
        fprintf(stderr, "format %lld: \"%s\", wanted \"%s\"\n", (long long)value, out, text);
        assert(0);
    }
}

static void check_keys_inside(uint32_t width, uint32_t height)
{
    uint32_t key, other;
    for (key = 0U; key < STARSTRUCK_CALC_KEY_COUNT; ++key) {
        int32_t x, y;
        uint32_t w, h;
        assert(starstruck_calc_key_rect(width, height, key, &x, &y, &w, &h));
        assert(x >= 0 && y >= STARSTRUCK_CALC_KEYS_Y);
        assert(x + (int32_t)w <= (int32_t)width && y + (int32_t)h <= (int32_t)height);
        assert(w >= 20U && h >= 16U);
        /* The middle of each key hits that key and no other. */
        assert(starstruck_calc_hit(width, height, x + (int32_t)w / 2,
                                   y + (int32_t)h / 2) == key);
        for (other = 0U; other < STARSTRUCK_CALC_KEY_COUNT; ++other) {
            int32_t ox, oy;
            uint32_t ow, oh;
            if (other == key)
                continue;
            assert(starstruck_calc_key_rect(width, height, other, &ox, &oy, &ow, &oh));
            assert(ox >= x + (int32_t)w || x >= ox + (int32_t)ow ||
                   oy >= y + (int32_t)h || y >= oy + (int32_t)oh);
        }
    }
    /* The display and the gaps hit nothing. */
    assert(starstruck_calc_hit(width, height, (int32_t)width / 2, 20) ==
           STARSTRUCK_CALC_KEY_COUNT);
}

static void check_draw_inside(uint32_t width, uint32_t height, uint32_t min_painted)
{
    struct starstruck_framebuffer_info fb = {0xE0000000ULL,
        (uint64_t)SCREEN_W * SCREEN_H * 4U, SCREEN_W, SCREEN_H, SCREEN_W,
        STARSTRUCK_PIXEL_FORMAT_BGRX8, 0, 0, 0, 0};
    struct starstruck_renderer2d renderer;
    uint32_t *pixels = calloc(SCREEN_W * SCREEN_H, 4U);
    const int32_t ax = 60, ay = 60;
    uint32_t px, py, painted = 0U;
    assert(pixels != 0);
    assert(starstruck_renderer2d_init(&renderer, pixels, fb.byte_size, &fb));
    starstruck_calc_draw(&renderer, ax, ay, width, height, &calc);
    for (py = 0U; py < SCREEN_H; ++py)
        for (px = 0U; px < SCREEN_W; ++px)
            if (pixels[py * SCREEN_W + px] != 0U) {
                assert((int32_t)px >= ax && px < ax + width);
                assert((int32_t)py >= ay && py < ay + height);
                ++painted;
            }
    assert(painted >= min_painted);
    free(pixels);
}

int main(void)
{
    int64_t value;
    char out[32];

    /* Fixed point: 6 decimals, no float. */
    expect_format(0, "0");
    expect_format(1500000, "1.5");
    expect_format(-1500000, "-1.5");
    expect_format(123, "0.000123");
    expect_format(999999999999999999LL, "999999999999.999999");
    assert(starstruck_calc_parse("12.25", &value) && value == 12250000);
    assert(starstruck_calc_parse("0.000001", &value) && value == 1);
    assert(starstruck_calc_parse("-3", &value) && value == -3000000);
    assert(starstruck_calc_parse("7.", &value) && value == 7000000);
    assert(!starstruck_calc_parse("1.2.3", &value));
    assert(!starstruck_calc_parse("0.0000001", &value));
    assert(!starstruck_calc_parse("1000000000000", &value));
    assert(!starstruck_calc_parse("", &value));
    assert(!starstruck_calc_parse("A", &value));

    assert(starstruck_calc_apply(2500000, STARSTRUCK_CALC_OP_MULTIPLY, 4000000, &value) ==
           STARSTRUCK_CALC_OK && value == 10000000);
    assert(starstruck_calc_apply(-2500000, STARSTRUCK_CALC_OP_MULTIPLY, 4000000, &value) ==
           STARSTRUCK_CALC_OK && value == -10000000);
    assert(starstruck_calc_apply(1000000, STARSTRUCK_CALC_OP_DIVIDE, 3000000, &value) ==
           STARSTRUCK_CALC_OK && value == 333333);
    assert(starstruck_calc_apply(2000000, STARSTRUCK_CALC_OP_DIVIDE, 3000000, &value) ==
           STARSTRUCK_CALC_OK && value == 666667);
    assert(starstruck_calc_apply(1000000, STARSTRUCK_CALC_OP_DIVIDE, 0, &value) ==
           STARSTRUCK_CALC_ERROR_DIVIDE_BY_ZERO);
    assert(starstruck_calc_apply(999999999999000000LL, STARSTRUCK_CALC_OP_ADD, 1000000,
                                 &value) == STARSTRUCK_CALC_ERROR_TOO_BIG);
    assert(starstruck_calc_apply(1000000000000LL * 1000LL, STARSTRUCK_CALC_OP_MULTIPLY,
                                 1000000000000LL * 1000LL, &value) ==
           STARSTRUCK_CALC_ERROR_TOO_BIG);
    assert(starstruck_calc_apply(999999999999000000LL, STARSTRUCK_CALC_OP_MULTIPLY,
                                 999999999999000000LL, &value) ==
           STARSTRUCK_CALC_ERROR_TOO_BIG);
    assert(starstruck_calc_apply(1, STARSTRUCK_CALC_OP_DIVIDE, 1, &value) ==
           STARSTRUCK_CALC_OK && value == 1000000);
    assert(starstruck_calc_apply(999999999999000000LL, STARSTRUCK_CALC_OP_DIVIDE, 1,
                                 &value) == STARSTRUCK_CALC_ERROR_TOO_BIG);

    /* Typing and sums, step by step like the Windows calculator. */
    expect("", "0");
    expect("007", "7");
    expect("12.5", "12.5");
    expect("1..2", "1.2");
    expect(".5", "0.5");
    expect("2+3=", "5");
    expect("2+3*4=", "20");
    expect("10-4.5=", "5.5");
    expect("7/2=", "3.5");
    expect("1/3=", "0.333333");
    expect("0.1+0.2=", "0.3");
    expect("2-5=", "-3");
    expect("2-5=*2=", "-6");
    expect("2+3", "3");
    expect("2+", "2");
    expect("2+*", "2");
    expect("2+*3=", "6");
    expect("5+=", "10");
    expect("2+3===", "11");
    expect("2+3=7=", "10");
    expect("2+3=7+1=", "8");
    expect("1234567890123", "123456789012");
    expect("1.12345678", "1.123456");
    expect("123\b", "12");
    expect("1\b\b", "0");
    expect("12+3\x1B", "0");
    expect("1/0=", "Cannot divide by zero");
    expect("1/0=+", "Cannot divide by zero");
    expect("1/0=5", "5");
    expect("1/0=\b", "0");
    expect("999999999999*10=", "Too big");
    expect("999999999999+1=", "Too big");
    expect("3*4=", "12");
    expect("3x4=", "12");
    expect("3,5", "3.5");
    expect("6/3\n", "2");

    /* Keys with no keyboard character: CE keeps the waiting sum. */
    starstruck_calc_init(&calc);
    type("8+5");
    assert(starstruck_calc_press(&calc, STARSTRUCK_CALC_KEY_CLEAR_ENTRY));
    type("2=");
    (void)starstruck_calc_display(&calc, out, sizeof(out));
    assert(strcmp(out, "10") == 0);
    assert(starstruck_calc_press(&calc, STARSTRUCK_CALC_KEY_COUNT) == 0);
    assert(starstruck_calc_press(0, STARSTRUCK_CALC_KEY_1) == 0);
    assert(starstruck_calc_type(&calc, 'Q') == 0);
    /* DEL does nothing to a result. */
    assert(starstruck_calc_press(&calc, STARSTRUCK_CALC_KEY_DELETE) == 0);

    /* Layout: every key inside the area, no overlaps, clicks land. */
    check_keys_inside(AREA_W, AREA_H);
    check_keys_inside(STARSTRUCK_CALC_MIN_WIDTH, STARSTRUCK_CALC_MIN_HEIGHT);
    check_keys_inside(900U, 600U);
    assert(!starstruck_calc_key_rect(STARSTRUCK_CALC_MIN_WIDTH - 1U, AREA_H, 0U,
                                     0, 0, 0, 0));
    {
        int32_t x, y, zx, zy;
        uint32_t w, h, zw, zh;
        /* 0 is two keys wide. */
        assert(starstruck_calc_key_rect(AREA_W, AREA_H, STARSTRUCK_CALC_KEY_1,
                                        &x, &y, &w, &h));
        assert(starstruck_calc_key_rect(AREA_W, AREA_H, STARSTRUCK_CALC_KEY_0,
                                        &zx, &zy, &zw, &zh));
        assert(zx == x && zw > 2U * w && zy > y);
        starstruck_calc_init(&calc);
        assert(starstruck_calc_click(&calc, AREA_W, AREA_H, x + 2, y + 2));
        assert(starstruck_calc_click(&calc, AREA_W, AREA_H, zx + 2, zy + 2));
        (void)starstruck_calc_display(&calc, out, sizeof(out));
        assert(strcmp(out, "10") == 0);
        assert(starstruck_calc_click(&calc, AREA_W, AREA_H, 2, 2) == 0);
    }

    /* Drawing stays inside the area, in every state. */
    starstruck_calc_init(&calc);
    check_draw_inside(AREA_W, AREA_H, 20000U);
    type("123456789012.123456");
    check_draw_inside(AREA_W, AREA_H, 20000U);
    type("+");
    check_draw_inside(AREA_W, AREA_H, 20000U);
    check_draw_inside(STARSTRUCK_CALC_MIN_WIDTH, STARSTRUCK_CALC_MIN_HEIGHT, 8000U);
    expect("1/0=", "Cannot divide by zero");
    check_draw_inside(AREA_W, AREA_H, 20000U);
    check_draw_inside(STARSTRUCK_CALC_MIN_WIDTH, STARSTRUCK_CALC_MIN_HEIGHT, 8000U);
    check_draw_inside(150U, 150U, 10U);

    printf("x86-64 Calculator app tests passed\n");
    return 0;
}
