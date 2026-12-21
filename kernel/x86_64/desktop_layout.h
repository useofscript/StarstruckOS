#ifndef STARSTRUCK_X86_64_DESKTOP_LAYOUT_H
#define STARSTRUCK_X86_64_DESKTOP_LAYOUT_H

#include <stdint.h>

/*
 * Taskbar buttons: the five pinned apps always have one (slots 0-4), and
 * each other open app (Task Manager, Calculator, Notepad) gets one after
 * them while it is open, so the taskbar has 5 to 8 buttons. DOCK_SLOTS is
 * also the "no button" value.
 */
#define STARSTRUCK_DESKTOP_PINNED_SLOTS 5U
#define STARSTRUCK_DESKTOP_DOCK_SLOTS 8U

/*
 * Shared taskbar and start menu geometry. The renderer draws with the same
 * numbers so what you see and what you can click always line up.
 */
#define STARSTRUCK_DESKTOP_ICON_SIZE 32U
#define STARSTRUCK_DESKTOP_ICON_GAP 10U
#define STARSTRUCK_DESKTOP_ORB_SIZE 36U
/* Narrower screens keep the old five-icon shelf with no start orb. */
#define STARSTRUCK_DESKTOP_ORB_MIN_WIDTH 420U
/*
 * The glass taskbar ("shelf"). It sits SHELF_MARGIN pixels above the bottom
 * of the screen. Icons stand ICON_TOP pixels below its top edge and the orb
 * ORB_TOP pixels below it; SHELF_PAD is the glass left and right of them.
 */
#define STARSTRUCK_DESKTOP_SHELF_HEIGHT 48U
#define STARSTRUCK_DESKTOP_SHELF_MARGIN 12U
#define STARSTRUCK_DESKTOP_SHELF_PAD 24U
#define STARSTRUCK_DESKTOP_ICON_TOP 4
#define STARSTRUCK_DESKTOP_ORB_TOP 1
/*
 * Glass app windows. A slim title bar with Windows-style caption buttons on
 * the right (minimize, maximize, then a wider red close), and a thin glass
 * frame around the white body where the app draws. kernel.c maps clicks in
 * the body relative to WINDOW_BODY_X/Y, so keep these in one place.
 */
#define STARSTRUCK_DESKTOP_TITLEBAR_HEIGHT 28U
#define STARSTRUCK_DESKTOP_WINDOW_FRAME 4U
#define STARSTRUCK_DESKTOP_WINDOW_BODY_X 4
#define STARSTRUCK_DESKTOP_WINDOW_BODY_Y 28
#define STARSTRUCK_DESKTOP_CAPTION_WIDTH 26U
#define STARSTRUCK_DESKTOP_CAPTION_CLOSE_WIDTH 40U
#define STARSTRUCK_DESKTOP_CAPTION_HEIGHT 18U
#define STARSTRUCK_DESKTOP_CAPTION_GAP 2U
#define STARSTRUCK_DESKTOP_CAPTION_TOP 5
#define STARSTRUCK_DESKTOP_START_ITEMS 4U
#define STARSTRUCK_DESKTOP_START_MENU_WIDTH 360U
#define STARSTRUCK_DESKTOP_START_MENU_HEIGHT 272U
/*
 * The power strip along the bottom of the start menu: Lock, Restart and
 * Shut down, right-aligned, as Windows has them by its power button.
 * Rectangles in start_power[] in that order; widths below.
 */
#define STARSTRUCK_DESKTOP_START_POWER 3U
#define STARSTRUCK_DESKTOP_START_POWER_STRIP 32U
#define STARSTRUCK_DESKTOP_START_POWER_HEIGHT 22U
#define STARSTRUCK_DESKTOP_START_POWER_GAP 6U
/* Start menu rows: left pane, below the search pill and the PINNED label. */
#define STARSTRUCK_DESKTOP_START_ITEM_X 18
#define STARSTRUCK_DESKTOP_START_ITEM_Y 66
#define STARSTRUCK_DESKTOP_START_ITEM_STEP 38
#define STARSTRUCK_DESKTOP_START_ITEM_WIDTH 196U
#define STARSTRUCK_DESKTOP_START_ITEM_HEIGHT 34U
/* Start menu links in the right column, under the account picture:
 * Settings, then Task Manager (like Control Panel on Windows 7). */
