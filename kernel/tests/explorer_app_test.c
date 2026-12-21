#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "explorer_app.h"

#define SCREEN_W 640U
#define SCREEN_H 400U
#define BODY_X 60
#define BODY_Y 70
#define BODY_W 512U
#define BODY_H 258U

static struct starstruck_vfs_entry entries[10];
static struct starstruck_vfs_entry top[4];

static void set_entry(struct starstruck_vfs_entry *entry, const char *name,
                      uint16_t size, uint8_t type)
{
    memset(entry, 0, sizeof(*entry));
    strcpy(entry->name, name);
    entry->size = size;
    entry->type = type;
}

static struct starstruck_explorer_view sample_view(void)
{
    struct starstruck_explorer_view view;
    uint32_t i;
    set_entry(&entries[0], "notes", 0U, STARSTRUCK_VFS_DIRECTORY);
    set_entry(&entries[1], "todo.txt", 42U, STARSTRUCK_VFS_FILE);
    set_entry(&entries[2], "data.bin", 1U, STARSTRUCK_VFS_FILE);
    for (i = 3U; i < 10U; ++i) {
        char name[16];
        snprintf(name, sizeof(name), "file%u.TXT", i);
        set_entry(&entries[i], name, (uint16_t)i, STARSTRUCK_VFS_FILE);
    }
    set_entry(&top[0], "notes", 0U, STARSTRUCK_VFS_DIRECTORY);
    set_entry(&top[1], "readme.txt", 5U, STARSTRUCK_VFS_FILE);
    set_entry(&top[2], "photos", 0U, STARSTRUCK_VFS_DIRECTORY);
    set_entry(&top[3], "music", 0U, STARSTRUCK_VFS_DIRECTORY);
    memset(&view, 0, sizeof(view));
    view.path = "/notes";
    view.entries = entries;
    view.entry_count = 10U;
    view.page = 0U;
    view.selected_row = 1U;
    view.top_entries = top;
    view.top_count = 4U;
    view.status = "Renamed";
    return view;
}

static void test_words(void)
{
    char text[16];
    struct starstruck_explorer_view view = sample_view();
    assert(strcmp(starstruck_explorer_type_name(&entries[0]), "Folder") == 0);
    assert(strcmp(starstruck_explorer_type_name(&entries[1]), "Text file") == 0);
    assert(strcmp(starstruck_explorer_type_name(&entries[2]), "File") == 0);
    assert(strcmp(starstruck_explorer_type_name(&entries[3]), "Text file") == 0);
    assert(strcmp(starstruck_explorer_type_name(0), "") == 0);
    assert(starstruck_explorer_count_text(1U, text, sizeof(text)) == 6U);
    assert(strcmp(text, "1 item") == 0);
    (void)starstruck_explorer_count_text(12U, text, sizeof(text));
    assert(strcmp(text, "12 items") == 0);
    (void)starstruck_explorer_count_text(0U, text, sizeof(text));
    assert(strcmp(text, "0 items") == 0);

    /* Quick access skips files and counts folders from 1. */
    assert(strcmp(starstruck_explorer_place(&view, 1U)->name, "notes") == 0);
    assert(strcmp(starstruck_explorer_place(&view, 2U)->name, "photos") == 0);
    assert(strcmp(starstruck_explorer_place(&view, 3U)->name, "music") == 0);
    assert(starstruck_explorer_place(&view, 4U) == 0);
    assert(starstruck_explorer_place(&view, 0U) == 0);
}

static void test_buttons_enabled(void)
{
    struct starstruck_explorer_view view = sample_view();
    uint32_t i;
    for (i = 0U; i < STARSTRUCK_EXPLORER_BUTTON_COUNT; ++i)
        assert(starstruck_explorer_button_enabled(&view, i));
    /* At the top there is nothing to go up to. */
    view.path = "/";
    assert(!starstruck_explorer_button_enabled(&view, STARSTRUCK_EXPLORER_BUTTON_UP));
    /* No selection: nothing to rename or delete. */
    view.selected_row = 7U;
    assert(!starstruck_explorer_button_enabled(&view, STARSTRUCK_EXPLORER_BUTTON_RENAME));
    assert(!starstruck_explorer_button_enabled(&view, STARSTRUCK_EXPLORER_BUTTON_DELETE));
    assert(starstruck_explorer_button_enabled(&view, STARSTRUCK_EXPLORER_BUTTON_NEW_FILE));
    /* Page 2 has three rows: row 2 is selectable, row 3 is not. */
    view.page = 1U;
    view.selected_row = 2U;
    assert(starstruck_explorer_button_enabled(&view, STARSTRUCK_EXPLORER_BUTTON_DELETE));
    view.selected_row = 3U;
    assert(!starstruck_explorer_button_enabled(&view, STARSTRUCK_EXPLORER_BUTTON_DELETE));
    assert(!starstruck_explorer_button_enabled(0, 0U));
    assert(!starstruck_explorer_button_enabled(&view, 99U));
}

static struct starstruck_explorer_hit hit_at(const struct starstruck_explorer_view *view,
                                             int32_t x, int32_t y)
{
    return starstruck_explorer_hit_test(view, BODY_W, BODY_H, x, y);
}

