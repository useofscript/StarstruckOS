#ifndef STARSTRUCK_X86_64_EXPLORER_APP_H
#define STARSTRUCK_X86_64_EXPLORER_APP_H

#include <stddef.h>
#include <stdint.h>
#include "renderer2d.h"
#include "vfs.h"
#include "explorer_paging.h"

/*
 * File Explorer's window body, in the style of Windows Explorer: Quick
 * access on the left, a toolbar, the path, then the folder's items with
 * icons, type and size, and a status bar. Drawing and hit-testing only;
 * the folder state and the actions live in kernel.c.
 */

/* Body layout, relative to the window body's top-left corner. */
#define STARSTRUCK_EXPLORER_SIDEBAR_X 8
#define STARSTRUCK_EXPLORER_SIDEBAR_WIDTH 116U
#define STARSTRUCK_EXPLORER_CONTENT_X 132
#define STARSTRUCK_EXPLORER_TOOLBAR_Y 8
#define STARSTRUCK_EXPLORER_BUTTON_HEIGHT 22U
#define STARSTRUCK_EXPLORER_PATH_Y 36
#define STARSTRUCK_EXPLORER_HEADER_Y 62
#define STARSTRUCK_EXPLORER_ROW_Y 78
#define STARSTRUCK_EXPLORER_ROW_STEP 20
#define STARSTRUCK_EXPLORER_ROW_HEIGHT 19U
#define STARSTRUCK_EXPLORER_PLACE_Y 34
#define STARSTRUCK_EXPLORER_PLACE_STEP 20
/* "This PC" plus up to this many top-level folders in Quick access. */
#define STARSTRUCK_EXPLORER_PLACES_MAX 6U
#define STARSTRUCK_EXPLORER_MIN_WIDTH 400U
#define STARSTRUCK_EXPLORER_MIN_HEIGHT 240U

enum starstruck_explorer_button {
    STARSTRUCK_EXPLORER_BUTTON_UP = 0,
    STARSTRUCK_EXPLORER_BUTTON_NEW_FOLDER,
    STARSTRUCK_EXPLORER_BUTTON_NEW_FILE,
    STARSTRUCK_EXPLORER_BUTTON_RENAME,
    STARSTRUCK_EXPLORER_BUTTON_DELETE,
    STARSTRUCK_EXPLORER_BUTTON_COUNT
};

/* What the right-click menu offers. */
enum starstruck_explorer_menu_item {
    STARSTRUCK_EXPLORER_MENU_OPEN = 0,
    STARSTRUCK_EXPLORER_MENU_RENAME,
    STARSTRUCK_EXPLORER_MENU_DELETE,
    STARSTRUCK_EXPLORER_MENU_NEW_FOLDER,
    STARSTRUCK_EXPLORER_MENU_NEW_FILE,
    STARSTRUCK_EXPLORER_MENU_COUNT
};

#define STARSTRUCK_EXPLORER_MENU_WIDTH 132U
#define STARSTRUCK_EXPLORER_MENU_ROW 22

/* The right-click menu: on an item (Open, Rename, Delete) or on empty
   space (New folder, New file). x and y are relative to the body. */
struct starstruck_explorer_menu {
    uint8_t open;
    uint8_t on_item;
    int16_t x;
    int16_t y;
};

enum starstruck_explorer_hit_kind {
    STARSTRUCK_EXPLORER_HIT_NONE = 0,
    /* index: an enum starstruck_explorer_button */
    STARSTRUCK_EXPLORER_HIT_BUTTON,
    /* index: the row on the page (0 = first shown) */
    STARSTRUCK_EXPLORER_HIT_ROW,
    STARSTRUCK_EXPLORER_HIT_PREVIOUS_PAGE,
    STARSTRUCK_EXPLORER_HIT_NEXT_PAGE,
    /* index: 0 = This PC ("/"), N = the Nth top-level folder shown */
    STARSTRUCK_EXPLORER_HIT_PLACE,
    /* index: an enum starstruck_explorer_menu_item */
    STARSTRUCK_EXPLORER_HIT_MENU
};

struct starstruck_explorer_hit {
    uint8_t kind;
    uint8_t index;
};

/* What the body shows, filled in by the kernel before a draw or a click. */
struct starstruck_explorer_view {
    const char *path;
    const struct starstruck_vfs_entry *entries;
    size_t entry_count;
    size_t page;
    /* The selected row on this page; at or past the end means none. */
    size_t selected_row;
    /* The entries of "/", for Quick access (folders only are shown). */
    const struct starstruck_vfs_entry *top_entries;
    size_t top_count;
    /* One short line for the status bar, or "". */
    const char *status;
    /* 1: a rename waits for Enter or Esc. 2: a delete waits for Enter,
       Esc or a second press of Delete (the only button still live). */
    uint8_t busy;
    struct starstruck_explorer_menu menu;
};

void starstruck_explorer_draw(
    struct starstruck_renderer2d *renderer,
    int32_t x, int32_t y, uint32_t width, uint32_t height,
    const struct starstruck_explorer_view *view);

/*
 * Open the right-click menu at (x, y) in a body of width x height, kept
 * inside the body. on_item: the click was on an item (already selected).
 */
void starstruck_explorer_menu_open(struct starstruck_explorer_menu *menu,
                                   uint32_t width, uint32_t height,
                                   int32_t x, int32_t y, int on_item);

/* The menu's items in order; returns how many (2 or 3). */
uint32_t starstruck_explorer_menu_items(const struct starstruck_explorer_menu *menu,
                                        uint8_t items[STARSTRUCK_EXPLORER_MENU_COUNT]);

/* What a left click at (x, y), relative to the body, lands on. While the
   menu is open only its rows answer; anywhere else is NONE (close it). */
struct starstruck_explorer_hit starstruck_explorer_hit_test(
    const struct starstruck_explorer_view *view,
    uint32_t width, uint32_t height, int32_t x, int32_t y);

/* Whether a toolbar button can be used now (Up needs a parent folder,
   Rename and Delete need a selection). */
int starstruck_explorer_button_enabled(
    const struct starstruck_explorer_view *view, uint32_t button);

/* The Nth top-level folder Quick access shows (N from 1), or 0. */
const struct starstruck_vfs_entry *starstruck_explorer_place(
    const struct starstruck_explorer_view *view, uint32_t place);

/* "Folder", "Text file" or "File" for an entry. */
const char *starstruck_explorer_type_name(const struct starstruck_vfs_entry *entry);

/* Write "3 items" / "1 item" (NUL-terminated); returns its length. */
uint32_t starstruck_explorer_count_text(size_t count, char *out, uint32_t capacity);

#endif
