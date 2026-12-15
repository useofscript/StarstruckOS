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
    STARSTRUCK_DESKTOP_APP_SETTINGS
};

/* The last app with a taskbar slot (slot N holds app N + 1). */
#define STARSTRUCK_DESKTOP_APP_LAST STARSTRUCK_DESKTOP_APP_SETTINGS

struct starstruck_desktop_manager {
    enum starstruck_desktop_app active_app;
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
 * Taskbar state for the renderer. Dock slot N holds app N + 1 (the same
 * mapping as clicks). The running mask has the open app's bit set, whether
 * its window is shown or minimized; the focused slot is the app whose
 * window is on screen, or STARSTRUCK_DESKTOP_DOCK_SLOTS for none.
 */
uint32_t starstruck_desktop_manager_running_mask(
    const struct starstruck_desktop_manager *manager);
uint32_t starstruck_desktop_manager_focused_slot(
    const struct starstruck_desktop_manager *manager);

#endif
