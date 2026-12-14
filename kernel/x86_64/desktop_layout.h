#ifndef STARSTRUCK_X86_64_DESKTOP_LAYOUT_H
#define STARSTRUCK_X86_64_DESKTOP_LAYOUT_H

#include <stdint.h>

#define STARSTRUCK_DESKTOP_DOCK_SLOTS 5U

/*
 * Shared taskbar and start menu geometry. The renderer draws with the same
 * numbers so what you see and what you can click always line up.
 */
#define STARSTRUCK_DESKTOP_ICON_SIZE 40U
#define STARSTRUCK_DESKTOP_ICON_GAP 16U
#define STARSTRUCK_DESKTOP_ORB_SIZE 44U
/* Narrower screens keep the old five-icon shelf with no start orb. */
#define STARSTRUCK_DESKTOP_ORB_MIN_WIDTH 420U
#define STARSTRUCK_DESKTOP_START_ITEMS 4U
#define STARSTRUCK_DESKTOP_START_MENU_WIDTH 400U
#define STARSTRUCK_DESKTOP_START_MENU_HEIGHT 340U
/* Start menu rows: left pane, below the search pill and the PINNED label. */
#define STARSTRUCK_DESKTOP_START_ITEM_X 20
#define STARSTRUCK_DESKTOP_START_ITEM_Y 82
#define STARSTRUCK_DESKTOP_START_ITEM_STEP 46
#define STARSTRUCK_DESKTOP_START_ITEM_WIDTH 220U
#define STARSTRUCK_DESKTOP_START_ITEM_HEIGHT 40U

enum starstruck_desktop_hit {
    STARSTRUCK_DESKTOP_HIT_NONE = 0,
    STARSTRUCK_DESKTOP_HIT_DOCK_0,
    STARSTRUCK_DESKTOP_HIT_DOCK_1,
    STARSTRUCK_DESKTOP_HIT_DOCK_2,
    STARSTRUCK_DESKTOP_HIT_DOCK_3,
    STARSTRUCK_DESKTOP_HIT_DOCK_4,
    STARSTRUCK_DESKTOP_HIT_WINDOW_CLOSE,
    STARSTRUCK_DESKTOP_HIT_WINDOW_MINIMIZE,
    STARSTRUCK_DESKTOP_HIT_WINDOW_MAXIMIZE,
    STARSTRUCK_DESKTOP_HIT_WINDOW_TITLEBAR,
    STARSTRUCK_DESKTOP_HIT_WINDOW_BODY,
    STARSTRUCK_DESKTOP_HIT_START_ORB,
    STARSTRUCK_DESKTOP_HIT_START_ITEM_0,
    STARSTRUCK_DESKTOP_HIT_START_ITEM_1,
    STARSTRUCK_DESKTOP_HIT_START_ITEM_2,
    STARSTRUCK_DESKTOP_HIT_START_ITEM_3,
    /* Anywhere else on an open start menu. */
    STARSTRUCK_DESKTOP_HIT_START_MENU
};

struct starstruck_desktop_rect {
    int32_t x;
    int32_t y;
    uint32_t width;
    uint32_t height;
};

struct starstruck_desktop_layout {
    uint32_t width;
    uint32_t height;
    uint8_t has_shelf;
    uint8_t has_window;
    struct starstruck_desktop_rect shelf;
    struct starstruck_desktop_rect dock[STARSTRUCK_DESKTOP_DOCK_SLOTS];
    struct starstruck_desktop_rect window;
    struct starstruck_desktop_rect controls[3];
    struct starstruck_desktop_rect titlebar;
    uint8_t has_orb;
    uint8_t has_start_menu;
    uint8_t start_menu_open;
    struct starstruck_desktop_rect orb;
    struct starstruck_desktop_rect start_menu;
    struct starstruck_desktop_rect start_items[STARSTRUCK_DESKTOP_START_ITEMS];
};

int starstruck_desktop_layout_init(
    struct starstruck_desktop_layout *layout,
    uint32_t width,
    uint32_t height);

int starstruck_desktop_layout_set_window(
    struct starstruck_desktop_layout *layout,
    int32_t x,
    int32_t y,
    uint32_t width,
    uint32_t height);
/* Opens or closes the start menu; refused when the screen has no room. */
int starstruck_desktop_layout_set_start_menu_open(
    struct starstruck_desktop_layout *layout,
    uint8_t open);

void starstruck_desktop_layout_hide_window(
    struct starstruck_desktop_layout *layout);

enum starstruck_desktop_hit starstruck_desktop_hit_test(
    const struct starstruck_desktop_layout *layout,
    int32_t x,
    int32_t y);

#endif
