#include "desktop_manager.h"
#include "desktop_apps.h"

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

static uint32_t app_bit(enum starstruck_desktop_app app)
{
    return 1U << ((uint32_t)app - 1U);
}

static int valid_app(enum starstruck_desktop_app app)
{
    return app >= STARSTRUCK_DESKTOP_APP_FILE_EXPLORER &&
        app <= STARSTRUCK_DESKTOP_APP_LAST;
}

/* Pinned apps on buttons 0-4, then each other open app; tell the layout. */
static void refresh_taskbar(struct starstruck_desktop_manager *manager,
    struct starstruck_desktop_layout *layout)
{
    uint32_t app, count = 0U;
    for (app = STARSTRUCK_DESKTOP_APP_FILE_EXPLORER;
         app <= STARSTRUCK_DESKTOP_APP_LAST &&
         count < STARSTRUCK_DESKTOP_DOCK_SLOTS; ++app) {
        if (count < STARSTRUCK_DESKTOP_PINNED_SLOTS ||
            (manager->open_apps & (1U << (app - 1U))) != 0U)
            manager->taskbar[count++] = (uint8_t)app;
    }
    manager->taskbar_count = count;
    if (layout != 0)
        (void)starstruck_desktop_layout_set_dock_count(layout, count);
}

/* Windows on screen now (not minimized), the focused one included. */
static uint32_t visible_count(const struct starstruck_desktop_manager *manager)
{
    uint32_t i, count = 0U;
    for (i = 0U; i < manager->stack_count; ++i) {
        enum starstruck_desktop_app app =
            (enum starstruck_desktop_app)manager->stack[i];
        if (app == manager->active_app
                ? manager->window_visible != 0U
                : manager->apps[(uint32_t)app - 1U].minimized == 0U)
            ++count;
    }
    return count;
}

/* Copy the focused window's state into its app's slot. */
static void save_active(struct starstruck_desktop_manager *manager)
{
    struct starstruck_desktop_app_window *slot;
    if (!valid_app(manager->active_app) ||
        (manager->open_apps & app_bit(manager->active_app)) == 0U)
        return;
    slot = &manager->apps[(uint32_t)manager->active_app - 1U];
    slot->window = manager->window;
    slot->restore_window = manager->restore_window;
    slot->minimized = manager->minimized;
    slot->maximized = manager->maximized;
}

static void stack_remove(struct starstruck_desktop_manager *manager,
    enum starstruck_desktop_app app)
{
    uint32_t i, j = 0U;
    for (i = 0U; i < manager->stack_count; ++i)
        if (manager->stack[i] != (uint8_t)app)
            manager->stack[j++] = manager->stack[i];
    manager->stack_count = j;
}

/* Put an app on top of the pile. */
static void stack_raise(struct starstruck_desktop_manager *manager,
    enum starstruck_desktop_app app)
{
    stack_remove(manager, app);
    if (manager->stack_count < STARSTRUCK_DESKTOP_APP_LAST)
        manager->stack[manager->stack_count++] = (uint8_t)app;
}

/* Make an app's saved window the focused one; it is shown unminimized. */
static int load_app(struct starstruck_desktop_manager *manager,
    struct starstruck_desktop_layout *layout, enum starstruck_desktop_app app)
{
    struct starstruck_desktop_app_window *slot =
        &manager->apps[(uint32_t)app - 1U];
    if (!set_window(manager, layout, slot->window))
        return 0;
    manager->active_app = app;
    manager->restore_window = slot->restore_window;
    manager->maximized = slot->maximized;
    manager->minimized = 0U;
    slot->minimized = 0U;
    manager->window_visible = 1U;
    manager->dragging = 0U;
    manager->resizing = 0U;
    manager->snap = STARSTRUCK_DESKTOP_SNAP_NONE;
    return 1;
}

/* Bring an open app's window to the top and give it the focus. */
static int focus_app(struct starstruck_desktop_manager *manager,
    struct starstruck_desktop_layout *layout, enum starstruck_desktop_app app)
{
    if (app == manager->active_app && manager->window_visible != 0U) {
        stack_raise(manager, app);
        return 1;
    }
    save_active(manager);
    stack_raise(manager, app);
    return load_app(manager, layout, app);
}

