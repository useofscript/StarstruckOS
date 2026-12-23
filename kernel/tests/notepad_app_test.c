#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "notepad_app.h"

#define SCREEN_W 640U
#define SCREEN_H 400U
/* The body of a default app window. */
#define AREA_W 512U
#define AREA_H 258U

static struct starstruck_notepad_state pad;

static void type(const char *keys)
{
    while (*keys != '\0')
        (void)starstruck_notepad_type(&pad, AREA_W, AREA_H, *keys++);
}

static void move(uint32_t how, uint32_t times)
{
    while (times-- > 0U)
        (void)starstruck_notepad_move(&pad, AREA_W, AREA_H, how);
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
    starstruck_notepad_draw(&renderer, ax, ay, width, height, &pad);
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
    uint32_t columns = starstruck_notepad_columns(AREA_W);
    uint32_t rows = starstruck_notepad_rows(AREA_H);
    uint32_t line, column, i;
    int32_t x, y;
    uint32_t w;

    assert(columns >= 60U && rows >= 10U);
    assert(sizeof(pad) < 512U);

    /* What "Saved" says: no disk, a saved-work disk, and live mode. */
    assert(strcmp(starstruck_notepad_saved_message(),
                  "Saved until restart: no disk to save on.") == 0);
    starstruck_notepad_set_keeps_after_restart(1);
    assert(strcmp(starstruck_notepad_saved_message(), "Saved.") == 0);
    starstruck_notepad_set_keeps_after_restart(0);
    starstruck_notepad_set_live_mode(1);
    assert(strcmp(starstruck_notepad_saved_message(),
                  "Saved in memory only: gone at shut down.") == 0);
    starstruck_notepad_set_live_mode(0);

    /* Typing, new lines and backspace. */
    starstruck_notepad_init(&pad);
    assert(pad.length == 0U && pad.dirty == 0U && pad.path[0] == '\0');
    type("Hello");
    assert(strcmp(pad.text, "Hello") == 0 && pad.cursor == 5U && pad.dirty == 1U);
    type("\nWorld\b\b");
    assert(strcmp(pad.text, "Hello\nWor") == 0);
    starstruck_notepad_cursor_position(&pad, columns, &line, &column);
    assert(line == 1U && column == 3U);
    assert(starstruck_notepad_type(&pad, AREA_W, AREA_H, (char)1) ==
           STARSTRUCK_NOTEPAD_ACTION_NONE);

    /* Moving and inserting in the middle. */
    move(STARSTRUCK_NOTEPAD_MOVE_UP, 1U);
    assert(pad.cursor == 3U);
    type("p");
    assert(strcmp(pad.text, "Helplo\nWor") == 0);
    move(STARSTRUCK_NOTEPAD_MOVE_END, 1U);
    assert(pad.cursor == 6U);
    move(STARSTRUCK_NOTEPAD_MOVE_DOWN, 1U);
    assert(pad.cursor == 10U);
    move(STARSTRUCK_NOTEPAD_MOVE_HOME, 1U);
    assert(pad.cursor == 7U);
    move(STARSTRUCK_NOTEPAD_MOVE_LEFT, 1U);
    assert(pad.cursor == 6U);
    move(STARSTRUCK_NOTEPAD_DELETE_FORWARD, 1U);
    assert(strcmp(pad.text, "HelploWor") == 0);
    move(STARSTRUCK_NOTEPAD_MOVE_DOC_START, 1U);
    assert(pad.cursor == 0U);
    assert(starstruck_notepad_move(&pad, AREA_W, AREA_H, STARSTRUCK_NOTEPAD_MOVE_LEFT) ==
           STARSTRUCK_NOTEPAD_ACTION_NONE);
    move(STARSTRUCK_NOTEPAD_MOVE_DOC_END, 1U);
    assert(pad.cursor == pad.length);
    move(STARSTRUCK_NOTEPAD_MOVE_RIGHT, 3U);
    assert(pad.cursor == pad.length);
    type("\t");
    assert(strcmp(pad.text, "HelploWor    ") == 0);

    /* Long lines wrap at the window's width. */
    starstruck_notepad_init(&pad);
    for (i = 0U; i < columns + 5U; ++i)
        type("a");
    starstruck_notepad_cursor_position(&pad, columns, &line, &column);
    assert(line == 1U && column == 5U);
    move(STARSTRUCK_NOTEPAD_MOVE_UP, 1U);
    assert(pad.cursor == 5U);

    /* Full: 256 characters at most, and it says so. */
    starstruck_notepad_init(&pad);
    for (i = 0U; i < STARSTRUCK_NOTEPAD_CAPACITY + 10U; ++i)
        type(i % 20U == 19U ? "\n" : "x");
    assert(pad.length == STARSTRUCK_NOTEPAD_CAPACITY);
    assert(pad.status == STARSTRUCK_NOTEPAD_STATUS_FULL);
    assert(pad.text[STARSTRUCK_NOTEPAD_CAPACITY] == '\0');
    /* The cursor line stays on the page. */
    starstruck_notepad_cursor_position(&pad, columns, &line, &column);
    assert(line >= pad.top_line && line < pad.top_line + rows);
    check_draw_inside(AREA_W, AREA_H, 20000U);
    move(STARSTRUCK_NOTEPAD_MOVE_DOC_START, 1U);
    assert(pad.top_line == 0U);
    type("\b");
    assert(pad.status == STARSTRUCK_NOTEPAD_STATUS_NONE);

    /* New asks twice when there is unsaved text. */
    assert(starstruck_notepad_new(&pad) == STARSTRUCK_NOTEPAD_ACTION_REDRAW);
    assert(pad.status == STARSTRUCK_NOTEPAD_STATUS_DISCARD_ARMED && pad.length != 0U);
    check_draw_inside(AREA_W, AREA_H, 20000U);
    (void)starstruck_notepad_new(&pad);
    assert(pad.length == 0U && pad.dirty == 0U);

    /* Saving is the caller's job; Notepad remembers where. */
    type("list");
    assert(starstruck_notepad_button_rect(AREA_W, AREA_H, STARSTRUCK_NOTEPAD_BUTTON_SAVE,
                                          &x, &y, &w));
    assert(starstruck_notepad_click(&pad, AREA_W, AREA_H, x + 4, y + 4) ==
           STARSTRUCK_NOTEPAD_ACTION_SAVE);
    starstruck_notepad_saved(&pad, "/note1.txt", 0);
    assert(pad.status == STARSTRUCK_NOTEPAD_STATUS_SAVE_FAILED && pad.dirty == 1U);
    check_draw_inside(AREA_W, AREA_H, 10000U);
    starstruck_notepad_saved(&pad, "/note1.txt", 1);
    assert(pad.dirty == 0U && strcmp(pad.path, "/note1.txt") == 0);
    check_draw_inside(AREA_W, AREA_H, 10000U);
    /* Saved text goes without asking. */
    assert(starstruck_notepad_button_rect(AREA_W, AREA_H, STARSTRUCK_NOTEPAD_BUTTON_NEW,
                                          &x, &y, &w));
    (void)starstruck_notepad_click(&pad, AREA_W, AREA_H, x + 4, y + 4);
    assert(pad.length == 0U && pad.path[0] == '\0');

    /* Clicking in the text moves the cursor there. */
    type("one\ntwo three");
    assert(starstruck_notepad_click(&pad, AREA_W, AREA_H,
        8 + STARSTRUCK_NOTEPAD_TEXT_INSET + 2 * 7,
        STARSTRUCK_NOTEPAD_TEXT_Y + 6 + 15 + 4) == STARSTRUCK_NOTEPAD_ACTION_REDRAW);
    assert(pad.cursor == 6U);
    (void)starstruck_notepad_click(&pad, AREA_W, AREA_H, 400, STARSTRUCK_NOTEPAD_TEXT_Y + 8);
    assert(pad.cursor == 3U);
    (void)starstruck_notepad_click(&pad, AREA_W, AREA_H, 40, AREA_H - 60);
    assert(pad.cursor == pad.length);
    assert(starstruck_notepad_click(&pad, AREA_W, AREA_H, 300, 4) ==
           STARSTRUCK_NOTEPAD_ACTION_NONE);

    /* Loading a file: tabs and stray bytes become plain text. */
    assert(starstruck_notepad_load(&pad, "/a.txt", "x\ty\r\nz\001", 7U));
    assert(strcmp(pad.text, "x y\nz?") == 0 && pad.dirty == 0U);
    assert(strcmp(pad.path, "/a.txt") == 0);
    assert(!starstruck_notepad_load(&pad, "/a.txt", "x", STARSTRUCK_NOTEPAD_CAPACITY + 1U));

    /* Drawing stays inside the window, also at the smallest size. */
    check_draw_inside(AREA_W, AREA_H, 10000U);
    check_draw_inside(STARSTRUCK_NOTEPAD_MIN_WIDTH, STARSTRUCK_NOTEPAD_MIN_HEIGHT, 3000U);
    check_draw_inside(150U, 100U, 10U);
    starstruck_notepad_init(&pad);
    check_draw_inside(AREA_W, AREA_H, 10000U);

    printf("x86-64 Notepad app tests passed\n");
    return 0;
}
