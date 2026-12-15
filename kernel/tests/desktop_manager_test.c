#include <assert.h>
#include <stdint.h>
#include <stdio.h>

#include "desktop_manager.h"

static struct starstruck_mouse_event click(void)
{
    struct starstruck_mouse_event event = {0, 0,
        STARSTRUCK_MOUSE_BUTTON_LEFT, STARSTRUCK_MOUSE_BUTTON_LEFT};
    return event;
}

static void press_at(
    struct starstruck_desktop_manager *manager,
    struct starstruck_desktop_layout *layout,
    int32_t x,
    int32_t y)
{
    struct starstruck_pointer_state pointer = {x, y, layout->width,
        layout->height, STARSTRUCK_MOUSE_BUTTON_LEFT, 0U};
    struct starstruck_mouse_event event = click();
    assert(starstruck_desktop_manager_handle_pointer(
        manager, layout, &event, &pointer));
}

int main(void)
{
    struct starstruck_desktop_layout layout;
    struct starstruck_desktop_manager manager;
    struct starstruck_pointer_state pointer;
    struct starstruck_mouse_event event;

    assert(starstruck_desktop_layout_init(&layout, 1280U, 800U));
    assert(starstruck_desktop_manager_init(&manager, &layout));
    assert(manager.window_visible == 1U);
    assert(manager.active_app == STARSTRUCK_DESKTOP_APP_NONE);
    /* The welcome window is not an app, so nothing glows on the taskbar. */
    assert(starstruck_desktop_manager_running_mask(&manager) == 0U);
    assert(starstruck_desktop_manager_focused_slot(&manager) ==
           STARSTRUCK_DESKTOP_DOCK_SLOTS);

    /* Dock slot 2 opens the terminal target. */
    press_at(&manager, &layout, 660, 760);
    assert(manager.active_app == STARSTRUCK_DESKTOP_APP_TERMINAL);
    assert(manager.window_visible == 1U);
    assert(layout.has_window == 1U);
    assert(starstruck_desktop_manager_running_mask(&manager) == 1U << 2);
    assert(starstruck_desktop_manager_focused_slot(&manager) == 2U);

    /* The App Store can launch installed applications through the manager. */
    assert(starstruck_desktop_manager_launch_app(
        &manager, &layout, STARSTRUCK_DESKTOP_APP_STORE));
    assert(manager.active_app == STARSTRUCK_DESKTOP_APP_STORE);
    /*
     * The fifth taskbar slot opens Settings and marks that slot. Apps
     * opened before it stay open on the taskbar (terminal, App Store).
     */
    press_at(&manager, &layout, layout.dock[4].x + 4, layout.dock[4].y + 4);
    assert(manager.active_app == STARSTRUCK_DESKTOP_APP_SETTINGS);
    assert(manager.window_visible == 1U);
    assert(starstruck_desktop_manager_running_mask(&manager) ==
           ((1U << 2) | (1U << 3) | (1U << 4)));
    assert(starstruck_desktop_manager_open_apps(&manager) ==
           ((1U << 2) | (1U << 3) | (1U << 4)));
    assert(starstruck_desktop_manager_focused_slot(&manager) == 4U);
    assert(!starstruck_desktop_manager_launch_app(&manager, &layout,
        (enum starstruck_desktop_app)(STARSTRUCK_DESKTOP_APP_LAST + 1)));
    assert(manager.active_app == STARSTRUCK_DESKTOP_APP_SETTINGS);

    /*
     * Task Manager has no taskbar slot: it is open, but the taskbar marks
     * and highlights only the apps that have a slot.
     */
    assert(starstruck_desktop_manager_launch_app(&manager, &layout,
           STARSTRUCK_DESKTOP_APP_TASK_MANAGER));
    assert(manager.active_app == STARSTRUCK_DESKTOP_APP_TASK_MANAGER);
    assert((starstruck_desktop_manager_open_apps(&manager) & (1U << 5)) != 0U);
    assert(starstruck_desktop_manager_running_mask(&manager) ==
           ((1U << 2) | (1U << 3) | (1U << 4)));
    assert(starstruck_desktop_manager_focused_slot(&manager) ==
           STARSTRUCK_DESKTOP_DOCK_SLOTS);
    assert(starstruck_desktop_manager_end_app(&manager, &layout,
           STARSTRUCK_DESKTOP_APP_TASK_MANAGER));
    assert(manager.window_visible == 0U);
    assert(starstruck_desktop_manager_launch_app(&manager, &layout,
           STARSTRUCK_DESKTOP_APP_SETTINGS));
    assert(starstruck_desktop_manager_launch_app(
        &manager, &layout, STARSTRUCK_DESKTOP_APP_FILE_EXPLORER));
    assert(manager.active_app == STARSTRUCK_DESKTOP_APP_FILE_EXPLORER);
    assert(!starstruck_desktop_manager_launch_app(
        &manager, &layout, STARSTRUCK_DESKTOP_APP_NONE));
    assert(!starstruck_desktop_manager_launch_app(0, &layout,
        STARSTRUCK_DESKTOP_APP_BROWSER));

    /* Maximize and restore update the window geometry. */
    press_at(&manager, &layout, 840, 270);
    assert(manager.maximized == 1U);
    assert(manager.window.x == 16 && manager.window.y == 16);
    assert(manager.window.width == 1248U && manager.window.height == 708U);
    press_at(&manager, &layout, 1198, 36);
    assert(manager.maximized == 0U);
    assert(manager.window.x == 380 && manager.window.y == 255);

    /* Drag the titlebar, then release. */
    press_at(&manager, &layout, 480, 270);
    assert(manager.dragging == 1U);
    pointer = (struct starstruck_pointer_state){
        530, 300, 1280U, 800U, STARSTRUCK_MOUSE_BUTTON_LEFT, 0U
    };
    event = (struct starstruck_mouse_event){50, 30,
        STARSTRUCK_MOUSE_BUTTON_LEFT, 0U};
    assert(starstruck_desktop_manager_handle_pointer(
        &manager, &layout, &event, &pointer));
    assert(manager.window.x == 430 && manager.window.y == 285);
    pointer.buttons = 0U;
    event = (struct starstruck_mouse_event){0, 0, 0U,
        STARSTRUCK_MOUSE_BUTTON_LEFT};
    assert(starstruck_desktop_manager_handle_pointer(
        &manager, &layout, &event, &pointer));
    assert(manager.dragging == 0U);

    /* Minimize hides the window; dock activation restores it. */
    press_at(&manager, &layout, manager.window.x + manager.window.width - 92,
             manager.window.y + 14);
    assert(manager.window_visible == 0U && manager.minimized == 1U);
    /* A minimized app stays marked as open, but nothing is focused. */
    assert(starstruck_desktop_manager_running_mask(&manager) ==
           ((1U << 0) | (1U << 2) | (1U << 3) | (1U << 4)));
    assert(starstruck_desktop_manager_focused_slot(&manager) ==
           STARSTRUCK_DESKTOP_DOCK_SLOTS);
    press_at(&manager, &layout, 620, 760);
    assert(manager.active_app == STARSTRUCK_DESKTOP_APP_BROWSER);
    assert(manager.window_visible == 1U && manager.minimized == 0U);

    /* The orb opens the start menu; a second press closes it again. */
    press_at(&manager, &layout, 530, 760);
    assert(layout.start_menu_open == 1U);
    press_at(&manager, &layout, 530, 760);
    assert(layout.start_menu_open == 0U);

    /* A start menu row launches its app and closes the menu. */
    press_at(&manager, &layout, 530, 760);
    press_at(&manager, &layout, 540, 650);
    assert(layout.start_menu_open == 0U);
    assert(manager.active_app == STARSTRUCK_DESKTOP_APP_TERMINAL);
    assert(manager.window_visible == 1U);

    /* Empty menu space keeps it open; a click outside only closes it. */
    press_at(&manager, &layout, 530, 760);
    press_at(&manager, &layout, 800, 600);
    assert(layout.start_menu_open == 1U);
    press_at(&manager, &layout, 660, 760);
    assert(layout.start_menu_open == 0U);
    assert(manager.active_app == STARSTRUCK_DESKTOP_APP_TERMINAL);

    /* Close removes the active app; invalid pointers are rejected. */
    press_at(&manager, &layout, manager.window.x + manager.window.width - 22,
             manager.window.y + 20);
    assert(manager.window_visible == 0U);
    assert(manager.active_app == STARSTRUCK_DESKTOP_APP_NONE);
    /* Only the terminal left the taskbar; the other open apps stay. */
    assert(starstruck_desktop_manager_running_mask(&manager) ==
           ((1U << 0) | (1U << 1) | (1U << 3) | (1U << 4)));
    assert(starstruck_desktop_manager_focused_slot(&manager) ==
           STARSTRUCK_DESKTOP_DOCK_SLOTS);

    /* Ending an app (Task Manager's End task) takes it off the taskbar. */
    assert(starstruck_desktop_manager_end_app(&manager, &layout,
           STARSTRUCK_DESKTOP_APP_STORE));
    assert(!starstruck_desktop_manager_end_app(&manager, &layout,
           STARSTRUCK_DESKTOP_APP_STORE));
    assert(!starstruck_desktop_manager_end_app(&manager, &layout,
           STARSTRUCK_DESKTOP_APP_TERMINAL));
    assert(starstruck_desktop_manager_running_mask(&manager) ==
           ((1U << 0) | (1U << 1) | (1U << 4)));
    /* Ending the app on screen closes its window too. */
    assert(starstruck_desktop_manager_launch_app(&manager, &layout,
           STARSTRUCK_DESKTOP_APP_BROWSER));
    assert(starstruck_desktop_manager_focused_slot(&manager) == 1U);
    assert(starstruck_desktop_manager_end_app(&manager, &layout,
           STARSTRUCK_DESKTOP_APP_BROWSER));
    assert(manager.window_visible == 0U && layout.has_window == 0U);
    assert(manager.active_app == STARSTRUCK_DESKTOP_APP_NONE);
    assert(starstruck_desktop_manager_running_mask(&manager) ==
           ((1U << 0) | (1U << 4)));
    assert(starstruck_desktop_manager_focused_slot(&manager) ==
           STARSTRUCK_DESKTOP_DOCK_SLOTS);
    assert(!starstruck_desktop_manager_end_app(0, &layout,
           STARSTRUCK_DESKTOP_APP_FILE_EXPLORER));
    assert(!starstruck_desktop_manager_end_app(&manager, &layout,
           STARSTRUCK_DESKTOP_APP_NONE));
    assert(starstruck_desktop_manager_open_apps(0) == 0U);
    assert(starstruck_desktop_manager_running_mask(0) == 0U);
    assert(!starstruck_desktop_manager_handle_pointer(0, &layout, &event, &pointer));
    assert(!starstruck_desktop_manager_handle_pointer(&manager, 0, &event, &pointer));
    assert(!starstruck_desktop_manager_handle_pointer(&manager, &layout, 0, &pointer));
    assert(!starstruck_desktop_manager_handle_pointer(&manager, &layout, &event, 0));
    assert(!starstruck_desktop_manager_init(0, &layout));

    /* The start menu's right-column links open Settings and Task Manager. */
    press_at(&manager, &layout, 530, 760);
    assert(layout.start_menu_open == 1U);
    press_at(&manager, &layout, layout.start_links[0].x + 4,
             layout.start_links[0].y + 4);
    assert(layout.start_menu_open == 0U);
    assert(manager.active_app == STARSTRUCK_DESKTOP_APP_SETTINGS);
    press_at(&manager, &layout, 530, 760);
    press_at(&manager, &layout, layout.start_links[1].x + 4,
             layout.start_links[1].y + 4);
    assert(layout.start_menu_open == 0U);
    assert(manager.active_app == STARSTRUCK_DESKTOP_APP_TASK_MANAGER);
    assert(manager.window_visible == 1U);
    press_at(&manager, &layout, 530, 760);
    press_at(&manager, &layout, layout.start_links[2].x + 4,
             layout.start_links[2].y + 4);
    assert(layout.start_menu_open == 0U);
    assert(manager.active_app == STARSTRUCK_DESKTOP_APP_CALCULATOR);
    assert(manager.window_visible == 1U);
    press_at(&manager, &layout, 530, 760);
    press_at(&manager, &layout, layout.start_links[3].x + 4,
             layout.start_links[3].y + 4);
    assert(manager.active_app == STARSTRUCK_DESKTOP_APP_NOTEPAD);
    press_at(&manager, &layout, 530, 760);
    press_at(&manager, &layout, layout.start_links[1].x + 4,
             layout.start_links[1].y + 4);
    assert(manager.active_app == STARSTRUCK_DESKTOP_APP_TASK_MANAGER);

    /* The speaker button opens the sound menu; it closes like the start menu. */
    {
        const int32_t vx = layout.volume_button.x + 8;
        const int32_t vy = layout.volume_button.y + 8;
        const int32_t mx = layout.audio_menu.x + 40;
        const int32_t my = layout.audio_menu.y + 40;
        struct starstruck_pointer_state inside = {mx, my, layout.width,
            layout.height, STARSTRUCK_MOUSE_BUTTON_LEFT, 0U};
        struct starstruck_mouse_event press = click();
        assert(layout.has_volume == 1U && layout.has_audio_menu == 1U);
        press_at(&manager, &layout, vx, vy);
        assert(layout.audio_menu_open == 1U && layout.start_menu_open == 0U);
        /* Presses inside the menu are the menu's own; the manager leaves them. */
        assert(!starstruck_desktop_manager_handle_pointer(
            &manager, &layout, &press, &inside));
        assert(layout.audio_menu_open == 1U);
        /* The speaker again closes it. */
        press_at(&manager, &layout, vx, vy);
        assert(layout.audio_menu_open == 0U);
        /* The orb closes it and opens the start menu in one press. */
        press_at(&manager, &layout, vx, vy);
        press_at(&manager, &layout, 530, 760);
        assert(layout.audio_menu_open == 0U && layout.start_menu_open == 1U);
        /* The speaker closes the start menu and opens the sound menu. */
        press_at(&manager, &layout, vx, vy);
        assert(layout.audio_menu_open == 1U && layout.start_menu_open == 0U);
        /* Anywhere else just closes it, without launching anything. */
        press_at(&manager, &layout, 600, 760);
        assert(layout.audio_menu_open == 0U);
        assert(manager.active_app == STARSTRUCK_DESKTOP_APP_TASK_MANAGER);
    }

    puts("x86-64 Aero desktop window manager tests passed");
    return 0;
}