/*
 * The focused window went away (closed, ended or minimized): give the
 * focus to the highest window still on screen. With none left, nothing
 * has the focus and the desktop shows no window.
 */
static void focus_next(struct starstruck_desktop_manager *manager,
    struct starstruck_desktop_layout *layout)
{
    uint32_t i = manager->stack_count;
    while (i > 0U) {
        enum starstruck_desktop_app app =
            (enum starstruck_desktop_app)manager->stack[--i];
        if (app != manager->active_app &&
            manager->apps[(uint32_t)app - 1U].minimized == 0U) {
            save_active(manager);
            stack_raise(manager, app);
            (void)load_app(manager, layout, app);
            return;
        }
    }
    manager->window_visible = 0U;
    manager->dragging = 0U;
    manager->resizing = 0U;
    manager->snap = STARSTRUCK_DESKTOP_SNAP_NONE;
    starstruck_desktop_layout_hide_window(layout);
}

/* Close the focused app's window and take it off the taskbar. */
static void close_active(struct starstruck_desktop_manager *manager,
    struct starstruck_desktop_layout *layout)
{
    enum starstruck_desktop_app closed = manager->active_app;
    if (valid_app(closed)) {
        manager->open_apps &= ~app_bit(closed);
        stack_remove(manager, closed);
        refresh_taskbar(manager, layout);
    }
    manager->minimized = 0U;
    manager->maximized = 0U;
    manager->dragging = 0U;
    manager->resizing = 0U;
    manager->snap = STARSTRUCK_DESKTOP_SNAP_NONE;
    manager->active_app = STARSTRUCK_DESKTOP_APP_NONE;
    focus_next(manager, layout);
    if (manager->active_app == STARSTRUCK_DESKTOP_APP_NONE ||
        manager->active_app == closed) {
        manager->active_app = STARSTRUCK_DESKTOP_APP_NONE;
        manager->window_visible = 0U;
        starstruck_desktop_layout_hide_window(layout);
    }
}

/* The topmost window under the focused one that holds (x, y), if any. */
static enum starstruck_desktop_app background_at(
    const struct starstruck_desktop_manager *manager, int32_t x, int32_t y)
{
    uint32_t i = manager->stack_count;
    while (i > 0U) {
        enum starstruck_desktop_app app =
            (enum starstruck_desktop_app)manager->stack[--i];
        const struct starstruck_desktop_app_window *slot =
            &manager->apps[(uint32_t)app - 1U];
        if (app == manager->active_app || slot->minimized != 0U)
            continue;
        if (x >= slot->window.x && y >= slot->window.y &&
            (int64_t)x < (int64_t)slot->window.x + slot->window.width &&
            (int64_t)y < (int64_t)slot->window.y + slot->window.height)
            return app;
    }
    return STARSTRUCK_DESKTOP_APP_NONE;
}