#define STARSTRUCK_DESKTOP_START_LINKS 4U
#define STARSTRUCK_DESKTOP_START_LINK_X 238
#define STARSTRUCK_DESKTOP_START_LINK_Y 130
#define STARSTRUCK_DESKTOP_START_LINK_STEP 20
#define STARSTRUCK_DESKTOP_START_LINK_WIDTH 102U
#define STARSTRUCK_DESKTOP_START_LINK_HEIGHT 18U

/*
 * A taskbar button's name label (tooltip) sits above the shelf while the
 * pointer rests on the button: TOOLTIP_HEIGHT tall, TOOLTIP_GAP above the
 * glass, so it reaches TOOLTIP_REACH pixels above the shelf.
 */
#define STARSTRUCK_DESKTOP_TOOLTIP_HEIGHT 22U
#define STARSTRUCK_DESKTOP_TOOLTIP_GAP 6U
#define STARSTRUCK_DESKTOP_TOOLTIP_REACH \
    (STARSTRUCK_DESKTOP_TOOLTIP_HEIGHT + STARSTRUCK_DESKTOP_TOOLTIP_GAP + 2U)

/*
 * The tray: a strip added to the right end of the shelf (only when the orb
 * is shown and it fits) holding the speaker button. The icons stay centred
 * on the screen; the glass grows to the right.
 */
#define STARSTRUCK_DESKTOP_TRAY_WIDTH 40U
/*
 * The clock and date at the tray's right end: two short lines, as on
 * Windows. It is left off a screen too narrow for it.
 */
#define STARSTRUCK_DESKTOP_CLOCK_WIDTH 74U
#define STARSTRUCK_DESKTOP_VOLUME_SIZE 28U
#define STARSTRUCK_DESKTOP_VOLUME_TOP 6
/* The audio menu above the speaker (audio_menu.h draws it at this size). */
#define STARSTRUCK_DESKTOP_AUDIO_MENU_WIDTH 300U
#define STARSTRUCK_DESKTOP_AUDIO_MENU_HEIGHT 264U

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
    STARSTRUCK_DESKTOP_HIT_START_MENU,
    /* Right-column links: Settings, Task Manager, Calculator, Notepad. */
    STARSTRUCK_DESKTOP_HIT_START_LINK_0,
    STARSTRUCK_DESKTOP_HIT_START_LINK_1,
    STARSTRUCK_DESKTOP_HIT_START_LINK_2,
    STARSTRUCK_DESKTOP_HIT_START_LINK_3,
    /* The speaker button in the tray, and anywhere on the open audio menu. */
    STARSTRUCK_DESKTOP_HIT_VOLUME,
    STARSTRUCK_DESKTOP_HIT_AUDIO_MENU,
    /* Buttons 5-7 for open apps that are not pinned (kept last so the
     * values above do not change). Use starstruck_desktop_hit_dock_slot. */
    STARSTRUCK_DESKTOP_HIT_DOCK_5,
    STARSTRUCK_DESKTOP_HIT_DOCK_6,
    STARSTRUCK_DESKTOP_HIT_DOCK_7,
    /* The start menu's power strip. */
    STARSTRUCK_DESKTOP_HIT_POWER_LOCK,
    STARSTRUCK_DESKTOP_HIT_POWER_RESTART,
    STARSTRUCK_DESKTOP_HIT_POWER_SHUT_DOWN,
    /* The desktop's right-click menu and its rows. */
    STARSTRUCK_DESKTOP_HIT_CONTEXT_MENU,
    STARSTRUCK_DESKTOP_HIT_CONTEXT_ITEM_0,
    STARSTRUCK_DESKTOP_HIT_CONTEXT_ITEM_1,
    STARSTRUCK_DESKTOP_HIT_CONTEXT_ITEM_2,
    STARSTRUCK_DESKTOP_HIT_CONTEXT_ITEM_3
};

/*
 * The desktop's right-click menu: a light panel at the pointer with four
 * rows (Open Terminal, Personalize, Display settings, About), kept on the
 * screen above the taskbar.
 */
#define STARSTRUCK_DESKTOP_CONTEXT_ITEMS 4U
#define STARSTRUCK_DESKTOP_CONTEXT_WIDTH 190U
#define STARSTRUCK_DESKTOP_CONTEXT_ROW 26U
#define STARSTRUCK_DESKTOP_CONTEXT_PAD 4U

