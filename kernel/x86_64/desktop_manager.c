#include "desktop_manager.h"

static int set_window(
    struct starstruck_desktop_manager *manager,
    struct starstruck_desktop_layout *layout,
    struct starstruck_desktop_rect window)
{
    if (!starstruck_desktop_layout_set_window(
            layout, window.x, window.y, window.width, window.height))
        return 0;
    manager->window = window;
    return 1;
}

int starstruck_desktop_manager_init(
    struct starstruck_desktop_manager *manager,
    const struct starstruck_desktop_layout *layout)
{
    if (manager == 0 || layout == 0 || layout->has_window == 0U)
        return 0;

    manager->active_app = STARSTRUCK_DESKTOP_APP_NONE;
    manager->open_apps = 0U;
    manager->window = layout->window;
    manager->restore_window = layout->window;
    manager->drag_offset_x = 0;
    manager->drag_offset_y = 0;
    manager->window_visible = 1U;
    manager->minimized = 0U;
    manager->maximized = 0U;
    manager->dragging = 0U;
    return 1;
}

int starstruck_desktop_manager_launch_app(
    struct starstruck_desktop_manager *manager,
    struct starstruck_desktop_layout *layout,
    enum starstruck_desktop_app app)
{
    if (manager == 0 || layout == 0 ||
        app < STARSTRUCK_DESKTOP_APP_FILE_EXPLORER ||
        app > STARSTRUCK_DESKTOP_APP_LAST)
        return 0;
    if (!set_window(manager, layout, manager->restore_window))
        return 0;
    manager->active_app = app;
    manager->open_apps |= 1U << ((uint32_t)app - 1U);
    manager->window_visible = 1U;
    manager->minimized = 0U;
    manager->maximized = 0U;
    manager->dragging = 0U;
    return 1;
}

static enum starstruck_desktop_app app_for_hit(enum starstruck_desktop_hit hit)
{
    switch (hit) {
    case STARSTRUCK_DESKTOP_HIT_DOCK_0:
        return STARSTRUCK_DESKTOP_APP_FILE_EXPLORER;
    case STARSTRUCK_DESKTOP_HIT_DOCK_1:
        return STARSTRUCK_DESKTOP_APP_BROWSER;
    case STARSTRUCK_DESKTOP_HIT_DOCK_2:
        return STARSTRUCK_DESKTOP_APP_TERMINAL;
    case STARSTRUCK_DESKTOP_HIT_DOCK_3:
        return STARSTRUCK_DESKTOP_APP_STORE;
    case STARSTRUCK_DESKTOP_HIT_DOCK_4:
        return STARSTRUCK_DESKTOP_APP_SETTINGS;
    /* The start menu lists the same four apps, in the same order. */
    case STARSTRUCK_DESKTOP_HIT_START_ITEM_0:
        return STARSTRUCK_DESKTOP_APP_FILE_EXPLORER;
    case STARSTRUCK_DESKTOP_HIT_START_ITEM_1:
        return STARSTRUCK_DESKTOP_APP_BROWSER;
    case STARSTRUCK_DESKTOP_HIT_START_ITEM_2:
        return STARSTRUCK_DESKTOP_APP_TERMINAL;
    case STARSTRUCK_DESKTOP_HIT_START_ITEM_3:
        return STARSTRUCK_DESKTOP_APP_STORE;
    case STARSTRUCK_DESKTOP_HIT_START_LINK_0:
        return STARSTRUCK_DESKTOP_APP_SETTINGS;
    case STARSTRUCK_DESKTOP_HIT_START_LINK_1:
        return STARSTRUCK_DESKTOP_APP_TASK_MANAGER;
    case STARSTRUCK_DESKTOP_HIT_START_LINK_2:
        return STARSTRUCK_DESKTOP_APP_CALCULATOR;
    case STARSTRUCK_DESKTOP_HIT_START_LINK_3:
        return STARSTRUCK_DESKTOP_APP_NOTEPAD;
    default:
        return STARSTRUCK_DESKTOP_APP_NONE;
    }
}

