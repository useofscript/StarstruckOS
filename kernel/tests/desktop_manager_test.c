#include <assert.h>
#include <stdint.h>
#include <stdio.h>

#include "desktop_manager.h"
#include "desktop_apps.h"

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
     * Task Manager is not pinned, so while it is open it gets a sixth
     * taskbar button after the five pinned ones; the glass grows to fit.
     */
    {
        const uint32_t five_wide = layout.shelf.width;
        enum starstruck_desktop_app bar[STARSTRUCK_DESKTOP_DOCK_SLOTS];
        assert(layout.dock_count == STARSTRUCK_DESKTOP_PINNED_SLOTS);
        assert(starstruck_desktop_manager_launch_app(&manager, &layout,
               STARSTRUCK_DESKTOP_APP_TASK_MANAGER));
        assert(manager.active_app == STARSTRUCK_DESKTOP_APP_TASK_MANAGER);
        assert((starstruck_desktop_manager_open_apps(&manager) & (1U << 5)) != 0U);
        assert(starstruck_desktop_manager_taskbar(&manager, bar,
               STARSTRUCK_DESKTOP_DOCK_SLOTS) == 6U);
        assert(bar[5] == STARSTRUCK_DESKTOP_APP_TASK_MANAGER);
        assert(layout.dock_count == 6U && layout.shelf.width > five_wide);
        assert(starstruck_desktop_manager_running_mask(&manager) ==
               ((1U << 2) | (1U << 3) | (1U << 4) | (1U << 5)));
        assert(starstruck_desktop_manager_focused_slot(&manager) == 5U);
        /* Its button works like any other: here it minimizes it. */
        press_at(&manager, &layout, layout.dock[5].x + 4, layout.dock[5].y + 4);
        assert(manager.apps[STARSTRUCK_DESKTOP_APP_TASK_MANAGER - 1].minimized == 1U);
        press_at(&manager, &layout, layout.dock[5].x + 4, layout.dock[5].y + 4);
        assert(manager.active_app == STARSTRUCK_DESKTOP_APP_TASK_MANAGER);
        assert(manager.window_visible == 1U);
        assert(starstruck_desktop_manager_end_app(&manager, &layout,
               STARSTRUCK_DESKTOP_APP_TASK_MANAGER));
        /* Once it ends, its button goes and the glass shrinks back. */
        assert(layout.dock_count == STARSTRUCK_DESKTOP_PINNED_SLOTS);
        assert(layout.shelf.width == five_wide);
        assert(starstruck_desktop_manager_taskbar(0, bar, 8U) == 0U);
    }
    /* Several windows stay on screen: the one under it gets the focus. */
    assert(manager.window_visible == 1U);
    assert(manager.active_app == STARSTRUCK_DESKTOP_APP_SETTINGS);
    assert(starstruck_desktop_manager_launch_app(&manager, &layout,
           STARSTRUCK_DESKTOP_APP_SETTINGS));
    assert(starstruck_desktop_manager_launch_app(
        &manager, &layout, STARSTRUCK_DESKTOP_APP_FILE_EXPLORER));
    assert(manager.active_app == STARSTRUCK_DESKTOP_APP_FILE_EXPLORER);
    assert(!starstruck_desktop_manager_launch_app(
        &manager, &layout, STARSTRUCK_DESKTOP_APP_NONE));
    assert(!starstruck_desktop_manager_launch_app(0, &layout,
        STARSTRUCK_DESKTOP_APP_BROWSER));

    /*
     * New windows cascade: Explorer opens below and right of the welcome
     * window's spot, one step for each of the three windows on screen.
     */
    {
        const struct starstruck_desktop_rect home = manager.home_window;
        const struct starstruck_desktop_rect at = manager.window;
        assert(at.x == home.x + 3 * 28 && at.y == home.y + 3 * 28);
        assert(at.width == home.width && at.height == home.height);

        /* Maximize and restore update the window geometry. */
        press_at(&manager, &layout, at.x + (int32_t)at.width - 60, at.y + 14);
        assert(manager.active_app == STARSTRUCK_DESKTOP_APP_FILE_EXPLORER);
        assert(manager.maximized == 1U);
        assert(manager.window.x == 16 && manager.window.y == 16);
        assert(manager.window.width == 1248U && manager.window.height == 708U);
        press_at(&manager, &layout, 1198, 36);
        assert(manager.maximized == 0U);
        assert(manager.window.x == at.x && manager.window.y == at.y);

        /* Drag the titlebar, then release. */
        press_at(&manager, &layout, at.x + 100, at.y + 14);
        assert(manager.dragging == 1U);
        pointer = (struct starstruck_pointer_state){
            at.x + 150, at.y + 44, 1280U, 800U, STARSTRUCK_MOUSE_BUTTON_LEFT, 0U
        };
        event = (struct starstruck_mouse_event){50, 30,
            STARSTRUCK_MOUSE_BUTTON_LEFT, 0U};
        assert(starstruck_desktop_manager_handle_pointer(
            &manager, &layout, &event, &pointer));
        assert(manager.window.x == at.x + 50 && manager.window.y == at.y + 30);
        pointer.buttons = 0U;
        event = (struct starstruck_mouse_event){0, 0, 0U,
            STARSTRUCK_MOUSE_BUTTON_LEFT};
        assert(starstruck_desktop_manager_handle_pointer(
            &manager, &layout, &event, &pointer));
        assert(manager.dragging == 0U);
    }

    /*
     * Minimize hides the window and gives the focus to the window under
     * it (Settings); its taskbar button brings it back where it was.
     */
    press_at(&manager, &layout, manager.window.x + manager.window.width - 92,
             manager.window.y + 14);
    assert(manager.apps[STARSTRUCK_DESKTOP_APP_FILE_EXPLORER - 1].minimized == 1U);
    assert(manager.active_app == STARSTRUCK_DESKTOP_APP_SETTINGS);
    assert(manager.window_visible == 1U && manager.minimized == 0U);
    /* A minimized app stays marked as open. */
    assert(starstruck_desktop_manager_running_mask(&manager) ==
           ((1U << 0) | (1U << 2) | (1U << 3) | (1U << 4)));
    assert(starstruck_desktop_manager_focused_slot(&manager) == 4U);
    press_at(&manager, &layout, layout.dock[0].x + 4, layout.dock[0].y + 4);
    assert(manager.active_app == STARSTRUCK_DESKTOP_APP_FILE_EXPLORER);
    assert(manager.window_visible == 1U && manager.minimized == 0U);
    assert(manager.window.x == manager.home_window.x + 3 * 28 + 50 &&
           manager.window.y == manager.home_window.y + 3 * 28 + 30);
    /* The focused app's own taskbar button minimizes it, as on Windows. */
    press_at(&manager, &layout, layout.dock[0].x + 4, layout.dock[0].y + 4);
    assert(manager.apps[STARSTRUCK_DESKTOP_APP_FILE_EXPLORER - 1].minimized == 1U);
    assert(manager.active_app == STARSTRUCK_DESKTOP_APP_SETTINGS);
    press_at(&manager, &layout, 620, 760);
    assert(manager.active_app == STARSTRUCK_DESKTOP_APP_BROWSER);
    assert(manager.window_visible == 1U && manager.minimized == 0U);

    /* The orb opens the start menu; a second press closes it again. */
    press_at(&manager, &layout, layout.orb.x + 8, layout.orb.y + 8);
    assert(layout.start_menu_open == 1U);
    press_at(&manager, &layout, layout.orb.x + 8, layout.orb.y + 8);
    assert(layout.start_menu_open == 0U);

    /* A start menu row launches its app and closes the menu. */
    press_at(&manager, &layout, layout.orb.x + 8, layout.orb.y + 8);
    press_at(&manager, &layout, layout.start_items[2].x + 12,
             layout.start_items[2].y + 8);
    assert(layout.start_menu_open == 0U);
    assert(manager.active_app == STARSTRUCK_DESKTOP_APP_TERMINAL);
    assert(manager.window_visible == 1U);

    /* Empty menu space keeps it open; a click outside only closes it. */
    press_at(&manager, &layout, layout.orb.x + 8, layout.orb.y + 8);
    press_at(&manager, &layout, 800, layout.start_menu.y + 108);
    assert(layout.start_menu_open == 1U);
    press_at(&manager, &layout, 660, 760);
    assert(layout.start_menu_open == 0U);
    assert(manager.active_app == STARSTRUCK_DESKTOP_APP_TERMINAL);

    /* Close removes the active app; invalid pointers are rejected. */
    press_at(&manager, &layout, manager.window.x + manager.window.width - 22,
             manager.window.y + 20);
    /* The window used before it (the Browser) gets the focus. */
    assert(manager.window_visible == 1U);
    assert(manager.active_app == STARSTRUCK_DESKTOP_APP_BROWSER);
    /* Only the terminal left the taskbar; the other open apps stay. */
    assert(starstruck_desktop_manager_running_mask(&manager) ==
           ((1U << 0) | (1U << 1) | (1U << 3) | (1U << 4)));
    assert(starstruck_desktop_manager_focused_slot(&manager) == 1U);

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
    assert(manager.window_visible == 1U && layout.has_window == 1U);
    assert(manager.active_app == STARSTRUCK_DESKTOP_APP_SETTINGS);
    assert(starstruck_desktop_manager_running_mask(&manager) ==
           ((1U << 0) | (1U << 4)));
    assert(starstruck_desktop_manager_focused_slot(&manager) == 4U);
    /* Closing the last window on screen leaves the desktop empty; the
     * minimized Explorer stays on the taskbar without the focus. */
    press_at(&manager, &layout, manager.window.x + manager.window.width - 22,
             manager.window.y + 20);
    assert(manager.window_visible == 0U && layout.has_window == 0U);
    assert(manager.active_app == STARSTRUCK_DESKTOP_APP_NONE);
    assert(starstruck_desktop_manager_running_mask(&manager) == (1U << 0));
    assert(starstruck_desktop_manager_focused_slot(&manager) ==
           STARSTRUCK_DESKTOP_DOCK_SLOTS);
    /* Alt+Tab brings the minimized window back. */
    assert(starstruck_desktop_manager_switch(&manager, &layout));
    assert(manager.active_app == STARSTRUCK_DESKTOP_APP_FILE_EXPLORER);
    assert(manager.window_visible == 1U && layout.has_window == 1U);
    assert(!starstruck_desktop_manager_switch(&manager, &layout));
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
    press_at(&manager, &layout, layout.orb.x + 8, layout.orb.y + 8);
    assert(layout.start_menu_open == 1U);
    press_at(&manager, &layout, layout.start_links[0].x + 4,
             layout.start_links[0].y + 4);
    assert(layout.start_menu_open == 0U);
    assert(manager.active_app == STARSTRUCK_DESKTOP_APP_SETTINGS);
    press_at(&manager, &layout, layout.orb.x + 8, layout.orb.y + 8);
    press_at(&manager, &layout, layout.start_links[1].x + 4,
             layout.start_links[1].y + 4);
    assert(layout.start_menu_open == 0U);
    assert(manager.active_app == STARSTRUCK_DESKTOP_APP_TASK_MANAGER);
    assert(manager.window_visible == 1U);
    press_at(&manager, &layout, layout.orb.x + 8, layout.orb.y + 8);
    press_at(&manager, &layout, layout.start_links[2].x + 4,
             layout.start_links[2].y + 4);
    assert(layout.start_menu_open == 0U);
    assert(manager.active_app == STARSTRUCK_DESKTOP_APP_CALCULATOR);
    assert(manager.window_visible == 1U);
    press_at(&manager, &layout, layout.orb.x + 8, layout.orb.y + 8);
    press_at(&manager, &layout, layout.start_links[3].x + 4,
             layout.start_links[3].y + 4);
    assert(manager.active_app == STARSTRUCK_DESKTOP_APP_NOTEPAD);
    press_at(&manager, &layout, layout.orb.x + 8, layout.orb.y + 8);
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
        press_at(&manager, &layout, layout.orb.x + 8, layout.orb.y + 8);
        assert(layout.audio_menu_open == 0U && layout.start_menu_open == 1U);
        /* The speaker closes the start menu and opens the sound menu. */
        press_at(&manager, &layout, vx, vy);
        assert(layout.audio_menu_open == 1U && layout.start_menu_open == 0U);
        /* Anywhere else just closes it, without launching anything. */
        press_at(&manager, &layout, 600, 760);
        assert(layout.audio_menu_open == 0U);
        assert(manager.active_app == STARSTRUCK_DESKTOP_APP_TASK_MANAGER);
    }

    /* Several windows on screen at once. */
    {
        struct starstruck_desktop_layout l2;
        struct starstruck_desktop_manager m2;
        enum starstruck_desktop_app under[4];
        struct starstruck_desktop_rect rects[4], term, pad;
        assert(starstruck_desktop_layout_init(&l2, 1280U, 800U));
        assert(starstruck_desktop_manager_init(&m2, &l2));
        assert(starstruck_desktop_manager_switch(&m2, &l2) == 0);
        assert(starstruck_desktop_manager_background(&m2, under, rects, 4U) == 0U);
        assert(starstruck_desktop_manager_launch_app(&m2, &l2,
               STARSTRUCK_DESKTOP_APP_TERMINAL));
        term = m2.window;
        assert(starstruck_desktop_manager_launch_app(&m2, &l2,
               STARSTRUCK_DESKTOP_APP_NOTEPAD));
        pad = m2.window;
        assert(pad.x == term.x + 28 && pad.y == term.y + 28);
        assert(starstruck_desktop_manager_launch_app(&m2, &l2,
               STARSTRUCK_DESKTOP_APP_CALCULATOR));
        /* Bottom first: Terminal, then Notepad; Calculator is on top. */
        assert(starstruck_desktop_manager_background(&m2, under, rects, 4U) == 2U);
        assert(under[0] == STARSTRUCK_DESKTOP_APP_TERMINAL);
        assert(under[1] == STARSTRUCK_DESKTOP_APP_NOTEPAD);
        assert(rects[0].x == term.x && rects[1].x == pad.x);
        assert(starstruck_desktop_manager_background(&m2, under, rects, 1U) == 1U);
        /* Alt+Tab goes to the window used just before, and back. */
        assert(starstruck_desktop_manager_switch(&m2, &l2));
        assert(m2.active_app == STARSTRUCK_DESKTOP_APP_NOTEPAD);
        assert(m2.window.x == pad.x && l2.window.x == pad.x);
        assert(starstruck_desktop_manager_switch(&m2, &l2));
        assert(m2.active_app == STARSTRUCK_DESKTOP_APP_CALCULATOR);
        /* A press on the Terminal's uncovered left edge raises it. */
        press_at(&m2, &l2, term.x + 10, term.y + 150);
        assert(m2.active_app == STARSTRUCK_DESKTOP_APP_TERMINAL);
        assert(m2.window.x == term.x && m2.dragging == 0U);
        /* A press on a lower window's title bar raises it and starts a drag. */
        assert(starstruck_desktop_manager_launch_app(&m2, &l2,
               STARSTRUCK_DESKTOP_APP_CALCULATOR));
        press_at(&m2, &l2, term.x + 60, term.y + 10);
        assert(m2.active_app == STARSTRUCK_DESKTOP_APP_TERMINAL);
        assert(m2.dragging == 1U);
        m2.dragging = 0U;
        /* Starting an open app only raises it, where it was. */
        assert(starstruck_desktop_manager_launch_app(&m2, &l2,
               STARSTRUCK_DESKTOP_APP_NOTEPAD));
        assert(m2.window.x == pad.x && m2.window.y == pad.y);
        assert(starstruck_desktop_manager_switch(0, &l2) == 0);
        assert(starstruck_desktop_manager_background(0, under, rects, 4U) == 0U);
    }

    /*
     * The start menu's power buttons: a press closes the menu and leaves
     * the request for the kernel, which acts on it and clears it.
     */
    {
        struct starstruck_desktop_layout l3;
        struct starstruck_desktop_manager m3;
        uint32_t k;
        assert(starstruck_desktop_layout_init(&l3, 1280U, 800U));
        assert(starstruck_desktop_manager_init(&m3, &l3));
        assert(m3.power_request == STARSTRUCK_DESKTOP_POWER_NONE);
        /* With the menu closed, the spot is not a power button. */
        press_at(&m3, &l3, l3.orb.x + 8, l3.orb.y + 8);
        assert(l3.start_menu_open == 1U);
        press_at(&m3, &l3, l3.orb.x + 8, l3.orb.y + 8);
        assert(starstruck_desktop_hit_test(&l3, l3.start_power[0].x + 4,
                   l3.start_power[0].y + 4) != STARSTRUCK_DESKTOP_HIT_POWER_LOCK);
        for (k = 0U; k < STARSTRUCK_DESKTOP_START_POWER; ++k) {
            press_at(&m3, &l3, l3.orb.x + 8, l3.orb.y + 8);
            press_at(&m3, &l3, l3.start_power[k].x + 6, l3.start_power[k].y + 6);
            assert(l3.start_menu_open == 0U);
            assert(m3.power_request == STARSTRUCK_DESKTOP_POWER_LOCK + k);
            m3.power_request = STARSTRUCK_DESKTOP_POWER_NONE;
        }
        assert(m3.active_app == STARSTRUCK_DESKTOP_APP_NONE);
    }

    /* Title-bar double-click, Alt+F4 and the Windows key. */
    {
        struct starstruck_desktop_layout l3;
        struct starstruck_desktop_manager m3;
        struct starstruck_desktop_rect home;
        struct starstruck_pointer_state up = {0, 0, 1280U, 800U, 0U, 0U};
        struct starstruck_mouse_event release = {0, 0,
            0U, STARSTRUCK_MOUSE_BUTTON_LEFT};
        int32_t tx, ty;

        assert(starstruck_desktop_layout_init(&l3, 1280U, 800U));
        assert(starstruck_desktop_manager_init(&m3, &l3));
        assert(starstruck_desktop_manager_launch_app(&m3, &l3,
               STARSTRUCK_DESKTOP_APP_NOTEPAD));
        home = m3.window;
        tx = home.x + 80;
        ty = home.y + 10;
        /* Two presses half a second apart and 3 pixels off: maximize. */
        m3.now_ticks = 1000U;
        press_at(&m3, &l3, tx, ty);
        assert(m3.dragging == 1U && m3.maximized == 0U);
        assert(starstruck_desktop_manager_handle_pointer(&m3, &l3, &release, &up));
        m3.now_ticks = 1050U;
        press_at(&m3, &l3, tx + 3, ty - 3);
        assert(m3.maximized == 1U && m3.dragging == 0U);
        assert(m3.window.x == 16 && m3.window.width == 1280U - 32U);
        /* A double-click on the maximized title bar puts it back. */
        m3.now_ticks = 2000U;
        press_at(&m3, &l3, 300, 26);
        assert(starstruck_desktop_manager_handle_pointer(&m3, &l3, &release, &up));
        m3.now_ticks = 2010U;
        press_at(&m3, &l3, 300, 26);
        assert(m3.maximized == 0U);
        assert(m3.window.x == home.x && m3.window.width == home.width);
        /* Too slow, or too far apart: two drags, no maximize. */
        m3.now_ticks = 3000U;
        press_at(&m3, &l3, tx, ty);
        assert(starstruck_desktop_manager_handle_pointer(&m3, &l3, &release, &up));
        m3.now_ticks = 3051U;
        press_at(&m3, &l3, tx, ty);
        assert(m3.maximized == 0U && m3.dragging == 1U);
        assert(starstruck_desktop_manager_handle_pointer(&m3, &l3, &release, &up));
        m3.now_ticks = 3060U;
        press_at(&m3, &l3, tx + 5, ty);
        assert(m3.maximized == 0U && m3.dragging == 1U);
        assert(starstruck_desktop_manager_handle_pointer(&m3, &l3, &release, &up));
        /* The same toggle without the mouse. */
        assert(starstruck_desktop_manager_toggle_maximize(&m3, &l3));
        assert(m3.maximized == 1U);
        assert(starstruck_desktop_manager_toggle_maximize(&m3, &l3));
        assert(m3.maximized == 0U && m3.window.x == home.x);

        /* Alt+F4 closes the focused window; the next one gets the focus. */
        assert(starstruck_desktop_manager_launch_app(&m3, &l3,
               STARSTRUCK_DESKTOP_APP_CALCULATOR));
        assert(starstruck_desktop_manager_close_focused(&m3, &l3));
        assert(m3.active_app == STARSTRUCK_DESKTOP_APP_NOTEPAD);
        assert((starstruck_desktop_manager_open_apps(&m3) &
                (1U << (STARSTRUCK_DESKTOP_APP_CALCULATOR - 1U))) == 0U);
        assert(starstruck_desktop_manager_close_focused(&m3, &l3));
        assert(m3.window_visible == 0U);
        /* With nothing on screen there is nothing to close. */
        assert(starstruck_desktop_manager_close_focused(&m3, &l3) == 0);
        assert(starstruck_desktop_manager_toggle_maximize(&m3, &l3) == 0);

        /* The Windows key opens the start menu, closes it, and closes
         * the sound menu on the way. */
        assert(starstruck_desktop_layout_set_audio_menu_open(&l3, 1U));
        assert(starstruck_desktop_manager_toggle_start(&m3, &l3));
        assert(l3.start_menu_open == 1U && l3.audio_menu_open == 0U);
        assert(starstruck_desktop_manager_toggle_start(&m3, &l3));
        assert(l3.start_menu_open == 0U);
        assert(starstruck_desktop_manager_toggle_start(0, &l3) == 0);
        assert(starstruck_desktop_manager_close_focused(0, &l3) == 0);
    }

    /* Resizing by an edge or corner, and Aero Snap. */
    {
        struct starstruck_desktop_layout l4;
        struct starstruck_desktop_manager m4;
        struct starstruck_desktop_rect w, snap;
        struct starstruck_pointer_state at = {0, 0, 1280U, 800U,
            STARSTRUCK_MOUSE_BUTTON_LEFT, 0U};
        struct starstruck_mouse_event move = {10, 10,
            STARSTRUCK_MOUSE_BUTTON_LEFT, 0U};
        struct starstruck_mouse_event release = {0, 0,
            0U, STARSTRUCK_MOUSE_BUTTON_LEFT};
        int32_t right, bottom;

        assert(starstruck_desktop_layout_init(&l4, 1280U, 800U));
        assert(starstruck_desktop_manager_init(&m4, &l4));
        assert(starstruck_desktop_manager_launch_app(&m4, &l4,
               STARSTRUCK_DESKTOP_APP_NOTEPAD));
        w = m4.window;
        right = w.x + (int32_t)w.width;
        bottom = w.y + (int32_t)w.height;
        /* The grab band: just outside and just inside each edge. */
        assert(starstruck_desktop_manager_resize_edges_at(&m4, right + 4,
               w.y + 100) == STARSTRUCK_DESKTOP_RESIZE_RIGHT);
        assert(starstruck_desktop_manager_resize_edges_at(&m4, right - 2,
               w.y + 100) == STARSTRUCK_DESKTOP_RESIZE_RIGHT);
        assert(starstruck_desktop_manager_resize_edges_at(&m4, right + 5,
               w.y + 100) == 0U);
        assert(starstruck_desktop_manager_resize_edges_at(&m4, right - 10,
               w.y + 100) == 0U);
        assert(starstruck_desktop_manager_resize_edges_at(&m4, w.x - 3,
               bottom + 2) == (STARSTRUCK_DESKTOP_RESIZE_LEFT |
                               STARSTRUCK_DESKTOP_RESIZE_BOTTOM));
        assert(starstruck_desktop_manager_resize_edges_at(&m4, w.x + 100,
               w.y - 2) == STARSTRUCK_DESKTOP_RESIZE_TOP);
        /* Inside the top of the window is the title bar, not an edge. */
        assert(starstruck_desktop_manager_resize_edges_at(&m4, w.x + 100,
               w.y + 1) == 0U);

        /* Drag the bottom-right corner 60 right and 40 down. */
        press_at(&m4, &l4, right + 2, bottom + 2);
        assert(m4.resizing == 1U && m4.dragging == 0U);
        at.x = right + 62;
        at.y = bottom + 42;
        assert(starstruck_desktop_manager_handle_pointer(&m4, &l4, &move, &at));
        assert(m4.window.x == w.x && m4.window.y == w.y);
        assert(m4.window.width == w.width + 60U);
        assert(m4.window.height == w.height + 40U);
        assert(l4.window.width == m4.window.width);
        assert(starstruck_desktop_manager_handle_pointer(&m4, &l4, &release, &at));
        assert(m4.resizing == 0U);
        /* The left edge, far to the right: it stops at the minimum width
         * and the right edge stays where it was. */
        w = m4.window;
        right = w.x + (int32_t)w.width;
        press_at(&m4, &l4, w.x - 2, w.y + 120);
        at.x = right - 10;
        at.y = w.y + 120;
        assert(starstruck_desktop_manager_handle_pointer(&m4, &l4, &move, &at));
        assert(m4.window.width == STARSTRUCK_DESKTOP_MIN_WINDOW_WIDTH);
        assert(m4.window.x + (int32_t)m4.window.width == right);
        assert(starstruck_desktop_manager_handle_pointer(&m4, &l4, &release, &at));
        /* A maximized window has no edges to grab. */
        assert(starstruck_desktop_manager_toggle_maximize(&m4, &l4));
        assert(starstruck_desktop_manager_resize_edges_at(&m4,
               m4.window.x - 2, m4.window.y + 100) == 0U);
        assert(starstruck_desktop_manager_toggle_maximize(&m4, &l4));

        /* Snap: drag the title bar to the left edge and let go. */
        w = m4.window;
        press_at(&m4, &l4, w.x + 60, w.y + 10);
        assert(m4.dragging == 1U);
        at.x = 0;
        at.y = 300;
        assert(starstruck_desktop_manager_handle_pointer(&m4, &l4, &move, &at));
        assert(m4.snap == STARSTRUCK_DESKTOP_SNAP_LEFT);
        assert(starstruck_desktop_manager_handle_pointer(&m4, &l4, &release, &at));
        assert(starstruck_desktop_manager_snap_rect(&l4,
               STARSTRUCK_DESKTOP_SNAP_LEFT, &snap));
        assert(m4.window.x == snap.x && m4.window.width == snap.width &&
               m4.window.height == snap.height && m4.snap == 0U);
        assert(snap.x == 16 && snap.width == (1280U - 32U - 16U) / 2U);
        /* The right half: same size, the same gap at the screen's edge. */
        press_at(&m4, &l4, m4.window.x + 60, m4.window.y + 10);
        at.x = 1279;
        assert(starstruck_desktop_manager_handle_pointer(&m4, &l4, &move, &at));
        assert(m4.snap == STARSTRUCK_DESKTOP_SNAP_RIGHT);
        /* Back away from the edge before letting go: no snap. */
        at.x = 900;
        assert(starstruck_desktop_manager_handle_pointer(&m4, &l4, &move, &at));
        assert(m4.snap == STARSTRUCK_DESKTOP_SNAP_NONE);
        at.x = 1279;
        assert(starstruck_desktop_manager_handle_pointer(&m4, &l4, &move, &at));
        assert(starstruck_desktop_manager_handle_pointer(&m4, &l4, &release, &at));
        assert(starstruck_desktop_manager_snap_rect(&l4,
               STARSTRUCK_DESKTOP_SNAP_RIGHT, &snap));
        assert(m4.window.x == snap.x && snap.x + (int32_t)snap.width == 1280 - 16);
        /* The top edge maximizes. */
        press_at(&m4, &l4, m4.window.x + 60, m4.window.y + 10);
        at.x = 640;
        at.y = 0;
        assert(starstruck_desktop_manager_handle_pointer(&m4, &l4, &move, &at));
        assert(m4.snap == STARSTRUCK_DESKTOP_SNAP_MAXIMIZE);
        assert(starstruck_desktop_manager_handle_pointer(&m4, &l4, &release, &at));
        assert(m4.maximized == 1U && m4.window.x == 16 && m4.window.y == 16);
        assert(!starstruck_desktop_manager_snap_rect(&l4,
               STARSTRUCK_DESKTOP_SNAP_NONE, &snap));
        assert(starstruck_desktop_manager_resize_edges_at(0, 0, 0) == 0U);
    }

    /* The desktop's right-click menu and the Welcome window's buttons. */
    {
        struct starstruck_desktop_layout l5;
        struct starstruck_desktop_manager m5;
        struct starstruck_desktop_rect link;
        struct starstruck_pointer_state at = {0, 0, 1280U, 800U,
            STARSTRUCK_MOUSE_BUTTON_RIGHT, 0U};
        struct starstruck_mouse_event right = {0, 0,
            STARSTRUCK_MOUSE_BUTTON_RIGHT, STARSTRUCK_MOUSE_BUTTON_RIGHT};
        uint32_t k;

        assert(starstruck_desktop_layout_init(&l5, 1280U, 800U));
        assert(starstruck_desktop_manager_init(&m5, &l5));
        assert(m5.context_request == STARSTRUCK_DESKTOP_CONTEXT_NONE);
        /* The Welcome window's buttons start Files, Browser, Terminal,
         * App Store; between buttons nothing happens. */
        for (k = 0U; k < STARSTRUCK_DESKTOP_WELCOME_LINKS; ++k) {
            struct starstruck_desktop_layout lw;
            struct starstruck_desktop_manager mw;
            assert(starstruck_desktop_layout_init(&lw, 1280U, 800U));
            assert(starstruck_desktop_manager_init(&mw, &lw));
            assert(starstruck_desktop_welcome_link(&mw.window, k, &link));
            press_at(&mw, &lw, link.x + 4, link.y + 4);
            assert(mw.active_app == (enum starstruck_desktop_app)(k + 1U));
        }
        assert(starstruck_desktop_welcome_link(&m5.window, 0U, &link));
        {
            struct starstruck_pointer_state gap = {link.x + (int32_t)link.width + 2,
                link.y + 4, 1280U, 800U, STARSTRUCK_MOUSE_BUTTON_LEFT, 0U};
            struct starstruck_mouse_event press = click();
            assert(starstruck_desktop_manager_handle_pointer(&m5, &l5,
                   &press, &gap) == 0);
            assert(m5.active_app == STARSTRUCK_DESKTOP_APP_NONE);
        }
        assert(!starstruck_desktop_welcome_link(&m5.window, 4U, &link));
        {
            struct starstruck_desktop_rect tiny = {0, 0, 300U, 180U};
            assert(!starstruck_desktop_welcome_link(&tiny, 0U, &link));
        }

        /* Right-click on the empty desktop opens the menu at the pointer. */
        at.x = 40;
        at.y = 60;
        assert(starstruck_desktop_manager_handle_pointer(&m5, &l5, &right, &at));
        assert(l5.context_menu_open == 1U);
        assert(l5.context_menu.x == 40 && l5.context_menu.y == 60);
        /* A press on the menu's edge, outside its rows, keeps it open. */
        {
            struct starstruck_pointer_state edge = {l5.context_menu.x + 1,
                l5.context_menu.y + 1, 1280U, 800U,
                STARSTRUCK_MOUSE_BUTTON_LEFT, 0U};
            struct starstruck_mouse_event press = click();
            assert(starstruck_desktop_manager_handle_pointer(&m5, &l5,
                   &press, &edge) == 0);
            assert(l5.context_menu_open == 1U);
        }
        starstruck_desktop_layout_close_context_menu(&l5);
        /* Each row asks for its action; the kernel then clears it. */
        for (k = 0U; k < STARSTRUCK_DESKTOP_CONTEXT_ITEMS; ++k) {
            assert(starstruck_desktop_manager_handle_pointer(&m5, &l5, &right, &at));
            press_at(&m5, &l5, l5.context_items[k].x + 10,
                l5.context_items[k].y + 10);
            assert(m5.context_request == STARSTRUCK_DESKTOP_CONTEXT_TERMINAL + k);
            m5.context_request = STARSTRUCK_DESKTOP_CONTEXT_NONE;
        }
        /* A press outside closes it without acting. */
        assert(starstruck_desktop_manager_handle_pointer(&m5, &l5, &right, &at));
        press_at(&m5, &l5, 1000, 100);
        assert(l5.context_menu_open == 0U &&
               m5.context_request == STARSTRUCK_DESKTOP_CONTEXT_NONE);
        /* Near the bottom-right it moves to stay on screen, above the shelf. */
        at.x = 1275;
        at.y = 795;
        assert(starstruck_desktop_manager_handle_pointer(&m5, &l5, &right, &at));
        assert(l5.context_menu.x + (int32_t)l5.context_menu.width <= 1280);
        assert(l5.context_menu.y + (int32_t)l5.context_menu.height <=
               800 - (int32_t)STARSTRUCK_DESKTOP_SHELF_HEIGHT -
               (int32_t)STARSTRUCK_DESKTOP_SHELF_MARGIN);
        /* Right-click on a window closes the menu and opens none. */
        at.x = m5.window.x + 100;
        at.y = m5.window.y + 100;
        assert(starstruck_desktop_manager_handle_pointer(&m5, &l5, &right, &at));
        assert(l5.context_menu_open == 0U);
        assert(starstruck_desktop_manager_handle_pointer(&m5, &l5, &right, &at) == 0);
        /* It closes the start menu too, and opens on the desktop again. */
        assert(starstruck_desktop_manager_toggle_start(&m5, &l5));
        at.x = 1000;
        at.y = 100;
        assert(starstruck_desktop_manager_handle_pointer(&m5, &l5, &right, &at));
        assert(l5.start_menu_open == 0U && l5.context_menu_open == 1U);
    }

    puts("x86-64 Aero desktop window manager tests passed");
    return 0;
}