/*
 * The Welcome window's four app buttons (Files, Browser, Terminal, App
 * Store), relative to the window; they exist when the window is at least
 * this big, the size that has room for Fyxa beside them.
 */
#define STARSTRUCK_DESKTOP_WELCOME_LINKS 4U
#define STARSTRUCK_DESKTOP_WELCOME_MIN_WIDTH 420U
#define STARSTRUCK_DESKTOP_WELCOME_MIN_HEIGHT 200U

struct starstruck_desktop_rect {
    int32_t x;
    int32_t y;
    uint32_t width;
    uint32_t height;
};

/*
 * Type-to-search in the start menu. While the query is empty the left
 * pane shows the four pinned apps; typing lists up to four apps that
 * match, best first. `rows` holds the app id (1-8) on each row, 0 for an
 * empty row, and `selected` the row that Enter starts (or NONE).
 */
#define STARSTRUCK_DESKTOP_SEARCH_MAX 23U
#define STARSTRUCK_DESKTOP_SEARCH_NONE 0xFFU
struct starstruck_desktop_start_search {
    char query[STARSTRUCK_DESKTOP_SEARCH_MAX + 1U];
    uint8_t length;
    uint8_t rows[STARSTRUCK_DESKTOP_START_ITEMS];
    uint8_t count;
    uint8_t selected;
};