static int move_window(
    struct starstruck_desktop_manager *manager,
    struct starstruck_desktop_layout *layout,
    const struct starstruck_pointer_state *pointer)
{
    int64_t x = (int64_t)pointer->x - manager->drag_offset_x;
    int64_t y = (int64_t)pointer->y - manager->drag_offset_y;
    int64_t max_x = (int64_t)layout->width - manager->window.width;
    int64_t max_y = (int64_t)layout->height - manager->window.height;

    if (max_x < 0)
        max_x = 0;
    if (max_y < 0)
        max_y = 0;
    if (x < 0)
        x = 0;
    else if (x > max_x)
        x = max_x;
    if (y < 0)
        y = 0;
    else if (y > max_y)
        y = max_y;

    if ((int32_t)x == manager->window.x && (int32_t)y == manager->window.y)
        return 0;

    manager->window.x = (int32_t)x;
    manager->window.y = (int32_t)y;
    if (manager->maximized == 0U)
        manager->restore_window = manager->window;
    return starstruck_desktop_layout_set_window(
        layout, manager->window.x, manager->window.y,
        manager->window.width, manager->window.height);
}

int starstruck_desktop_manager_handle_pointer(
    struct starstruck_desktop_manager *manager,
    struct starstruck_desktop_layout *layout,
    const struct starstruck_mouse_event *event,
    const struct starstruck_pointer_state *pointer)
{
    enum starstruck_desktop_hit hit;
    enum starstruck_desktop_app app;

    if (manager == 0 || layout == 0 || event == 0 || pointer == 0)
        return 0;

    if (manager->dragging != 0U) {
        if ((event->buttons & STARSTRUCK_MOUSE_BUTTON_LEFT) == 0U) {
            manager->dragging = 0U;
            return 1;
        }
        if (event->delta_x != 0 || event->delta_y != 0)
            return move_window(manager, layout, pointer);
        return 0;
    }

    if ((event->changed_buttons & STARSTRUCK_MOUSE_BUTTON_LEFT) == 0U)
        return 0;
    if ((event->buttons & STARSTRUCK_MOUSE_BUTTON_LEFT) == 0U)
        return 0;

    hit = starstruck_desktop_hit_test(layout, pointer->x, pointer->y);
    app = app_for_hit(hit);

    if (layout->audio_menu_open != 0U) {
        /*
         * The sound menu works like the start menu: presses inside it are
         * handled by the menu itself, and a press anywhere else closes it.
         * The orb still opens the start menu in the same click.
         */
        if (hit == STARSTRUCK_DESKTOP_HIT_AUDIO_MENU)
            return 0;
        (void)starstruck_desktop_layout_set_audio_menu_open(layout, 0U);
        if (hit == STARSTRUCK_DESKTOP_HIT_START_ORB)
            (void)starstruck_desktop_layout_set_start_menu_open(layout, 1U);
        return 1;
    }

    if (layout->start_menu_open != 0U) {
        /*
         * While the start menu is open every click belongs to it: a row
         * launches its app, and a click anywhere else just closes the menu,
         * the way Windows does. Clicks inside the menu's empty space keep
         * it open.
         */
        if (hit == STARSTRUCK_DESKTOP_HIT_START_MENU)
            return 1;
        starstruck_desktop_layout_set_start_menu_open(layout, 0U);
        if (hit == STARSTRUCK_DESKTOP_HIT_VOLUME)
            (void)starstruck_desktop_layout_set_audio_menu_open(layout, 1U);
        if ((hit >= STARSTRUCK_DESKTOP_HIT_START_ITEM_0 &&
             hit <= STARSTRUCK_DESKTOP_HIT_START_ITEM_3) ||
            (hit >= STARSTRUCK_DESKTOP_HIT_START_LINK_0 &&
             hit <= STARSTRUCK_DESKTOP_HIT_START_LINK_3))
            (void)starstruck_desktop_manager_launch_app(manager, layout, app);
        return 1;
    }

    if (hit == STARSTRUCK_DESKTOP_HIT_START_ORB)
        return starstruck_desktop_layout_set_start_menu_open(layout, 1U);

    if (hit == STARSTRUCK_DESKTOP_HIT_VOLUME)
        return starstruck_desktop_layout_set_audio_menu_open(layout, 1U);

    if (app != STARSTRUCK_DESKTOP_APP_NONE)
        return starstruck_desktop_manager_launch_app(manager, layout, app);

    switch (hit) {
    case STARSTRUCK_DESKTOP_HIT_WINDOW_CLOSE:
        if (manager->active_app >= STARSTRUCK_DESKTOP_APP_FILE_EXPLORER &&
            manager->active_app <= STARSTRUCK_DESKTOP_APP_LAST)
            manager->open_apps &= ~(1U << ((uint32_t)manager->active_app - 1U));
        manager->window_visible = 0U;
        manager->minimized = 0U;
        manager->active_app = STARSTRUCK_DESKTOP_APP_NONE;
        manager->maximized = 0U;
        manager->dragging = 0U;
        starstruck_desktop_layout_hide_window(layout);
        return 1;
    case STARSTRUCK_DESKTOP_HIT_WINDOW_MINIMIZE:
        manager->window_visible = 0U;
        manager->minimized = 1U;
        manager->dragging = 0U;
        starstruck_desktop_layout_hide_window(layout);
        return 1;
    case STARSTRUCK_DESKTOP_HIT_WINDOW_MAXIMIZE:
        if (manager->maximized != 0U) {
            manager->maximized = 0U;
            return set_window(manager, layout, manager->restore_window);
        }
        manager->restore_window = manager->window;
        manager->maximized = 1U;
        {
            struct starstruck_desktop_rect maximized = {
                /* Fill the screen down to 16 pixels above the shelf. */
                16, 16, layout->width - 32U,
                layout->height - 32U - STARSTRUCK_DESKTOP_SHELF_HEIGHT -
                    STARSTRUCK_DESKTOP_SHELF_MARGIN
            };
            return set_window(manager, layout, maximized);
        }
    case STARSTRUCK_DESKTOP_HIT_WINDOW_TITLEBAR:
        manager->dragging = 1U;
        manager->drag_offset_x = pointer->x - manager->window.x;
        manager->drag_offset_y = pointer->y - manager->window.y;
        return 1;
    default:
        return 0;
    }
}

