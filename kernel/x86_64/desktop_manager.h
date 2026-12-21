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

/* The last app id. Slot N on the taskbar holds app N + 1 (apps 1 to 5). */
#define STARSTRUCK_DESKTOP_APP_LAST STARSTRUCK_DESKTOP_APP_NOTEPAD

struct starstruck_desktop_manager {
    enum starstruck_desktop_app active_app;
    /*
     * Every app that is open, shown or not: bit N is app N + 1. Apps keep
     * their place on the taskbar until they are closed or ended; only the
     * active app's window is on screen.
     */
    uint32_t open_apps;
    struct starstruck_desktop_rect window;
    struct starstruck_desktop_rect restore_window;
    int32_t drag_offset_x;
    int32_t drag_offset_y;
    uint8_t window_visible;
    uint8_t minimized;
    uint8_t maximized;
    uint8_t dragging;
};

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

/* Bit N set when app N + 1 is open (see open_apps above). */
uint32_t starstruck_desktop_manager_open_apps(
    const struct starstruck_desktop_manager *manager);

/*
 * Taskbar state for the renderer. Dock slot N holds app N + 1 (the same
 * mapping as clicks). The running mask has a bit set for every open app
 * with a taskbar slot, shown or not; the focused slot is the app whose
 * window is on screen, or STARSTRUCK_DESKTOP_DOCK_SLOTS for none.
 */
uint32_t starstruck_desktop_manager_running_mask(
    const struct starstruck_desktop_manager *manager);
uint32_t starstruck_desktop_manager_focused_slot(
    const struct starstruck_desktop_manager *manager);

#endif