struct starstruck_desktop_layout {
    uint32_t width;
    uint32_t height;
    uint8_t has_shelf;
    uint8_t has_window;
    struct starstruck_desktop_rect shelf;
    struct starstruck_desktop_rect dock[STARSTRUCK_DESKTOP_DOCK_SLOTS];
    /* How many taskbar buttons there are now (PINNED_SLOTS to DOCK_SLOTS). */
    uint32_t dock_count;
    struct starstruck_desktop_rect window;
    struct starstruck_desktop_rect controls[3];
    struct starstruck_desktop_rect titlebar;
    uint8_t has_orb;
    uint8_t has_start_menu;
    uint8_t start_menu_open;
    struct starstruck_desktop_rect orb;
    struct starstruck_desktop_rect start_menu;
    struct starstruck_desktop_rect start_items[STARSTRUCK_DESKTOP_START_ITEMS];
    struct starstruck_desktop_rect start_links[STARSTRUCK_DESKTOP_START_LINKS];
    /* Lock, Restart, Shut down; zero-sized when the menu is too short. */
    struct starstruck_desktop_rect start_power[STARSTRUCK_DESKTOP_START_POWER];
    struct starstruck_desktop_start_search search;
    uint8_t context_menu_open;
    struct starstruck_desktop_rect context_menu;
    struct starstruck_desktop_rect context_items[STARSTRUCK_DESKTOP_CONTEXT_ITEMS];
    uint8_t has_volume;
    uint8_t has_audio_menu;
    uint8_t audio_menu_open;
    struct starstruck_desktop_rect volume_button;
    uint8_t has_clock;
    struct starstruck_desktop_rect clock;
    struct starstruck_desktop_rect audio_menu;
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
/* Opens or closes the audio menu; refused when the screen has no room. */
int starstruck_desktop_layout_set_audio_menu_open(
    struct starstruck_desktop_layout *layout,
    uint8_t open);
/*
 * Opens or closes the start menu; refused when the screen has no room.
 * Opening or closing it starts the search over.
 */
int starstruck_desktop_layout_set_start_menu_open(
    struct starstruck_desktop_layout *layout,
    uint8_t open);

/*
 * Open the right-click menu with its top-left corner at (x, y), moved left
 * or up as needed to stay on screen above the taskbar. Returns 1 when it
 * opened.
 */
int starstruck_desktop_layout_open_context_menu(
    struct starstruck_desktop_layout *layout, int32_t x, int32_t y);
void starstruck_desktop_layout_close_context_menu(
    struct starstruck_desktop_layout *layout);

/* Empty the query: the pinned apps come back and nothing is selected. */
void starstruck_desktop_start_search_reset(
    struct starstruck_desktop_layout *layout);
/*
 * Add a typed character to the query (letters, digits, space and simple
 * punctuation); the first match is selected. Returns 1 when it changed.
 */
int starstruck_desktop_start_search_type(
    struct starstruck_desktop_layout *layout, char c);
/* Backspace: take the last character off. Returns 1 when it changed. */
int starstruck_desktop_start_search_erase(
    struct starstruck_desktop_layout *layout);
/* Up (-1) or Down (+1) through the rows. Returns 1 when it moved. */
int starstruck_desktop_start_search_move(
    struct starstruck_desktop_layout *layout, int32_t delta);
/*
 * The app Enter starts: the selected row's app, else 0 (nothing to do,
 * for example when nothing matches).
 */
uint32_t starstruck_desktop_start_search_choice(
    const struct starstruck_desktop_layout *layout);

void starstruck_desktop_layout_hide_window(
    struct starstruck_desktop_layout *layout);

/*
 * Set how many taskbar buttons there are (5 to 8). The glass, the orb, the
 * buttons, the speaker and the menus above them move to stay centred; an
 * open window and open menus stay as they were. Returns 0 for a bad count.
 */
int starstruck_desktop_layout_set_dock_count(
    struct starstruck_desktop_layout *layout, uint32_t count);

/* The taskbar button a hit is on, or STARSTRUCK_DESKTOP_DOCK_SLOTS. */
uint32_t starstruck_desktop_hit_dock_slot(enum starstruck_desktop_hit hit);

enum starstruck_desktop_hit starstruck_desktop_hit_test(
    const struct starstruck_desktop_layout *layout,
    int32_t x,
    int32_t y);

/*
 * The dock slot the pointer rests on, for the hover highlight, or
 * STARSTRUCK_DESKTOP_DOCK_SLOTS for none (including when a window or the
 * open start menu covers that spot).
 */
uint32_t starstruck_desktop_hover_slot(
    const struct starstruck_desktop_layout *layout,
    int32_t x,
    int32_t y);

/*
 * What the pointer rests on, for hover highlights: a dock icon
 * (see starstruck_desktop_hit_dock_slot), the start orb, or a window's minimize, maximize or close
 * button; HIT_NONE for anything else (including spots that a window or the
 * open start menu covers).
 */
enum starstruck_desktop_hit starstruck_desktop_hover_target(
    const struct starstruck_desktop_layout *layout,
    int32_t x,
    int32_t y);

/*
 * The area a taskbar-only redraw must cover: the glass shelf, the shadow
 * under it, and above it the orb's hover halo and a button's name label. Returns 0 when the
 * screen has no taskbar.
 */
int starstruck_desktop_taskbar_damage(
    const struct starstruck_desktop_layout *layout,
    struct starstruck_desktop_rect *damage);

/*
 * Whether the taskbar can be redrawn on its own: nothing that is drawn over
 * the desktop (the window, the open start menu, or their shadows) may reach
 * into the taskbar area, since those surfaces blur what is behind them.
 */
int starstruck_desktop_taskbar_redraw_alone(
    const struct starstruck_desktop_layout *layout);

/*
 * The area a caption-button redraw must cover: the window's whole title bar
 * (its glass is blurred as one piece). Returns 0 when no window is shown.
 */
int starstruck_desktop_caption_damage(
    const struct starstruck_desktop_layout *layout,
    struct starstruck_desktop_rect *damage);

/*
 * Whether the title bar can be redrawn on its own: the taskbar and the open
 * start menu (with their shadows) must stay clear of it, since their glass
 * is blurred as one piece too.
 */
int starstruck_desktop_caption_redraw_alone(
    const struct starstruck_desktop_layout *layout);

/*
 * Grow a damage area (say, where a dragged window was and now is) so that a
 * clipped redraw of it gives the same pixels as a full redraw: it is kept on
 * the screen, and any glass surface it touches (the taskbar strip, the open
 * start menu, the window's title bar) is taken in whole, since each is
 * blurred as one piece. Returns 0 when nothing of it is on the screen.
 */
int starstruck_desktop_expand_damage(
    const struct starstruck_desktop_layout *layout,
    struct starstruck_desktop_rect *damage);

/*
 * The same, with more glass surfaces to take in whole: the title bars of
 * windows under the focused one, which the layout does not track. At most
 * STARSTRUCK_DESKTOP_MAX_EXTRA_SURFACES of them; returns 0 for more.
 */
#define STARSTRUCK_DESKTOP_MAX_EXTRA_SURFACES 12U
int starstruck_desktop_expand_damage_with(
    const struct starstruck_desktop_layout *layout,
    struct starstruck_desktop_rect *damage,
    const struct starstruck_desktop_rect *extra, uint32_t extra_count);

#endif
