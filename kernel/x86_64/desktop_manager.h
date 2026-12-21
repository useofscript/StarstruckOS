#ifndef STARSTRUCK_X86_64_DESKTOP_MANAGER_H
#define STARSTRUCK_X86_64_DESKTOP_MANAGER_H

#include <stdint.h>
#include "desktop_layout.h"
#include "pointer.h"

enum starstruck_desktop_app {
    STARSTRUCK_DESKTOP_APP_NONE = 0,
    STARSTRUCK_DESKTOP_APP_FILE_EXPLORER,
    STARSTRUCK_DESKTOP_APP_BROWSER,
    STARSTRUCK_DESKTOP_APP_TERMINAL,
    STARSTRUCK_DESKTOP_APP_STORE,
    /* Settings, the control panel; it lives in the fifth taskbar slot. */
    STARSTRUCK_DESKTOP_APP_SETTINGS,
    /* No taskbar slot: opened with Ctrl+Shift+Esc. */
    STARSTRUCK_DESKTOP_APP_TASK_MANAGER,
    STARSTRUCK_DESKTOP_APP_CALCULATOR,
    STARSTRUCK_DESKTOP_APP_NOTEPAD
};

#define STARSTRUCK_DESKTOP_POWER_NONE 0U
#define STARSTRUCK_DESKTOP_POWER_LOCK 1U
#define STARSTRUCK_DESKTOP_POWER_RESTART 2U
#define STARSTRUCK_DESKTOP_POWER_SHUT_DOWN 3U

/* The last app id. Slot N on the taskbar holds app N + 1 (apps 1 to 5). */
#define STARSTRUCK_DESKTOP_APP_LAST STARSTRUCK_DESKTOP_APP_NOTEPAD

/* Where an open app's window is while another window has the focus. */
struct starstruck_desktop_app_window {
    struct starstruck_desktop_rect window;
    struct starstruck_desktop_rect restore_window;
    uint8_t minimized;
    uint8_t maximized;
};

/*
 * Several app windows can be on screen at once, stacked like paper. The
 * fields below `open_apps` (window, minimized, maximized, ...) always
 * describe the focused window, the one on top; the other open apps keep
 * theirs in `apps` until they get the focus back.
 */
struct starstruck_desktop_manager {
    enum starstruck_desktop_app active_app;
    /*
     * Every app that is open, shown or not: bit N is app N + 1. Apps keep
     * their place on the taskbar until they are closed or ended.
     */
    uint32_t open_apps;
    /* Open apps from the bottom of the pile to the top; the top one is
     * active_app whenever a window is on screen. */
    uint8_t stack[STARSTRUCK_DESKTOP_APP_LAST];
    uint32_t stack_count;
    struct starstruck_desktop_app_window apps[STARSTRUCK_DESKTOP_APP_LAST];
    /* Where a new window goes (the layout's default window). */
    struct starstruck_desktop_rect home_window;
    /*
     * The app on each taskbar button: the five pinned apps first, then
     * each other open app in app order. The layout gets the same count.
     */
    uint8_t taskbar[STARSTRUCK_DESKTOP_DOCK_SLOTS];
    uint32_t taskbar_count;
    /*
     * A start-menu power button that was pressed and not yet acted on:
     * one of STARSTRUCK_DESKTOP_POWER_*. The kernel acts on it (it owns
     * the screen and the hardware) and sets it back to NONE.
     */
    uint8_t power_request;
    struct starstruck_desktop_rect window;
    struct starstruck_desktop_rect restore_window;
    int32_t drag_offset_x;
    int32_t drag_offset_y;
    uint8_t window_visible;
    uint8_t minimized;
    uint8_t maximized;
    uint8_t dragging;
    /*
     * Double-click on a title bar: the kernel keeps `now_ticks` at the
     * timer's count (100 a second) before each pointer event, and the
     * last title-bar press is kept here to compare with.
     */
    uint64_t now_ticks;
    uint64_t title_press_ticks;
    int32_t title_press_x;
    int32_t title_press_y;
    uint8_t title_press_valid;
};

/* Two title-bar presses this close (ticks, pixels) are a double-click. */
#define STARSTRUCK_DESKTOP_DOUBLE_CLICK_TICKS 50U
#define STARSTRUCK_DESKTOP_DOUBLE_CLICK_SLOP 4

int starstruck_desktop_manager_init(
    struct starstruck_desktop_manager *manager,
    const struct starstruck_desktop_layout *layout);

int starstruck_desktop_manager_launch_app(
    struct starstruck_desktop_manager *manager,
    struct starstruck_desktop_layout *layout,
    enum starstruck_desktop_app app);

int starstruck_desktop_manager_handle_pointer(
    struct starstruck_desktop_manager *manager,
    struct starstruck_desktop_layout *layout,
    const struct starstruck_mouse_event *event,
    const struct starstruck_pointer_state *pointer);

/*
 * End an open app, as Task Manager's "End task" does: it leaves the
 * taskbar, and if its window is on screen the window closes. Returns 1
 * when the app was open, else 0.
 */
int starstruck_desktop_manager_end_app(
    struct starstruck_desktop_manager *manager,
    struct starstruck_desktop_layout *layout,
    enum starstruck_desktop_app app);

/*
 * Maximize the focused window, or put a maximized one back where it was,
 * as its middle caption button and a title-bar double-click do. Returns 1
 * when a window changed.
 */
int starstruck_desktop_manager_toggle_maximize(
    struct starstruck_desktop_manager *manager,
    struct starstruck_desktop_layout *layout);

/*
 * Alt+F4: close the focused window, as its close button does. Returns 1
 * when a window closed, 0 when none was on screen.
 */
int starstruck_desktop_manager_close_focused(
    struct starstruck_desktop_manager *manager,
    struct starstruck_desktop_layout *layout);

/*
 * The Windows key: open the start menu, or close it when it is open (the
 * sound menu closes too). Returns 1, since the screen always changes.
 */
int starstruck_desktop_manager_toggle_start(
    struct starstruck_desktop_manager *manager,
    struct starstruck_desktop_layout *layout);

/*
 * Alt+Tab: give the focus to the window used before the one on top (a
 * minimized one comes back). Returns 1 when the focus changed.
 */
int starstruck_desktop_manager_switch(
    struct starstruck_desktop_manager *manager,
    struct starstruck_desktop_layout *layout);

/*
 * The windows on screen under the focused one, bottom first: up to `max`
 * app ids and rectangles. Returns how many there are.
 */
uint32_t starstruck_desktop_manager_background(
    const struct starstruck_desktop_manager *manager,
    enum starstruck_desktop_app *apps,
    struct starstruck_desktop_rect *windows, uint32_t max);

/* Bit N set when app N + 1 is open (see open_apps above). */
uint32_t starstruck_desktop_manager_open_apps(
    const struct starstruck_desktop_manager *manager);

/*
 * Taskbar state for the renderer, by button (see `taskbar` above). The
 * running mask has bit N set when button N's app is open, shown or not;
 * the focused slot is the button of the app whose window has the focus,
 * or STARSTRUCK_DESKTOP_DOCK_SLOTS for none.
 */
uint32_t starstruck_desktop_manager_taskbar(
    const struct starstruck_desktop_manager *manager,
    enum starstruck_desktop_app *apps, uint32_t max);
uint32_t starstruck_desktop_manager_running_mask(
    const struct starstruck_desktop_manager *manager);
uint32_t starstruck_desktop_manager_focused_slot(
    const struct starstruck_desktop_manager *manager);

#endif