static void test_hits(void)
{
    struct starstruck_explorer_view view = sample_view();
    struct starstruck_explorer_hit hit;
    int32_t x, last_button = -1;

    /* Walking along the toolbar meets the five buttons in order. */
    for (x = STARSTRUCK_EXPLORER_CONTENT_X; x < (int32_t)BODY_W; ++x) {
        hit = hit_at(&view, x, STARSTRUCK_EXPLORER_TOOLBAR_Y + 10);
        if (hit.kind == STARSTRUCK_EXPLORER_HIT_BUTTON) {
            assert((int32_t)hit.index >= last_button);
            last_button = hit.index;
        }
    }
    assert(last_button == STARSTRUCK_EXPLORER_BUTTON_DELETE);
    hit = hit_at(&view, STARSTRUCK_EXPLORER_CONTENT_X + 4, STARSTRUCK_EXPLORER_TOOLBAR_Y + 10);
    assert(hit.kind == STARSTRUCK_EXPLORER_HIT_BUTTON &&
           hit.index == STARSTRUCK_EXPLORER_BUTTON_UP);

    /* Rows. */
    hit = hit_at(&view, 200, STARSTRUCK_EXPLORER_ROW_Y + 2 * STARSTRUCK_EXPLORER_ROW_STEP + 5);
    assert(hit.kind == STARSTRUCK_EXPLORER_HIT_ROW && hit.index == 2U);
    hit = hit_at(&view, 200, STARSTRUCK_EXPLORER_ROW_Y + 6 * STARSTRUCK_EXPLORER_ROW_STEP + 5);
    assert(hit.kind == STARSTRUCK_EXPLORER_HIT_ROW && hit.index == 6U);
    /* Page 2 has three rows; below them is nothing. */
    view.page = 1U;
    hit = hit_at(&view, 200, STARSTRUCK_EXPLORER_ROW_Y + 4 * STARSTRUCK_EXPLORER_ROW_STEP + 5);
    assert(hit.kind == STARSTRUCK_EXPLORER_HIT_NONE);
    view.page = 0U;

    /* Quick access: This PC, then folders only. */
    hit = hit_at(&view, 40, STARSTRUCK_EXPLORER_PLACE_Y + 5);
    assert(hit.kind == STARSTRUCK_EXPLORER_HIT_PLACE && hit.index == 0U);
    hit = hit_at(&view, 40, STARSTRUCK_EXPLORER_PLACE_Y + 2 * STARSTRUCK_EXPLORER_PLACE_STEP + 5);
    assert(hit.kind == STARSTRUCK_EXPLORER_HIT_PLACE && hit.index == 2U);
    hit = hit_at(&view, 40, STARSTRUCK_EXPLORER_PLACE_Y + 4 * STARSTRUCK_EXPLORER_PLACE_STEP + 5);
    assert(hit.kind == STARSTRUCK_EXPLORER_HIT_NONE);

    /* Page controls on the status bar's right end. */
    {
        int found_prev = 0, found_next = 0;
        for (x = 0; x < (int32_t)BODY_W; ++x) {
            hit = hit_at(&view, x, (int32_t)BODY_H - 16);
            found_prev |= hit.kind == STARSTRUCK_EXPLORER_HIT_PREVIOUS_PAGE;
            found_next |= hit.kind == STARSTRUCK_EXPLORER_HIT_NEXT_PAGE;
        }
        assert(found_prev && found_next);
        /* With one page there are none. */
        view.entry_count = 3U;
        for (x = 0; x < (int32_t)BODY_W; ++x) {
            hit = hit_at(&view, x, (int32_t)BODY_H - 16);
            assert(hit.kind == STARSTRUCK_EXPLORER_HIT_NONE);
        }
    }

    /* Outside, too small, or no view: nothing. */
    assert(hit_at(&view, -1, 10).kind == STARSTRUCK_EXPLORER_HIT_NONE);
    assert(hit_at(&view, 10, (int32_t)BODY_H).kind == STARSTRUCK_EXPLORER_HIT_NONE);
    assert(starstruck_explorer_hit_test(&view, 100U, 100U, 10, 10).kind ==
           STARSTRUCK_EXPLORER_HIT_NONE);
    assert(starstruck_explorer_hit_test(0, BODY_W, BODY_H, 10, 10).kind ==
           STARSTRUCK_EXPLORER_HIT_NONE);
}