int starstruck_desktop_manager_init(
    struct starstruck_desktop_manager *manager,
    const struct starstruck_desktop_layout *layout)
{
    uint32_t i;
    if (manager == 0 || layout == 0 || layout->has_window == 0U)
        return 0;

    manager->active_app = STARSTRUCK_DESKTOP_APP_NONE;
    manager->open_apps = 0U;
    manager->stack_count = 0U;
    for (i = 0U; i < STARSTRUCK_DESKTOP_APP_LAST; ++i) {
        manager->stack[i] = 0U;
        manager->apps[i].window = layout->window;
        manager->apps[i].restore_window = layout->window;
        manager->apps[i].minimized = 0U;
        manager->apps[i].maximized = 0U;
    }
    manager->home_window = layout->window;
    manager->power_request = STARSTRUCK_DESKTOP_POWER_NONE;
    manager->context_request = STARSTRUCK_DESKTOP_CONTEXT_NONE;
    refresh_taskbar(manager, 0);
    manager->window = layout->window;
    manager->restore_window = layout->window;
    manager->drag_offset_x = 0;
    manager->drag_offset_y = 0;
    manager->now_ticks = 0U;
    manager->title_press_ticks = 0U;
    manager->title_press_x = 0;
    manager->title_press_y = 0;
    manager->title_press_valid = 0U;
    manager->resizing = 0U;
    manager->resize_edges = 0U;
    manager->resize_start = manager->window;
    manager->resize_press_x = 0;
    manager->resize_press_y = 0;
    manager->snap = STARSTRUCK_DESKTOP_SNAP_NONE;
    manager->window_visible = 1U;
    manager->minimized = 0U;
    manager->maximized = 0U;
    manager->dragging = 0U;
    manager->resizing = 0U;
    manager->snap = STARSTRUCK_DESKTOP_SNAP_NONE;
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
    if ((manager->open_apps & app_bit(app)) != 0U)
        return focus_app(manager, layout, app);
    {
        /*
         * A new window opens where the welcome window was, stepped down
         * and right for each window already on screen so none hides
         * another exactly, as Windows cascades them.
         */
        struct starstruck_desktop_app_window *slot =
            &manager->apps[(uint32_t)app - 1U];
        struct starstruck_desktop_rect window = manager->home_window;
        uint32_t shown = visible_count(manager) % 6U;
        int64_t x = (int64_t)window.x + (int64_t)shown * 28;
        int64_t y = (int64_t)window.y + (int64_t)shown * 28;
        if (x + window.width > layout->width)
            x = (int64_t)layout->width - window.width;
        if (y + window.height > layout->height)
            y = (int64_t)layout->height - window.height;
        if (x < 0) x = 0;
        if (y < 0) y = 0;
        window.x = (int32_t)x;
        window.y = (int32_t)y;
        slot->window = window;
        slot->restore_window = window;
        slot->minimized = 0U;
        slot->maximized = 0U;
    }
    save_active(manager);
    manager->open_apps |= app_bit(app);
    refresh_taskbar(manager, layout);
    stack_raise(manager, app);
    return load_app(manager, layout, app);
}

