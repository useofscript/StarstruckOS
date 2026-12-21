#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "terminal_app.h"

#define SCREEN_W 640U
#define SCREEN_H 400U
#define BODY_X 60
#define BODY_Y 70
#define BODY_W 512U
#define BODY_H 258U

static void test_prompt(void)
{
    char out[STARSTRUCK_TERMINAL_APP_PROMPT_CAPACITY];
    char tiny[4];
    assert(starstruck_terminal_app_prompt("/", out, sizeof(out)) == 4U);
    assert(strcmp(out, "/ $ ") == 0);
    assert(starstruck_terminal_app_prompt("/notes", out, sizeof(out)) == 9U);
    assert(strcmp(out, "/notes $ ") == 0);
    /* No folder means the top folder. */
    assert(starstruck_terminal_app_prompt(0, out, sizeof(out)) == 4U);
    assert(strcmp(out, "/ $ ") == 0);
    /* A short buffer still ends with a NUL and never overflows. */
    (void)starstruck_terminal_app_prompt("/a/long/folder", tiny, sizeof(tiny));
    assert(tiny[3] == '\0' || strlen(tiny) < sizeof(tiny));
    assert(starstruck_terminal_app_prompt("/", out, 0U) == 0U);
}

static void check(const char *folder, const char *typed, const char *expected)
{
    char out[64];
    uint32_t length = starstruck_terminal_app_resolve(folder, typed,
        (uint32_t)strlen(typed), out, sizeof(out));
    if (strcmp(out, expected) != 0 || length != strlen(expected)) {
        fprintf(stderr, "%s + %s gave %s, wanted %s\n", folder, typed, out, expected);
        assert(0);
    }
}

static void test_resolve(void)
{
    char tiny[8];
    check("/", "", "/");
    check("/", ".", "/");
    check("/", "notes", "/notes");
    check("/notes", "", "/notes");
    check("/notes", "todo.txt", "/notes/todo.txt");
    check("/notes", "/other", "/other");
    check("/notes", "..", "/");
    check("/notes/old", "../new/a.txt", "/notes/new/a.txt");
    check("/", "../..", "/");
    check("/notes/", "./a//b/", "/notes/a/b");
    check(0, "x", "/x");
    check("garbage", "x", "/x");
    /* Too long for the buffer: 0, never an overflow. */
    assert(starstruck_terminal_app_resolve("/", "abcdefghij", 10U, tiny, sizeof(tiny)) == 0U);
    assert(starstruck_terminal_app_resolve("/abcdefghij", "", 0U, tiny, sizeof(tiny)) == 0U);
    assert(starstruck_terminal_app_resolve("/", "abcdef", 6U, tiny, sizeof(tiny)) == 7U);
    assert(strcmp(tiny, "/abcdef") == 0);
    assert(starstruck_terminal_app_resolve("/", "x", 1U, 0, 8U) == 0U);
}

static void test_sizes(void)
{
    /* The default window fits more rows than the old 8-line output. */
    assert(starstruck_terminal_app_rows(BODY_H) >= 14U);
    assert(starstruck_terminal_app_columns(BODY_W) >= 64U);
    assert(starstruck_terminal_app_rows(10U) == 0U);
    assert(starstruck_terminal_app_columns(20U) == 0U);
}

static uint32_t count_in_body(const uint32_t *pixels)
{
    uint32_t x, y, drawn = 0U;
    for (y = 0U; y < SCREEN_H; ++y)
        for (x = 0U; x < SCREEN_W; ++x) {
            int inside = x >= (uint32_t)BODY_X && x < BODY_X + BODY_W &&
                y >= (uint32_t)BODY_Y && y < BODY_Y + BODY_H;
            if (pixels[y * SCREEN_W + x] != 0U) {
                assert(inside);
                ++drawn;
            }
        }
    return drawn;
}

static void test_draw(void)
{
    struct starstruck_framebuffer_info info = {
        0xE0000000ULL, (uint64_t)SCREEN_W * SCREEN_H * 4ULL,
        SCREEN_W, SCREEN_H, SCREEN_W, STARSTRUCK_PIXEL_FORMAT_BGRX8, 0U, 0U, 0U, 0U
    };
    struct starstruck_renderer2d renderer;
    struct starstruck_terminal_output output;
    uint32_t *pixels = calloc(SCREEN_W * SCREEN_H, sizeof(uint32_t));
    char long_input[300];
    uint32_t *first = calloc(SCREEN_W * SCREEN_H, sizeof(uint32_t));
    uint32_t i, empty;

    assert(pixels != 0 && first != 0);
    assert(starstruck_renderer2d_init(&renderer, pixels, info.byte_size, &info));
    starstruck_terminal_output_init(&output);
    starstruck_terminal_app_draw(&renderer, BODY_X, BODY_Y, BODY_W, BODY_H,
        &output, "/", "");
    empty = count_in_body(pixels);
    assert(empty > 1000U);
    memcpy(first, pixels, SCREEN_W * SCREEN_H * sizeof(uint32_t));

    /* More output than fits, and a command longer than a row: still inside. */
    for (i = 0U; i < 40U; ++i)
        assert(starstruck_terminal_output_write(&output, "hello world\n", 12U));
    memset(long_input, 'x', sizeof(long_input) - 1U);
    long_input[sizeof(long_input) - 1U] = '\0';
    memset(pixels, 0, SCREEN_W * SCREEN_H * sizeof(uint32_t));
    starstruck_terminal_app_draw(&renderer, BODY_X, BODY_Y, BODY_W, BODY_H,
        &output, "/notes", long_input);
    (void)count_in_body(pixels);
    /* The output and the scrolled command really were drawn. */
    assert(memcmp(first, pixels, SCREEN_W * SCREEN_H * sizeof(uint32_t)) != 0);

    /* No renderer, or a body too small, draws nothing and does not crash. */
    memset(pixels, 0, SCREEN_W * SCREEN_H * sizeof(uint32_t));
    starstruck_terminal_app_draw(0, BODY_X, BODY_Y, BODY_W, BODY_H, &output, "/", "");
    starstruck_terminal_app_draw(&renderer, BODY_X, BODY_Y, 30U, 20U, &output, "/", "");
    starstruck_terminal_app_draw(&renderer, BODY_X, BODY_Y, BODY_W, BODY_H, 0, 0, 0);
    free(first);
    free(pixels);
}

int main(void)
{
    test_prompt();
    test_resolve();
    test_sizes();
    test_draw();
    puts("x86-64 Terminal app tests passed");
    return 0;
}