int starstruck_desktop_manager_end_app(
    struct starstruck_desktop_manager *manager,
    struct starstruck_desktop_layout *layout,
    enum starstruck_desktop_app app)
{
    uint32_t bit;
    if (manager == 0 || layout == 0 ||
        app < STARSTRUCK_DESKTOP_APP_FILE_EXPLORER ||
        app > STARSTRUCK_DESKTOP_APP_LAST)
        return 0;
    bit = 1U << ((uint32_t)app - 1U);
    if ((manager->open_apps & bit) == 0U)
        return 0;
    manager->open_apps &= ~bit;
    if (manager->active_app == app) {
        manager->window_visible = 0U;
        manager->minimized = 0U;
        manager->active_app = STARSTRUCK_DESKTOP_APP_NONE;
        manager->maximized = 0U;
        manager->dragging = 0U;
        starstruck_desktop_layout_hide_window(layout);
    }
    return 1;
}

uint32_t starstruck_desktop_manager_open_apps(
    const struct starstruck_desktop_manager *manager)
{
    return manager != 0 ? manager->open_apps : 0U;
}

uint32_t starstruck_desktop_manager_running_mask(
    const struct starstruck_desktop_manager *manager)
{
    if (manager == 0)
        return 0U;
    return manager->open_apps & ((1U << STARSTRUCK_DESKTOP_DOCK_SLOTS) - 1U);
}

uint32_t starstruck_desktop_manager_focused_slot(
    const struct starstruck_desktop_manager *manager)
{
    uint32_t slot;
    if (manager == 0 || manager->window_visible == 0U ||
        manager->active_app < STARSTRUCK_DESKTOP_APP_FILE_EXPLORER)
        return STARSTRUCK_DESKTOP_DOCK_SLOTS;
    slot = (uint32_t)manager->active_app - 1U;
    if (slot >= STARSTRUCK_DESKTOP_DOCK_SLOTS ||
        (starstruck_desktop_manager_running_mask(manager) & (1U << slot)) == 0U)
        return STARSTRUCK_DESKTOP_DOCK_SLOTS;
    return slot;
}