static void test_menu(void)
{
    struct starstruck_explorer_view view = sample_view();
    struct starstruck_explorer_hit hit;
    uint8_t items[STARSTRUCK_EXPLORER_MENU_COUNT];
    int32_t top;

    /* On an item: Open, Rename, Delete. On empty space: New folder, New file. */
    starstruck_explorer_menu_open(&view.menu, BODY_W, BODY_H, 200, 100, 1);
    assert(view.menu.open == 1U);
    assert(starstruck_explorer_menu_items(&view.menu, items) == 3U);
    assert(items[0] == STARSTRUCK_EXPLORER_MENU_OPEN &&
           items[2] == STARSTRUCK_EXPLORER_MENU_DELETE);
    top = view.menu.y + 4;
    hit = hit_at(&view, view.menu.x + 10, top + STARSTRUCK_EXPLORER_MENU_ROW + 5);
    assert(hit.kind == STARSTRUCK_EXPLORER_HIT_MENU &&
           hit.index == STARSTRUCK_EXPLORER_MENU_RENAME);
    /* While open, nothing else answers: a click elsewhere closes it. */
    hit = hit_at(&view, STARSTRUCK_EXPLORER_CONTENT_X + 4, STARSTRUCK_EXPLORER_TOOLBAR_Y + 10);
    assert(hit.kind == STARSTRUCK_EXPLORER_HIT_NONE);
    hit = hit_at(&view, view.menu.x + 10, top + 3 * STARSTRUCK_EXPLORER_MENU_ROW + 2);
    assert(hit.kind == STARSTRUCK_EXPLORER_HIT_NONE);

    starstruck_explorer_menu_open(&view.menu, BODY_W, BODY_H, 300, 150, 0);
    assert(starstruck_explorer_menu_items(&view.menu, items) == 2U);
    assert(items[0] == STARSTRUCK_EXPLORER_MENU_NEW_FOLDER);
    top = view.menu.y + 4;
    hit = hit_at(&view, view.menu.x + 10, top + 5);
    assert(hit.index == STARSTRUCK_EXPLORER_MENU_NEW_FOLDER);

    /* Opened near the bottom-right corner, it moves to stay inside. */
    starstruck_explorer_menu_open(&view.menu, BODY_W, BODY_H,
        (int32_t)BODY_W - 5, (int32_t)BODY_H - 5, 1);
    assert(view.menu.x + (int32_t)STARSTRUCK_EXPLORER_MENU_WIDTH <= (int32_t)BODY_W - 4);
    assert(view.menu.y + 3 * STARSTRUCK_EXPLORER_MENU_ROW + 8 <= (int32_t)BODY_H - 4);
    starstruck_explorer_menu_open(&view.menu, BODY_W, BODY_H, -50, -50, 0);
    assert(view.menu.x >= 4 && view.menu.y >= 4);
    starstruck_explorer_menu_open(0, BODY_W, BODY_H, 0, 0, 0);
    assert(starstruck_explorer_menu_items(0, items) == 0U);
}

static void test_draw_stays_in_body(void)
{
    struct starstruck_framebuffer_info info = {
        0xE0000000ULL, (uint64_t)SCREEN_W * SCREEN_H * 4ULL,
        SCREEN_W, SCREEN_H, SCREEN_W, STARSTRUCK_PIXEL_FORMAT_BGRX8, 0U, 0U, 0U, 0U
    };
    struct starstruck_renderer2d renderer;
    struct starstruck_explorer_view view = sample_view();
    uint32_t *pixels = calloc(SCREEN_W * SCREEN_H, sizeof(uint32_t));
    uint32_t pass, x, y;
    assert(pixels != 0);
    assert(starstruck_renderer2d_init(&renderer, pixels, info.byte_size, &info));
    for (pass = 0U; pass < 4U; ++pass) {
        uint32_t drawn = 0U;
        if (pass == 1U) {
            view.page = 1U;
            view.busy = 1U;
            starstruck_explorer_menu_open(&view.menu, BODY_W, BODY_H,
                (int32_t)BODY_W - 2, (int32_t)BODY_H - 2, 1);
        }
        if (pass == 2U) { view.entry_count = 0U; view.path = "/"; view.status = ""; }
        if (pass == 3U) { view.entries = 0; view.top_entries = 0; view.path = 0; view.status = 0; }
        memset(pixels, 0, SCREEN_W * SCREEN_H * sizeof(uint32_t));
        starstruck_explorer_draw(&renderer, BODY_X, BODY_Y, BODY_W, BODY_H, &view);
        for (y = 0U; y < SCREEN_H; ++y)
            for (x = 0U; x < SCREEN_W; ++x)
                if (pixels[y * SCREEN_W + x] != 0U) {
                    assert(x >= (uint32_t)BODY_X && x < BODY_X + BODY_W &&
                        y >= (uint32_t)BODY_Y && y < BODY_Y + BODY_H);
                    ++drawn;
                }
        assert(drawn > 1000U);
    }
    memset(pixels, 0, SCREEN_W * SCREEN_H * sizeof(uint32_t));
    starstruck_explorer_draw(&renderer, BODY_X, BODY_Y, 200U, 100U, &view);
    starstruck_explorer_draw(0, BODY_X, BODY_Y, BODY_W, BODY_H, &view);
    starstruck_explorer_draw(&renderer, BODY_X, BODY_Y, BODY_W, BODY_H, 0);
    for (x = 0U; x < SCREEN_W * SCREEN_H; ++x)
        assert(pixels[x] == 0U);
    free(pixels);
}

int main(void)
{
    test_words();
    test_buttons_enabled();
    test_hits();
    test_menu();
    test_draw_stays_in_body();
    puts("x86-64 File Explorer app tests passed");
    return 0;
}
