#include <assert.h>
#include <stdint.h>
#include <stdio.h>

#include "desktop_layout.h"

int main(void)
{
    struct starstruck_desktop_layout layout;

    assert(starstruck_desktop_layout_init(&layout, 1280U, 800U));
    assert(layout.has_shelf == 1U && layout.has_window == 1U);
    /* Orb (44) + gap (16) + five icons, centred: orb at 478, icons from 538. */
    assert(layout.has_orb == 1U && layout.has_start_menu == 1U);
    assert(layout.orb.x == 478 && layout.orb.y == 707);
    assert(layout.orb.width == 44U && layout.orb.height == 44U);
    assert(layout.shelf.width == 388U && layout.shelf.x == 446);
    assert(layout.dock[0].x == 538 && layout.dock[4].x == 762);
    assert(starstruck_desktop_hit_test(&layout, 670, 730) ==
           STARSTRUCK_DESKTOP_HIT_DOCK_2);
    assert(starstruck_desktop_hit_test(&layout, 500, 729) ==
           STARSTRUCK_DESKTOP_HIT_START_ORB);
    /* The shelf stays inside the screen and around the whole group. */
    assert(layout.shelf.x < layout.orb.x &&
           layout.shelf.x + (int32_t)layout.shelf.width >
               layout.dock[4].x + (int32_t)layout.dock[4].width);
    assert(starstruck_desktop_hit_test(&layout, 878, 275) ==
           STARSTRUCK_DESKTOP_HIT_WINDOW_CLOSE);
    assert(starstruck_desktop_hit_test(&layout, 856, 275) ==
           STARSTRUCK_DESKTOP_HIT_WINDOW_MINIMIZE);
    assert(starstruck_desktop_hit_test(&layout, 834, 275) ==
           STARSTRUCK_DESKTOP_HIT_WINDOW_MAXIMIZE);
    assert(starstruck_desktop_hit_test(&layout, 480, 270) ==
           STARSTRUCK_DESKTOP_HIT_WINDOW_TITLEBAR);
    assert(starstruck_desktop_hit_test(&layout, 480, 355) ==
           STARSTRUCK_DESKTOP_HIT_WINDOW_BODY);
    assert(starstruck_desktop_hit_test(&layout, 10, 10) ==
           STARSTRUCK_DESKTOP_HIT_NONE);

    /* Start menu: above the shelf, starting just left of the orb. */
    assert(layout.start_menu_open == 0U);
    assert(layout.start_menu.x == 470 && layout.start_menu.y == 352);
    assert(layout.start_menu.width == 400U && layout.start_menu.height == 340U);
    assert(layout.start_items[0].x == 490 && layout.start_items[0].y == 434);
    assert(layout.start_items[3].y == 572);
    /* Closed, the menu's spot belongs to the window underneath. */
    assert(starstruck_desktop_hit_test(&layout, 500, 450) ==
           STARSTRUCK_DESKTOP_HIT_WINDOW_BODY);
    assert(starstruck_desktop_layout_set_start_menu_open(&layout, 1U));
    assert(starstruck_desktop_hit_test(&layout, 500, 450) ==
           STARSTRUCK_DESKTOP_HIT_START_ITEM_0);
    assert(starstruck_desktop_hit_test(&layout, 500, 480) ==
           STARSTRUCK_DESKTOP_HIT_START_ITEM_1);
    assert(starstruck_desktop_hit_test(&layout, 500, 530) ==
           STARSTRUCK_DESKTOP_HIT_START_ITEM_2);
    assert(starstruck_desktop_hit_test(&layout, 500, 590) ==
           STARSTRUCK_DESKTOP_HIT_START_ITEM_3);
    /* The gap between two rows, and the right column, are menu body. */
    assert(starstruck_desktop_hit_test(&layout, 500, 477) ==
           STARSTRUCK_DESKTOP_HIT_START_MENU);
    assert(starstruck_desktop_hit_test(&layout, 800, 450) ==
           STARSTRUCK_DESKTOP_HIT_START_MENU);
    /* The orb and the dock still answer while the menu is open. */
    assert(starstruck_desktop_hit_test(&layout, 500, 729) ==
           STARSTRUCK_DESKTOP_HIT_START_ORB);
    assert(starstruck_desktop_hit_test(&layout, 670, 730) ==
           STARSTRUCK_DESKTOP_HIT_DOCK_2);
    assert(starstruck_desktop_layout_set_start_menu_open(&layout, 0U));
    assert(starstruck_desktop_hit_test(&layout, 500, 450) ==
           STARSTRUCK_DESKTOP_HIT_WINDOW_BODY);
    assert(!starstruck_desktop_layout_set_start_menu_open(0, 1U));

    /* Window is visually above the shelf at compact preview dimensions. */
    assert(starstruck_desktop_layout_init(&layout, 640U, 400U));
    assert(starstruck_desktop_hit_test(&layout, 208, 330) ==
           STARSTRUCK_DESKTOP_HIT_WINDOW_BODY);
    /* A short screen gets a shorter menu that still clears the shelf. */
    assert(layout.has_start_menu == 1U);
    assert(layout.start_menu.height == 284U && layout.start_menu.y == 8);
    assert(layout.start_menu.x == 150);
    assert(layout.start_items[3].y + (int32_t)layout.start_items[3].height <=
           layout.start_menu.y + (int32_t)layout.start_menu.height);

    /* Too narrow for the orb: the old five-icon shelf, no start menu. */
    assert(starstruck_desktop_layout_init(&layout, 400U, 300U));
    assert(layout.has_orb == 0U && layout.has_start_menu == 0U);
    assert(!starstruck_desktop_layout_set_start_menu_open(&layout, 1U));
    assert(starstruck_desktop_layout_set_start_menu_open(&layout, 0U));

    assert(starstruck_desktop_layout_init(&layout, 320U, 200U));
    assert(layout.has_shelf == 1U && layout.has_window == 0U);
    assert(layout.has_orb == 0U && layout.has_start_menu == 0U);
    assert(starstruck_desktop_hit_test(&layout, 48, 110) ==
           STARSTRUCK_DESKTOP_HIT_DOCK_0);
    assert(!starstruck_desktop_layout_init(&layout, 79U, 200U));
    assert(!starstruck_desktop_layout_init(&layout, 200U, 79U));
    assert(!starstruck_desktop_layout_init(&layout, 0x80000000U, 400U));
    assert(!starstruck_desktop_layout_init(0, 640U, 400U));
    assert(starstruck_desktop_hit_test(0, 0, 0) ==
           STARSTRUCK_DESKTOP_HIT_NONE);

    puts("x86-64 desktop layout and hit-test tests passed");
    return 0;
}
