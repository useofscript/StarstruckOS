#include <assert.h>
#include <stdint.h>
#include <stdio.h>

#include "desktop_layout.h"
#include "desktop_apps.h"
#include "live_welcome.h"

int main(void)
{
    struct starstruck_desktop_layout layout;

    assert(starstruck_desktop_layout_init(&layout, 1280U, 800U));
    assert(layout.has_shelf == 1U && layout.has_window == 1U);
    /* Orb (36) + gap (10) + five icons, centred: orb at 517, icons from 563. */
    assert(layout.has_orb == 1U && layout.has_start_menu == 1U);
    /* A slim shelf: 48 tall, 12 above the bottom, icons 4 below its top. */
    assert(layout.shelf.y == 740 && layout.shelf.height == 48U);
    assert(layout.dock[0].y == 744 && layout.dock[0].width == 32U);
    assert(layout.orb.x == 517 && layout.orb.y == 741);
    assert(layout.orb.width == 36U && layout.orb.height == 36U);
    /* The group's 294 pixels of glass, the 40-pixel tray and the 74-pixel
     * clock on the right; the group stays centred. */
    assert(layout.shelf.width == 408U && layout.shelf.x == 493);
    assert(layout.has_clock == 1U);
    assert(layout.clock.x == 821 && layout.clock.y == 746);
    assert(layout.clock.width == STARSTRUCK_DESKTOP_CLOCK_WIDTH &&
           layout.clock.height == 30U);
    /* The clock is not a button. */
    assert(starstruck_desktop_hit_test(&layout, 850, 760) ==
           STARSTRUCK_DESKTOP_HIT_NONE);
    assert(layout.has_volume == 1U);
    assert(layout.volume_button.x == 787 && layout.volume_button.y == 746);
    assert(layout.volume_button.width == 28U && layout.volume_button.height == 28U);
    assert(starstruck_desktop_hit_test(&layout, 800, 760) ==
           STARSTRUCK_DESKTOP_HIT_VOLUME);
    assert(starstruck_desktop_hover_target(&layout, 800, 760) ==
           STARSTRUCK_DESKTOP_HIT_VOLUME);
    /* The audio menu: above the shelf, its right edge on the shelf's. */
    assert(layout.has_audio_menu == 1U && layout.audio_menu_open == 0U);
    assert(layout.audio_menu.x == 601 && layout.audio_menu.y == 468);
    assert(layout.audio_menu.width == 300U && layout.audio_menu.height == 264U);
    assert(starstruck_desktop_hit_test(&layout, 700, 600) ==
           STARSTRUCK_DESKTOP_HIT_NONE);
    assert(starstruck_desktop_layout_set_audio_menu_open(&layout, 1U));
    assert(starstruck_desktop_hit_test(&layout, 700, 600) ==
           STARSTRUCK_DESKTOP_HIT_AUDIO_MENU);
    assert(starstruck_desktop_hover_target(&layout, 700, 600) ==
           STARSTRUCK_DESKTOP_HIT_NONE);
    /* With the menu open the taskbar can't be redrawn on its own. */
    assert(!starstruck_desktop_taskbar_redraw_alone(&layout));
    assert(starstruck_desktop_layout_set_audio_menu_open(&layout, 0U));
    assert(!starstruck_desktop_layout_set_audio_menu_open(0, 1U));
    assert(layout.dock[0].x == 563 && layout.dock[4].x == 731);
    assert(starstruck_desktop_hit_test(&layout, 660, 760) ==
           STARSTRUCK_DESKTOP_HIT_DOCK_2);
    assert(starstruck_desktop_hit_test(&layout, 530, 760) ==
           STARSTRUCK_DESKTOP_HIT_START_ORB);
    /* The shelf stays inside the screen and around the whole group. */
    assert(layout.shelf.x < layout.orb.x &&
           layout.shelf.x + (int32_t)layout.shelf.width >
               layout.dock[4].x + (int32_t)layout.dock[4].width);
    /* Windows-style caption buttons: minimize, maximize, wider close. */
    assert(layout.titlebar.height == 28U);
    assert(layout.controls[1].x == 800 && layout.controls[0].x == 828 &&
           layout.controls[2].x == 856 && layout.controls[2].width == 40U);
    assert(layout.controls[2].y == 260 && layout.controls[2].height == 18U);
    assert(starstruck_desktop_hit_test(&layout, 878, 275) ==
           STARSTRUCK_DESKTOP_HIT_WINDOW_CLOSE);
    assert(starstruck_desktop_hit_test(&layout, 810, 270) ==
           STARSTRUCK_DESKTOP_HIT_WINDOW_MINIMIZE);
    assert(starstruck_desktop_hit_test(&layout, 840, 270) ==
           STARSTRUCK_DESKTOP_HIT_WINDOW_MAXIMIZE);
    assert(starstruck_desktop_hit_test(&layout, 480, 270) ==
           STARSTRUCK_DESKTOP_HIT_WINDOW_TITLEBAR);
    assert(starstruck_desktop_hit_test(&layout, 480, 355) ==
           STARSTRUCK_DESKTOP_HIT_WINDOW_BODY);
    assert(starstruck_desktop_hit_test(&layout, 10, 10) ==
           STARSTRUCK_DESKTOP_HIT_NONE);

    /* Start menu: above the shelf, starting just left of the orb. */
    assert(layout.start_menu_open == 0U);
    assert(layout.start_menu.x == 509 && layout.start_menu.y == 460);
    assert(layout.start_menu.width == 360U && layout.start_menu.height == 272U);
    assert(layout.start_items[0].x == 527 && layout.start_items[0].y == 526);
    assert(layout.start_items[3].y == 640);
    /* Closed, the menu's spot belongs to the window underneath. */
    assert(starstruck_desktop_hit_test(&layout, 540, 520) ==
           STARSTRUCK_DESKTOP_HIT_WINDOW_BODY);
    assert(starstruck_desktop_hit_test(&layout, 540, 570) ==
           STARSTRUCK_DESKTOP_HIT_NONE);
    assert(starstruck_desktop_layout_set_start_menu_open(&layout, 1U));
    assert(starstruck_desktop_hit_test(&layout, 540, 538) ==
           STARSTRUCK_DESKTOP_HIT_START_ITEM_0);
    assert(starstruck_desktop_hit_test(&layout, 540, 578) ==
           STARSTRUCK_DESKTOP_HIT_START_ITEM_1);
    assert(starstruck_desktop_hit_test(&layout, 540, 618) ==
           STARSTRUCK_DESKTOP_HIT_START_ITEM_2);
    assert(starstruck_desktop_hit_test(&layout, 540, 658) ==
           STARSTRUCK_DESKTOP_HIT_START_ITEM_3);
    /* The search pill, the gap between two rows and the right column are
     * menu body. */
    assert(starstruck_desktop_hit_test(&layout, 540, 488) ==
           STARSTRUCK_DESKTOP_HIT_START_MENU);
    assert(starstruck_desktop_hit_test(&layout, 540, 562) ==
           STARSTRUCK_DESKTOP_HIT_START_MENU);
    assert(starstruck_desktop_hit_test(&layout, 800, 568) ==
           STARSTRUCK_DESKTOP_HIT_START_MENU);
    /* Right-column links: Settings, Task Manager, Calculator, Notepad. */
    assert(layout.start_links[0].x == 747 && layout.start_links[0].y == 590);
    assert(layout.start_links[1].y == 610);
    assert(layout.start_links[2].y == 630);
    assert(layout.start_links[3].y == 650 && layout.start_links[3].height == 18U);
    assert(starstruck_desktop_hit_test(&layout, 760, 598) ==
           STARSTRUCK_DESKTOP_HIT_START_LINK_0);
    assert(starstruck_desktop_hit_test(&layout, 760, 618) ==
           STARSTRUCK_DESKTOP_HIT_START_LINK_1);
    assert(starstruck_desktop_hit_test(&layout, 760, 638) ==
           STARSTRUCK_DESKTOP_HIT_START_LINK_2);
    assert(starstruck_desktop_hit_test(&layout, 760, 658) ==
           STARSTRUCK_DESKTOP_HIT_START_LINK_3);
    /* The gap between two links is menu body. */
    assert(starstruck_desktop_hit_test(&layout, 760, 609) ==
           STARSTRUCK_DESKTOP_HIT_START_MENU);
    /* Power strip at the bottom right: Lock, Restart, Shut down. */
    {
        const struct starstruck_desktop_rect *lock = &layout.start_power[0];
        const struct starstruck_desktop_rect *restart = &layout.start_power[1];
        const struct starstruck_desktop_rect *off = &layout.start_power[2];
        assert(off->x + (int32_t)off->width ==
               layout.start_menu.x + (int32_t)layout.start_menu.width - 12);
        assert(restart->x + (int32_t)restart->width + 6 == off->x);
        assert(lock->x + (int32_t)lock->width + 6 == restart->x);
        assert(off->y == restart->y && lock->y == off->y &&
               off->height == STARSTRUCK_DESKTOP_START_POWER_HEIGHT);
        /* Below the links and the pinned rows, inside the menu. */
        assert(off->y > layout.start_links[3].y + 18);
        assert(off->y > layout.start_items[3].y + 34);
        assert(off->y + (int32_t)off->height <=
               layout.start_menu.y + (int32_t)layout.start_menu.height);
        assert(starstruck_desktop_hit_test(&layout, lock->x + 4, lock->y + 4) ==
               STARSTRUCK_DESKTOP_HIT_POWER_LOCK);
        assert(starstruck_desktop_hit_test(&layout, restart->x + 4,
                   restart->y + 4) == STARSTRUCK_DESKTOP_HIT_POWER_RESTART);
        assert(starstruck_desktop_hit_test(&layout, off->x + 4, off->y + 4) ==
               STARSTRUCK_DESKTOP_HIT_POWER_SHUT_DOWN);
        /* The gap between two buttons is menu body. */
        assert(starstruck_desktop_hit_test(&layout, off->x - 3, off->y + 4) ==
               STARSTRUCK_DESKTOP_HIT_START_MENU);
    }
    /* The orb and the dock still answer while the menu is open. */
    assert(starstruck_desktop_hit_test(&layout, 530, 760) ==
           STARSTRUCK_DESKTOP_HIT_START_ORB);
    assert(starstruck_desktop_hit_test(&layout, 660, 760) ==
           STARSTRUCK_DESKTOP_HIT_DOCK_2);
    assert(starstruck_desktop_layout_set_start_menu_open(&layout, 0U));
    assert(starstruck_desktop_hit_test(&layout, 540, 520) ==
           STARSTRUCK_DESKTOP_HIT_WINDOW_BODY);
    assert(!starstruck_desktop_layout_set_start_menu_open(0, 1U));

    /* Window is visually above the shelf at compact preview dimensions. */
    assert(starstruck_desktop_layout_init(&layout, 640U, 400U));
    assert(starstruck_desktop_hit_test(&layout, 208, 330) ==
           STARSTRUCK_DESKTOP_HIT_WINDOW_BODY);
    /* The smallest screen with a menu still fits it whole above the shelf. */
    assert(layout.has_start_menu == 1U && layout.shelf.y == 340);
    assert(layout.start_menu.height == 272U && layout.start_menu.y == 60);
    assert(layout.start_power[2].width != 0U);
    assert(layout.start_menu.x == 189);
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
    assert(starstruck_desktop_hit_test(&layout, 70, 150) ==
           STARSTRUCK_DESKTOP_HIT_DOCK_0);
    assert(!starstruck_desktop_layout_init(&layout, 79U, 200U));
    assert(!starstruck_desktop_layout_init(&layout, 200U, 79U));
    assert(!starstruck_desktop_layout_init(&layout, 0x80000000U, 400U));
    assert(!starstruck_desktop_layout_init(0, 640U, 400U));
    assert(starstruck_desktop_hit_test(0, 0, 0) ==
           STARSTRUCK_DESKTOP_HIT_NONE);

    /* Hover slot, taskbar damage area and when the taskbar redraws alone. */
    {
        struct starstruck_desktop_rect damage;
        assert(starstruck_desktop_layout_init(&layout, 1280U, 800U));
        assert(starstruck_desktop_hover_slot(&layout,
                   layout.dock[3].x + 5, layout.dock[3].y + 5) == 3U);
        assert(starstruck_desktop_hover_slot(&layout, 5, 5) ==
               STARSTRUCK_DESKTOP_DOCK_SLOTS);
        assert(starstruck_desktop_hover_slot(&layout,
                   layout.orb.x + 5, layout.orb.y + 5) ==
               STARSTRUCK_DESKTOP_DOCK_SLOTS);
        assert(starstruck_desktop_hover_slot(0, 0, 0) ==
               STARSTRUCK_DESKTOP_DOCK_SLOTS);
        assert(starstruck_desktop_taskbar_damage(&layout, &damage));
        /* The shelf, a button's name label (and the orb's halo) above it,
         * and the shadow below. */
        assert(damage.x == layout.shelf.x &&
               damage.y == layout.shelf.y - (int32_t)STARSTRUCK_DESKTOP_TOOLTIP_REACH);
        assert(damage.width == layout.shelf.width);
        assert(damage.height == layout.shelf.height +
               STARSTRUCK_DESKTOP_TOOLTIP_REACH + STARSTRUCK_DESKTOP_SHELF_MARGIN);
        assert(damage.y + (int32_t)damage.height == 800);
        assert(!starstruck_desktop_taskbar_damage(&layout, 0));
        assert(!starstruck_desktop_taskbar_damage(0, &damage));
        assert(starstruck_desktop_taskbar_redraw_alone(&layout));
        /* A window well clear of the taskbar is fine... */
        assert(starstruck_desktop_layout_set_window(&layout, 100, 100, 400U, 300U));
        assert(starstruck_desktop_taskbar_redraw_alone(&layout));
        /* ...but not one whose shadow could reach it, or one over it. */
        assert(starstruck_desktop_layout_set_window(&layout, 100, 420, 400U,
                   (uint32_t)(layout.shelf.y - 420 - 8)));
        assert(!starstruck_desktop_taskbar_redraw_alone(&layout));
        assert(starstruck_desktop_layout_set_window(&layout,
                   layout.dock[2].x - 50, layout.dock[2].y - 100, 200U, 140U));
        assert(!starstruck_desktop_taskbar_redraw_alone(&layout));
        /* A window covering an icon hides its hover. */
        assert(starstruck_desktop_hover_slot(&layout,
                   layout.dock[2].x + 5, layout.dock[2].y + 5) ==
               STARSTRUCK_DESKTOP_DOCK_SLOTS);
        starstruck_desktop_layout_hide_window(&layout);
        assert(starstruck_desktop_taskbar_redraw_alone(&layout));
        /* The open start menu sits just above the shelf. */
        assert(starstruck_desktop_layout_set_start_menu_open(&layout, 1U));
        assert(!starstruck_desktop_taskbar_redraw_alone(&layout));
        assert(starstruck_desktop_layout_set_start_menu_open(&layout, 0U));
        assert(starstruck_desktop_taskbar_redraw_alone(&layout));
        assert(!starstruck_desktop_taskbar_redraw_alone(0));
    }

    /* Hover targets, the title-bar damage area and when it redraws alone. */
    {
        struct starstruck_desktop_rect damage;
        assert(starstruck_desktop_layout_init(&layout, 1280U, 800U));
        assert(starstruck_desktop_hover_target(&layout,
                   layout.dock[1].x + 5, layout.dock[1].y + 5) ==
               STARSTRUCK_DESKTOP_HIT_DOCK_1);
        assert(starstruck_desktop_hover_target(&layout,
                   layout.orb.x + 18, layout.orb.y + 18) ==
               STARSTRUCK_DESKTOP_HIT_START_ORB);
        assert(starstruck_desktop_hover_target(&layout, 5, 5) ==
               STARSTRUCK_DESKTOP_HIT_NONE);
        assert(starstruck_desktop_hover_target(0, 0, 0) ==
               STARSTRUCK_DESKTOP_HIT_NONE);
        /* No window, no title bar. */
        starstruck_desktop_layout_hide_window(&layout);
        assert(!starstruck_desktop_caption_damage(&layout, &damage));
        assert(!starstruck_desktop_caption_redraw_alone(&layout));

        assert(starstruck_desktop_layout_set_window(&layout, 200, 120, 500U, 300U));
        assert(starstruck_desktop_hover_target(&layout,
                   layout.controls[0].x + 3, layout.controls[0].y + 3) ==
               starstruck_desktop_hit_test(&layout,
                   layout.controls[0].x + 3, layout.controls[0].y + 3));
        {
            uint32_t c;
            int seen_close = 0, seen_min = 0, seen_max = 0;
            for (c = 0U; c < 3U; ++c) {
                enum starstruck_desktop_hit h = starstruck_desktop_hover_target(
                    &layout, layout.controls[c].x + 3, layout.controls[c].y + 3);
                seen_close |= h == STARSTRUCK_DESKTOP_HIT_WINDOW_CLOSE;
                seen_min |= h == STARSTRUCK_DESKTOP_HIT_WINDOW_MINIMIZE;
                seen_max |= h == STARSTRUCK_DESKTOP_HIT_WINDOW_MAXIMIZE;
            }
            assert(seen_close && seen_min && seen_max);
        }
        /* The title bar and the window body are not hover targets. */
        assert(starstruck_desktop_hover_target(&layout, 230, 130) ==
               STARSTRUCK_DESKTOP_HIT_NONE);
        assert(starstruck_desktop_hover_target(&layout, 300, 300) ==
               STARSTRUCK_DESKTOP_HIT_NONE);

        assert(starstruck_desktop_caption_damage(&layout, &damage));
        assert(damage.x == 200 && damage.y == 120);
        assert(damage.width == 500U &&
               damage.height == STARSTRUCK_DESKTOP_TITLEBAR_HEIGHT);
        assert(!starstruck_desktop_caption_damage(&layout, 0));
        assert(!starstruck_desktop_caption_damage(0, &damage));
        assert(starstruck_desktop_caption_redraw_alone(&layout));
        /* The open start menu is far below this title bar... */
        assert(starstruck_desktop_layout_set_start_menu_open(&layout, 1U));
        assert(starstruck_desktop_caption_redraw_alone(&layout));
        /* ...but not below one that sits just above the menu. */
        assert(starstruck_desktop_layout_set_window(&layout,
                   layout.start_menu.x, layout.start_menu.y - 20, 300U, 200U));
        assert(!starstruck_desktop_caption_redraw_alone(&layout));
        assert(starstruck_desktop_layout_set_start_menu_open(&layout, 0U));
        assert(starstruck_desktop_caption_redraw_alone(&layout));
        /* A window dropped down next to the taskbar is not alone either. */
        assert(starstruck_desktop_layout_set_window(&layout, 200,
                   layout.shelf.y - 40, 500U, 60U));
        assert(!starstruck_desktop_caption_redraw_alone(&layout));
        assert(!starstruck_desktop_caption_redraw_alone(0));
    }

    /* Growing a damage area so a clipped redraw matches a full one. */
    {
        struct starstruck_desktop_rect d, bar;
        assert(starstruck_desktop_layout_init(&layout, 1280U, 800U));
        starstruck_desktop_layout_hide_window(&layout);
        assert(starstruck_desktop_taskbar_damage(&layout, &bar));
        /* Clear of everything: unchanged. */
        d.x = 100; d.y = 100; d.width = 200U; d.height = 150U;
        assert(starstruck_desktop_expand_damage(&layout, &d));
        assert(d.x == 100 && d.y == 100 && d.width == 200U && d.height == 150U);
        /* Partly off the screen: cut to the screen. */
        d.x = -50; d.y = -20; d.width = 200U; d.height = 100U;
        assert(starstruck_desktop_expand_damage(&layout, &d));
        assert(d.x == 0 && d.y == 0 && d.width == 150U && d.height == 80U);
        /* Wholly off the screen: nothing to redraw. */
        d.x = 2000; d.y = 10; d.width = 10U; d.height = 10U;
        assert(!starstruck_desktop_expand_damage(&layout, &d));
        /* Touching the taskbar's glass: the whole strip is taken in (not
         * the name label's space above it, which is not glass). */
        d.x = 600; d.y = layout.shelf.y - 10; d.width = 40U; d.height = 20U;
        assert(starstruck_desktop_expand_damage(&layout, &d));
        assert(d.x == bar.x && d.width == bar.width);
        assert(d.y == layout.shelf.y - 10 &&
               d.y + (int32_t)d.height == bar.y + (int32_t)bar.height);
        /* Only in the label's space: left as it is. */
        d.x = 600; d.y = layout.shelf.y - 20; d.width = 40U; d.height = 10U;
        assert(starstruck_desktop_expand_damage(&layout, &d));
        assert(d.x == 600 && d.width == 40U);
        /* Touching the open start menu takes the whole menu in (it ends
         * just above the taskbar strip, so the strip stays out). */
        assert(starstruck_desktop_layout_set_start_menu_open(&layout, 1U));
        d.x = layout.start_menu.x + 10; d.y = layout.start_menu.y - 30;
        d.width = 20U; d.height = 40U;
        assert(starstruck_desktop_expand_damage(&layout, &d));
        assert(d.x == layout.start_menu.x && d.y == layout.start_menu.y - 30);
        assert(d.width == layout.start_menu.width);
        assert(d.y + (int32_t)d.height ==
               layout.start_menu.y + (int32_t)layout.start_menu.height);
        assert(starstruck_desktop_layout_set_start_menu_open(&layout, 0U));
        /* A window's title bar touched at one end is taken in whole, and a
         * title bar that then reaches the taskbar brings the strip in too. */
        assert(starstruck_desktop_layout_set_window(&layout, 300, 200, 400U, 200U));
        d.x = 690; d.y = 210; d.width = 30U; d.height = 10U;
        assert(starstruck_desktop_expand_damage(&layout, &d));
        assert(d.x == 300 && d.y == 200 && d.width == 420U &&
               d.height == STARSTRUCK_DESKTOP_TITLEBAR_HEIGHT);
        {
            /* The glass starts at the orb halo, 4 px above the shelf. */
            const int32_t glass_y = layout.shelf.y - 4;
            int32_t left = bar.x < 300 ? bar.x : 300;
            int32_t right = bar.x + (int32_t)bar.width > 700 ?
                bar.x + (int32_t)bar.width : 700;
            assert(starstruck_desktop_layout_set_window(&layout, 300,
                       glass_y - 20, 400U, 60U));
            d.x = 310; d.y = glass_y - 18; d.width = 10U; d.height = 4U;
            assert(starstruck_desktop_expand_damage(&layout, &d));
            assert(d.x == left && d.x + (int32_t)d.width == right);
            assert(d.y == glass_y - 20 &&
                   d.y + (int32_t)d.height == bar.y + (int32_t)bar.height);
        }
        assert(!starstruck_desktop_expand_damage(&layout, 0));
        assert(!starstruck_desktop_expand_damage(0, &d));
        /* Title bars of windows under the focused one are taken in too. */
        {
            struct starstruck_desktop_rect under[2] = {
                {100, 100, 200U, STARSTRUCK_DESKTOP_TITLEBAR_HEIGHT},
                {900, 100, 200U, STARSTRUCK_DESKTOP_TITLEBAR_HEIGHT}
            };
            struct starstruck_desktop_rect many[
                STARSTRUCK_DESKTOP_MAX_EXTRA_SURFACES + 1U];
            starstruck_desktop_layout_hide_window(&layout);
            d.x = 150; d.y = 110; d.width = 10U; d.height = 40U;
            assert(starstruck_desktop_expand_damage_with(&layout, &d, under, 2U));
            assert(d.x == 100 && d.y == 100 && d.width == 200U &&
                   d.height == 50U);
            /* Without them, the same area stays as it was. */
            d.x = 150; d.y = 110; d.width = 10U; d.height = 40U;
            assert(starstruck_desktop_expand_damage(&layout, &d));
            assert(d.x == 150 && d.width == 10U);
            assert(!starstruck_desktop_expand_damage_with(&layout, &d, 0, 1U));
            assert(!starstruck_desktop_expand_damage_with(&layout, &d, many,
                   STARSTRUCK_DESKTOP_MAX_EXTRA_SURFACES + 1U));
        }
    }

    /* Five to eight taskbar buttons; the glass and menus move to fit. */
    {
        struct starstruck_desktop_layout t;
        int32_t five_orb;
        uint32_t five_wide;
        assert(starstruck_desktop_layout_init(&t, 1280U, 800U));
        assert(t.dock_count == STARSTRUCK_DESKTOP_PINNED_SLOTS);
        assert(t.dock[5].width == 0U);
        five_orb = t.orb.x;
        five_wide = t.shelf.width;
        assert(starstruck_desktop_layout_set_window(&t, 100, 100, 400U, 200U));
        assert(starstruck_desktop_layout_set_start_menu_open(&t, 1U));
        assert(!starstruck_desktop_layout_set_dock_count(&t, 4U));
        assert(!starstruck_desktop_layout_set_dock_count(&t, 9U));
        assert(!starstruck_desktop_layout_set_dock_count(0, 6U));
        assert(starstruck_desktop_layout_set_dock_count(&t, 8U));
        assert(t.dock_count == 8U);
        /* Three more buttons: 3 x (32 + 10) px wider, still centred. */
        assert(t.shelf.width == five_wide + 3U * (STARSTRUCK_DESKTOP_ICON_SIZE +
               STARSTRUCK_DESKTOP_ICON_GAP));
        assert(t.orb.x == five_orb - 63);
        assert(t.dock[7].x == t.dock[6].x + 42 && t.dock[7].width == 32U);
        /* The window and the open start menu stay. */
        assert(t.has_window == 1U && t.window.x == 100 && t.window.width == 400U);
        assert(t.start_menu_open == 1U && t.start_menu.x == t.orb.x - 8);
        assert(starstruck_desktop_layout_set_start_menu_open(&t, 0U));
        assert(starstruck_desktop_hit_test(&t, t.dock[5].x + 4, t.dock[5].y + 4) ==
               STARSTRUCK_DESKTOP_HIT_DOCK_5);
        assert(starstruck_desktop_hit_test(&t, t.dock[7].x + 4, t.dock[7].y + 4) ==
               STARSTRUCK_DESKTOP_HIT_DOCK_7);
        assert(starstruck_desktop_hover_slot(&t, t.dock[6].x + 4, t.dock[6].y + 4) == 6U);
        assert(starstruck_desktop_hover_target(&t, t.dock[6].x + 4, t.dock[6].y + 4) ==
               STARSTRUCK_DESKTOP_HIT_DOCK_6);
        assert(starstruck_desktop_hit_dock_slot(STARSTRUCK_DESKTOP_HIT_DOCK_0) == 0U);
        assert(starstruck_desktop_hit_dock_slot(STARSTRUCK_DESKTOP_HIT_DOCK_4) == 4U);
        assert(starstruck_desktop_hit_dock_slot(STARSTRUCK_DESKTOP_HIT_DOCK_7) == 7U);
        assert(starstruck_desktop_hit_dock_slot(STARSTRUCK_DESKTOP_HIT_START_ORB) ==
               STARSTRUCK_DESKTOP_DOCK_SLOTS);
        /* Back to five: the extra buttons are gone. */
        assert(starstruck_desktop_layout_set_dock_count(&t, 5U));
        assert(t.shelf.width == five_wide && t.orb.x == five_orb);
        assert(starstruck_desktop_hit_test(&t, t.dock[4].x + 50, t.dock[4].y + 4) !=
               STARSTRUCK_DESKTOP_HIT_DOCK_5);
    }

    /* Start menu search: type, match, move, choose, start over. */
    {
        struct starstruck_desktop_layout t;
        struct starstruck_desktop_start_search *q = &t.search;
        const char *word;
        assert(starstruck_desktop_layout_init(&t, 1280U, 800U));
        /* Empty query: the four pinned apps, nothing selected. */
        assert(q->count == 4U && q->rows[0] == 1U && q->rows[3] == 4U);
        assert(q->selected == STARSTRUCK_DESKTOP_SEARCH_NONE);
        assert(starstruck_desktop_start_search_choice(&t) == 0U);
        /* Down picks the first pinned app, Up stops at the top. */
        assert(starstruck_desktop_start_search_move(&t, 1));
        assert(starstruck_desktop_start_search_choice(&t) == 1U);
        assert(!starstruck_desktop_start_search_move(&t, -1));
        assert(starstruck_desktop_layout_set_start_menu_open(&t, 1U));
        assert(q->selected == STARSTRUCK_DESKTOP_SEARCH_NONE);

        /* "no" matches Notepad by name; it is selected at once. */
        assert(starstruck_desktop_start_search_type(&t, 'N'));
        assert(starstruck_desktop_start_search_type(&t, 'o'));
        assert(q->count == 1U && q->rows[0] == 8U && q->rows[1] == 0U);
        assert(starstruck_desktop_start_search_choice(&t) == 8U);
        /* Empty rows cannot be clicked. */
        assert(starstruck_desktop_hit_test(&t, t.start_items[1].x + 4,
               t.start_items[1].y + 4) == STARSTRUCK_DESKTOP_HIT_START_MENU);
        assert(starstruck_desktop_hit_test(&t, t.start_items[0].x + 4,
               t.start_items[0].y + 4) == STARSTRUCK_DESKTOP_HIT_START_ITEM_0);

        /* "s": names that start with s, then names with a word that does
         * (App Store, Task Manager has none), then inside a name. */
        starstruck_desktop_start_search_reset(&t);
        assert(starstruck_desktop_start_search_type(&t, 's'));
        assert(q->rows[0] == 5U); /* Settings */
        assert(q->rows[1] == 4U); /* App Store */
        assert(q->count == 4U);
        assert(starstruck_desktop_start_search_move(&t, 1));
        assert(starstruck_desktop_start_search_move(&t, 1));
        assert(starstruck_desktop_start_search_move(&t, 1));
        assert(!starstruck_desktop_start_search_move(&t, 1));
        assert(q->selected == 3U);

        /* Other words: Windows and Linux names find the right app. */
        starstruck_desktop_start_search_reset(&t);
        for (word = "cmd"; *word != '\0'; ++word)
            assert(starstruck_desktop_start_search_type(&t, *word));
        assert(q->count == 1U && q->rows[0] == 3U);
        starstruck_desktop_start_search_reset(&t);
        for (word = "control"; *word != '\0'; ++word)
            assert(starstruck_desktop_start_search_type(&t, *word));
        assert(q->count == 1U && q->rows[0] == 5U);

        /* No match: no rows, nothing to start; Backspace brings them back. */
        starstruck_desktop_start_search_reset(&t);
        assert(starstruck_desktop_start_search_type(&t, 'z'));
        assert(starstruck_desktop_start_search_type(&t, 'q'));
        assert(q->count == 0U && starstruck_desktop_start_search_choice(&t) == 0U);
        assert(!starstruck_desktop_start_search_move(&t, 1));
        assert(starstruck_desktop_start_search_erase(&t));
        assert(starstruck_desktop_start_search_erase(&t));
        assert(!starstruck_desktop_start_search_erase(&t));
        assert(q->count == 4U && q->length == 0U);

        /* No leading space, no control keys, and a full box stops. */
        assert(!starstruck_desktop_start_search_type(&t, ' '));
        assert(!starstruck_desktop_start_search_type(&t, '\n'));
        {
            uint32_t n;
            for (n = 0U; n < STARSTRUCK_DESKTOP_SEARCH_MAX; ++n)
                assert(starstruck_desktop_start_search_type(&t, 'x'));
            assert(!starstruck_desktop_start_search_type(&t, 'x'));
            assert(q->length == STARSTRUCK_DESKTOP_SEARCH_MAX);
            assert(q->query[STARSTRUCK_DESKTOP_SEARCH_MAX] == '\0');
        }
        /* The query survives a new taskbar button, and closing clears it. */
        assert(starstruck_desktop_layout_set_dock_count(&t, 6U));
        assert(q->length == STARSTRUCK_DESKTOP_SEARCH_MAX);
        assert(starstruck_desktop_layout_set_start_menu_open(&t, 0U));
        assert(q->length == 0U && q->count == 4U);

        assert(starstruck_desktop_app_title(6U)[0] == 'T');
        assert(starstruck_desktop_app_title(9U)[0] == '\0');
        assert(starstruck_desktop_app_note(0U)[0] == '\0');
        assert(!starstruck_desktop_start_search_type(0, 'a'));
        assert(starstruck_desktop_start_search_choice(0) == 0U);
    }

    /* The live disc's first screen: two tiles, and Back on the next. */
    {
        struct starstruck_desktop_rect card, tryit, install, back;
        assert(starstruck_live_card(1280U, 800U, STARSTRUCK_LIVE_SCREEN_WELCOME, &card));
        assert(card.x == 340 && card.y == 235 && card.width == 600U);
        assert(starstruck_live_choice_rect(1280U, 800U, STARSTRUCK_LIVE_CHOICE_TRY, &tryit));
        assert(starstruck_live_choice_rect(1280U, 800U, STARSTRUCK_LIVE_CHOICE_INSTALL, &install));
        /* Both inside the card, side by side, 30 px apart. */
        assert(tryit.x == card.x + 30 && tryit.y == card.y + 120);
        assert(install.x == tryit.x + (int32_t)tryit.width + 30);
        assert(install.x + (int32_t)install.width + 30 == card.x + (int32_t)card.width);
        assert(starstruck_live_choice_at(1280U, 800U, STARSTRUCK_LIVE_SCREEN_WELCOME,
               tryit.x + 5, tryit.y + 5) == STARSTRUCK_LIVE_CHOICE_TRY);
        assert(starstruck_live_choice_at(1280U, 800U, STARSTRUCK_LIVE_SCREEN_WELCOME,
               install.x + (int32_t)install.width - 1,
               install.y + (int32_t)install.height - 1) == STARSTRUCK_LIVE_CHOICE_INSTALL);
        /* Between the tiles, and Back's spot on the wrong screen: nothing. */
        assert(starstruck_live_choice_at(1280U, 800U, STARSTRUCK_LIVE_SCREEN_WELCOME,
               tryit.x + (int32_t)tryit.width + 10, tryit.y + 10) ==
               STARSTRUCK_LIVE_CHOICE_NONE);
        assert(starstruck_live_choice_rect(1280U, 800U, STARSTRUCK_LIVE_CHOICE_BACK, &back));
        assert(starstruck_live_choice_at(1280U, 800U, STARSTRUCK_LIVE_SCREEN_WELCOME,
               back.x + 5, back.y + 5) != STARSTRUCK_LIVE_CHOICE_BACK);
        assert(starstruck_live_choice_at(1280U, 800U, STARSTRUCK_LIVE_SCREEN_INSTALL,
               back.x + 5, back.y + 5) == STARSTRUCK_LIVE_CHOICE_BACK);
        assert(starstruck_live_choice_at(1280U, 800U, STARSTRUCK_LIVE_SCREEN_INSTALL,
               tryit.x + 5, tryit.y + 5) == STARSTRUCK_LIVE_CHOICE_NONE);
        assert(starstruck_live_card(1280U, 800U, STARSTRUCK_LIVE_SCREEN_INSTALL, &card));
        assert(back.y + (int32_t)back.height < card.y + (int32_t)card.height);
        /* Smallest screen that fits; smaller ones skip the screen. */
        assert(starstruck_live_card(640U, 400U, STARSTRUCK_LIVE_SCREEN_WELCOME, &card));
        assert(card.x == 20 && card.y == 35);
        assert(!starstruck_live_card(639U, 400U, STARSTRUCK_LIVE_SCREEN_WELCOME, &card));
        assert(!starstruck_live_choice_rect(640U, 399U, STARSTRUCK_LIVE_CHOICE_TRY, &tryit));
        assert(!starstruck_live_card(1280U, 800U, STARSTRUCK_LIVE_SCREEN_NONE, &card));
        assert(!starstruck_live_choice_rect(1280U, 800U, STARSTRUCK_LIVE_CHOICE_NONE, &tryit));
    }

    puts("x86-64 desktop layout and hit-test tests passed");
    return 0;
}