static enum starstruck_desktop_app app_for_hit(
    const struct starstruck_desktop_manager *manager,
    const struct starstruck_desktop_layout *layout,
    enum starstruck_desktop_hit hit)
{
    uint32_t slot = starstruck_desktop_hit_dock_slot(hit);
    if (slot < manager->taskbar_count)
        return (enum starstruck_desktop_app)manager->taskbar[slot];
    /* The start menu's rows show the pinned apps or the search results. */
    if (hit >= STARSTRUCK_DESKTOP_HIT_START_ITEM_0 &&
        hit <= STARSTRUCK_DESKTOP_HIT_START_ITEM_3)
        return (enum starstruck_desktop_app)
            layout->search.rows[hit - STARSTRUCK_DESKTOP_HIT_START_ITEM_0];
    switch (hit) {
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

/* The maximized window's place: the screen, 16 px in, above the shelf. */
static struct starstruck_desktop_rect work_area(
    const struct starstruck_desktop_layout *layout)
{
    struct starstruck_desktop_rect area = {
        16, 16, layout->width - 32U,
        layout->height - 32U - STARSTRUCK_DESKTOP_SHELF_HEIGHT -
            STARSTRUCK_DESKTOP_SHELF_MARGIN
    };
    return area;
}

int starstruck_desktop_manager_snap_rect(
    const struct starstruck_desktop_layout *layout, uint32_t snap,
    struct starstruck_desktop_rect *out)
{
    struct starstruck_desktop_rect area;
    uint32_t half;
    if (layout == 0 || out == 0 || snap == STARSTRUCK_DESKTOP_SNAP_NONE ||
        snap > STARSTRUCK_DESKTOP_SNAP_MAXIMIZE || layout->width < 160U ||
        layout->height < 160U)
        return 0;
    area = work_area(layout);
    if (snap == STARSTRUCK_DESKTOP_SNAP_MAXIMIZE) {
        *out = area;
        return 1;
    }
    /* Two halves with the same 16 px gap between them as at the sides. */
    half = (area.width - 16U) / 2U;
    out->x = snap == STARSTRUCK_DESKTOP_SNAP_LEFT ? area.x :
        area.x + (int32_t)area.width - (int32_t)half;
    out->y = area.y;
    out->width = half;
    out->height = area.height;
    return 1;
}

uint32_t starstruck_desktop_manager_resize_edges_at(
    const struct starstruck_desktop_manager *manager, int32_t x, int32_t y)
{
    const struct starstruck_desktop_rect *w;
    int64_t left, right, top, bottom;
    uint32_t edges = 0U;
    if (manager == 0 || manager->window_visible == 0U ||
        manager->minimized != 0U || manager->maximized != 0U)
        return 0U;
    w = &manager->window;
    left = w->x;
    top = w->y;
    right = (int64_t)w->x + w->width;
    bottom = (int64_t)w->y + w->height;
    /* Outside the band entirely: nothing to grab. */
    if (x < left - STARSTRUCK_DESKTOP_RESIZE_OUTSIDE ||
        x >= right + STARSTRUCK_DESKTOP_RESIZE_OUTSIDE ||
        y < top - STARSTRUCK_DESKTOP_RESIZE_OUTSIDE ||
        y >= bottom + STARSTRUCK_DESKTOP_RESIZE_OUTSIDE)
        return 0U;
    if (x < left + STARSTRUCK_DESKTOP_RESIZE_INSIDE)
        edges |= STARSTRUCK_DESKTOP_RESIZE_LEFT;
    else if (x >= right - STARSTRUCK_DESKTOP_RESIZE_INSIDE)
        edges |= STARSTRUCK_DESKTOP_RESIZE_RIGHT;
    if (y < top)
        edges |= STARSTRUCK_DESKTOP_RESIZE_TOP;
    else if (y >= bottom - STARSTRUCK_DESKTOP_RESIZE_INSIDE)
        edges |= STARSTRUCK_DESKTOP_RESIZE_BOTTOM;
    return edges;
}

static int resize_window(struct starstruck_desktop_manager *manager,
    struct starstruck_desktop_layout *layout,
    const struct starstruck_pointer_state *pointer)
{
    const struct starstruck_desktop_rect *start = &manager->resize_start;
    int64_t dx = (int64_t)pointer->x - manager->resize_press_x;
    int64_t dy = (int64_t)pointer->y - manager->resize_press_y;
    int64_t left = start->x, top = start->y;
    int64_t right = (int64_t)start->x + start->width;
    int64_t bottom = (int64_t)start->y + start->height;
    struct starstruck_desktop_rect next;
    uint8_t edges = manager->resize_edges;

    if ((edges & STARSTRUCK_DESKTOP_RESIZE_LEFT) != 0U) {
        left += dx;
        if (left < 0)
            left = 0;
        if (right - left < STARSTRUCK_DESKTOP_MIN_WINDOW_WIDTH)
            left = right - STARSTRUCK_DESKTOP_MIN_WINDOW_WIDTH;
    }
    if ((edges & STARSTRUCK_DESKTOP_RESIZE_RIGHT) != 0U) {
        right += dx;
        if (right > (int64_t)layout->width)
            right = layout->width;
        if (right - left < STARSTRUCK_DESKTOP_MIN_WINDOW_WIDTH)
            right = left + STARSTRUCK_DESKTOP_MIN_WINDOW_WIDTH;
    }
    if ((edges & STARSTRUCK_DESKTOP_RESIZE_TOP) != 0U) {
        top += dy;
        if (top < 0)
            top = 0;
        if (bottom - top < STARSTRUCK_DESKTOP_MIN_WINDOW_HEIGHT)
            top = bottom - STARSTRUCK_DESKTOP_MIN_WINDOW_HEIGHT;
    }
    if ((edges & STARSTRUCK_DESKTOP_RESIZE_BOTTOM) != 0U) {
        bottom += dy;
        if (bottom > (int64_t)layout->height)
            bottom = layout->height;
        if (bottom - top < STARSTRUCK_DESKTOP_MIN_WINDOW_HEIGHT)
            bottom = top + STARSTRUCK_DESKTOP_MIN_WINDOW_HEIGHT;
    }
    /* A window that started smaller than the minimum keeps its size. */
    if (left < 0 || top < 0 || right > (int64_t)layout->width ||
        bottom > (int64_t)layout->height)
        return 0;
    next.x = (int32_t)left;
    next.y = (int32_t)top;
    next.width = (uint32_t)(right - left);
    next.height = (uint32_t)(bottom - top);
    if (next.x == manager->window.x && next.y == manager->window.y &&
        next.width == manager->window.width &&
        next.height == manager->window.height)
        return 0;
    if (!set_window(manager, layout, next))
        return 0;
    manager->restore_window = next;
    return 1;
}

/* Which snap a title-bar drag with the pointer here would end in. */
static uint8_t snap_at(const struct starstruck_desktop_layout *layout,
    const struct starstruck_pointer_state *pointer)
{
    if (pointer->y <= 0)
        return STARSTRUCK_DESKTOP_SNAP_MAXIMIZE;
    if (pointer->x <= 0)
        return STARSTRUCK_DESKTOP_SNAP_LEFT;
    if (pointer->x >= (int32_t)layout->width - 1)
        return STARSTRUCK_DESKTOP_SNAP_RIGHT;
    return STARSTRUCK_DESKTOP_SNAP_NONE;
}

static int toggle_maximize(struct starstruck_desktop_manager *manager,
    struct starstruck_desktop_layout *layout)
{
    if (manager->window_visible == 0U)
        return 0;
    if (manager->maximized != 0U) {
        manager->maximized = 0U;
        return set_window(manager, layout, manager->restore_window);
    }
    manager->restore_window = manager->window;
    manager->maximized = 1U;
    return set_window(manager, layout, work_area(layout));
}

int starstruck_desktop_manager_toggle_maximize(
    struct starstruck_desktop_manager *manager,
    struct starstruck_desktop_layout *layout)
{
    if (manager == 0 || layout == 0)
        return 0;
    manager->dragging = 0U;
    manager->resizing = 0U;
    manager->snap = STARSTRUCK_DESKTOP_SNAP_NONE;
    return toggle_maximize(manager, layout);
}

int starstruck_desktop_manager_close_focused(
    struct starstruck_desktop_manager *manager,
    struct starstruck_desktop_layout *layout)
{
    if (manager == 0 || layout == 0 || manager->window_visible == 0U ||
        manager->active_app == STARSTRUCK_DESKTOP_APP_NONE)
        return 0;
    close_active(manager, layout);
    return 1;
}

int starstruck_desktop_manager_toggle_start(
    struct starstruck_desktop_manager *manager,
    struct starstruck_desktop_layout *layout)
{
    if (manager == 0 || layout == 0)
        return 0;
    manager->dragging = 0U;
    manager->resizing = 0U;
    manager->snap = STARSTRUCK_DESKTOP_SNAP_NONE;
    (void)starstruck_desktop_layout_set_audio_menu_open(layout, 0U);
    (void)starstruck_desktop_layout_set_start_menu_open(layout,
        layout->start_menu_open == 0U ? 1U : 0U);
    return 1;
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

    if (manager->resizing != 0U) {
        if ((event->buttons & STARSTRUCK_MOUSE_BUTTON_LEFT) == 0U) {
            manager->resizing = 0U;
            return 1;
        }
        if (event->delta_x != 0 || event->delta_y != 0)
            return resize_window(manager, layout, pointer);
        return 0;
    }

    if (manager->dragging != 0U) {
        if ((event->buttons & STARSTRUCK_MOUSE_BUTTON_LEFT) == 0U) {
            uint8_t snap = manager->snap;
            struct starstruck_desktop_rect place;
            manager->dragging = 0U;
            manager->snap = STARSTRUCK_DESKTOP_SNAP_NONE;
            /* Let go at an edge: snap to that half, or maximize. */
            if (snap == STARSTRUCK_DESKTOP_SNAP_MAXIMIZE) {
                if (manager->maximized == 0U)
                    (void)toggle_maximize(manager, layout);
            } else if (snap != STARSTRUCK_DESKTOP_SNAP_NONE &&
                       starstruck_desktop_manager_snap_rect(layout, snap,
                           &place) &&
                       set_window(manager, layout, place)) {
                manager->maximized = 0U;
                manager->restore_window = place;
            }
            return 1;
        }
        if (event->delta_x != 0 || event->delta_y != 0) {
            uint8_t snap = snap_at(layout, pointer);
            int moved = move_window(manager, layout, pointer);
            if (snap != manager->snap) {
                manager->snap = snap;
                return 1;
            }
            return moved;
        }
        return 0;
    }

    /*
     * Right-click on the empty desktop opens its menu there; a right-click
     * anywhere else closes menus that are open, as on Windows.
     */
    if ((event->changed_buttons & STARSTRUCK_MOUSE_BUTTON_RIGHT) != 0U &&
        (event->buttons & STARSTRUCK_MOUSE_BUTTON_RIGHT) != 0U) {
        int was_menu = layout->context_menu_open != 0U ||
            layout->start_menu_open != 0U || layout->audio_menu_open != 0U;
        hit = starstruck_desktop_hit_test(layout, pointer->x, pointer->y);
        starstruck_desktop_layout_close_context_menu(layout);
        (void)starstruck_desktop_layout_set_start_menu_open(layout, 0U);
        (void)starstruck_desktop_layout_set_audio_menu_open(layout, 0U);
        if ((hit == STARSTRUCK_DESKTOP_HIT_NONE ||
             hit == STARSTRUCK_DESKTOP_HIT_CONTEXT_MENU ||
             (hit >= STARSTRUCK_DESKTOP_HIT_CONTEXT_ITEM_0 &&
              hit <= STARSTRUCK_DESKTOP_HIT_CONTEXT_ITEM_3)) &&
            background_at(manager, pointer->x, pointer->y) ==
                STARSTRUCK_DESKTOP_APP_NONE &&
            starstruck_desktop_manager_resize_edges_at(manager, pointer->x,
                pointer->y) == 0U)
            return starstruck_desktop_layout_open_context_menu(layout,
                pointer->x, pointer->y) || was_menu;
        return was_menu;
    }

    if ((event->changed_buttons & STARSTRUCK_MOUSE_BUTTON_LEFT) == 0U)
        return 0;
    if ((event->buttons & STARSTRUCK_MOUSE_BUTTON_LEFT) == 0U)
        return 0;

    hit = starstruck_desktop_hit_test(layout, pointer->x, pointer->y);
    app = app_for_hit(manager, layout, hit);

    if (layout->context_menu_open != 0U) {
        /* A row is chosen; a press anywhere else only closes the menu. */
        if (hit == STARSTRUCK_DESKTOP_HIT_CONTEXT_MENU)
            return 0;
        starstruck_desktop_layout_close_context_menu(layout);
        if (hit >= STARSTRUCK_DESKTOP_HIT_CONTEXT_ITEM_0 &&
            hit <= STARSTRUCK_DESKTOP_HIT_CONTEXT_ITEM_3)
            manager->context_request = (uint8_t)(
                STARSTRUCK_DESKTOP_CONTEXT_TERMINAL +
                (hit - STARSTRUCK_DESKTOP_HIT_CONTEXT_ITEM_0));
        return 1;
    }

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
        if (hit >= STARSTRUCK_DESKTOP_HIT_POWER_LOCK &&
            hit <= STARSTRUCK_DESKTOP_HIT_POWER_SHUT_DOWN) {
            manager->power_request = (uint8_t)(STARSTRUCK_DESKTOP_POWER_LOCK +
                (uint32_t)(hit - STARSTRUCK_DESKTOP_HIT_POWER_LOCK));
            return 1;
        }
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

    if (app != STARSTRUCK_DESKTOP_APP_NONE) {
        /* As on Windows, the focused app's taskbar button minimizes it. */
        if (starstruck_desktop_hit_dock_slot(hit) <
                STARSTRUCK_DESKTOP_DOCK_SLOTS &&
            app == manager->active_app && manager->window_visible != 0U)
            hit = STARSTRUCK_DESKTOP_HIT_WINDOW_MINIMIZE;
        else
            return starstruck_desktop_manager_launch_app(manager, layout, app);
    }

    /*
     * A press on the focused window's edge or corner (or just outside it)
     * starts a resize, as on Windows.
     */
    if (hit == STARSTRUCK_DESKTOP_HIT_NONE ||
        hit == STARSTRUCK_DESKTOP_HIT_WINDOW_BODY ||
        hit == STARSTRUCK_DESKTOP_HIT_WINDOW_TITLEBAR) {
        uint32_t edges = starstruck_desktop_manager_resize_edges_at(
            manager, pointer->x, pointer->y);
        if (edges != 0U) {
            manager->resizing = 1U;
            manager->resize_edges = (uint8_t)edges;
            manager->resize_start = manager->window;
            manager->resize_press_x = pointer->x;
            manager->resize_press_y = pointer->y;
            manager->title_press_valid = 0U;
            return 1;
        }
    }

    /*
     * A press on a window under the focused one brings it to the top and
     * gives it the focus. A press on its title bar or buttons then counts
     * on the raised window, so one press can raise and start a drag.
     */
    if (hit == STARSTRUCK_DESKTOP_HIT_NONE) {
        enum starstruck_desktop_app under =
            background_at(manager, pointer->x, pointer->y);
        if (under == STARSTRUCK_DESKTOP_APP_NONE)
            return 0;
        if (!focus_app(manager, layout, under))
            return 0;
        hit = starstruck_desktop_hit_test(layout, pointer->x, pointer->y);
        if (hit != STARSTRUCK_DESKTOP_HIT_WINDOW_TITLEBAR &&
            hit != STARSTRUCK_DESKTOP_HIT_WINDOW_CLOSE &&
            hit != STARSTRUCK_DESKTOP_HIT_WINDOW_MINIMIZE &&
            hit != STARSTRUCK_DESKTOP_HIT_WINDOW_MAXIMIZE)
            return 1;
    }

    /* The Welcome window's app buttons start their app. */
    if (hit == STARSTRUCK_DESKTOP_HIT_WINDOW_BODY &&
        manager->active_app == STARSTRUCK_DESKTOP_APP_NONE) {
        struct starstruck_desktop_rect link;
        uint32_t i;
        for (i = 0U; i < STARSTRUCK_DESKTOP_WELCOME_LINKS; ++i) {
            if (starstruck_desktop_welcome_link(&manager->window, i, &link) &&
                pointer->x >= link.x &&
                pointer->x < link.x + (int32_t)link.width &&
                pointer->y >= link.y &&
                pointer->y < link.y + (int32_t)link.height)
                return starstruck_desktop_manager_launch_app(manager, layout,
                    (enum starstruck_desktop_app)(i + 1U));
        }
        return 0;
    }

    switch (hit) {
    case STARSTRUCK_DESKTOP_HIT_WINDOW_CLOSE:
        close_active(manager, layout);
        return 1;
    case STARSTRUCK_DESKTOP_HIT_WINDOW_MINIMIZE:
        manager->minimized = 1U;
        manager->dragging = 0U;
        manager->resizing = 0U;
        manager->snap = STARSTRUCK_DESKTOP_SNAP_NONE;
        save_active(manager);
        focus_next(manager, layout);
        return 1;
    case STARSTRUCK_DESKTOP_HIT_WINDOW_MAXIMIZE:
        return toggle_maximize(manager, layout);
    case STARSTRUCK_DESKTOP_HIT_WINDOW_TITLEBAR:
        /* A second press close by, soon after, is a double-click. */
        if (manager->title_press_valid != 0U &&
            manager->now_ticks - manager->title_press_ticks <=
                STARSTRUCK_DESKTOP_DOUBLE_CLICK_TICKS &&
            pointer->x - manager->title_press_x <=
                STARSTRUCK_DESKTOP_DOUBLE_CLICK_SLOP &&
            manager->title_press_x - pointer->x <=
                STARSTRUCK_DESKTOP_DOUBLE_CLICK_SLOP &&
            pointer->y - manager->title_press_y <=
                STARSTRUCK_DESKTOP_DOUBLE_CLICK_SLOP &&
            manager->title_press_y - pointer->y <=
                STARSTRUCK_DESKTOP_DOUBLE_CLICK_SLOP) {
            manager->title_press_valid = 0U;
            return toggle_maximize(manager, layout);
        }
        manager->title_press_valid = 1U;
        manager->title_press_ticks = manager->now_ticks;
        manager->title_press_x = pointer->x;
        manager->title_press_y = pointer->y;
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
    if (manager->active_app == app) {
        close_active(manager, layout);
        return 1;
    }
    manager->open_apps &= ~bit;
    stack_remove(manager, app);
    refresh_taskbar(manager, layout);
    return 1;
}

int starstruck_desktop_manager_switch(
    struct starstruck_desktop_manager *manager,
    struct starstruck_desktop_layout *layout)
{
    uint32_t i;
    if (manager == 0 || layout == 0 || manager->stack_count == 0U)
        return 0;
    /* One app, minimized or not focused: bring it back. */
    if (manager->stack_count == 1U) {
        enum starstruck_desktop_app only =
            (enum starstruck_desktop_app)manager->stack[0];
        if (only == manager->active_app && manager->window_visible != 0U)
            return 0;
        return focus_app(manager, layout, only);
    }
    /* The one just under the focused app in the pile was used last. */
    i = manager->stack_count;
    while (i > 0U) {
        enum starstruck_desktop_app app =
            (enum starstruck_desktop_app)manager->stack[--i];
        if (app == manager->active_app && manager->window_visible != 0U)
            continue;
        return focus_app(manager, layout, app);
    }
    return 0;
}

uint32_t starstruck_desktop_manager_background(
    const struct starstruck_desktop_manager *manager,
    enum starstruck_desktop_app *apps,
    struct starstruck_desktop_rect *windows, uint32_t max)
{
    uint32_t i, count = 0U;
    if (manager == 0)
        return 0U;
    for (i = 0U; i < manager->stack_count; ++i) {
        enum starstruck_desktop_app app =
            (enum starstruck_desktop_app)manager->stack[i];
        const struct starstruck_desktop_app_window *slot =
            &manager->apps[(uint32_t)app - 1U];
        if (app == manager->active_app || slot->minimized != 0U)
            continue;
        if (count < max) {
            if (apps != 0) apps[count] = app;
            if (windows != 0) windows[count] = slot->window;
        }
        ++count;
    }
    return count < max ? count : max;
}

uint32_t starstruck_desktop_manager_open_apps(
    const struct starstruck_desktop_manager *manager)
{
    return manager != 0 ? manager->open_apps : 0U;
}

uint32_t starstruck_desktop_manager_taskbar(
    const struct starstruck_desktop_manager *manager,
    enum starstruck_desktop_app *apps, uint32_t max)
{
    uint32_t i;
    if (manager == 0)
        return 0U;
    for (i = 0U; i < manager->taskbar_count && i < max; ++i)
        if (apps != 0)
            apps[i] = (enum starstruck_desktop_app)manager->taskbar[i];
    return i;
}

uint32_t starstruck_desktop_manager_running_mask(
    const struct starstruck_desktop_manager *manager)
{
    uint32_t i, mask = 0U;
    if (manager == 0)
        return 0U;
    for (i = 0U; i < manager->taskbar_count; ++i)
        if ((manager->open_apps & (1U << (manager->taskbar[i] - 1U))) != 0U)
            mask |= 1U << i;
    return mask;
}

uint32_t starstruck_desktop_manager_focused_slot(
    const struct starstruck_desktop_manager *manager)
{
    uint32_t i;
    if (manager == 0 || manager->window_visible == 0U ||
        !valid_app(manager->active_app) ||
        (manager->open_apps & app_bit(manager->active_app)) == 0U)
        return STARSTRUCK_DESKTOP_DOCK_SLOTS;
    for (i = 0U; i < manager->taskbar_count; ++i)
        if (manager->taskbar[i] == (uint8_t)manager->active_app)
            return i;
    return STARSTRUCK_DESKTOP_DOCK_SLOTS;
}
