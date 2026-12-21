#include "desktop_layout.h"
#include "desktop_apps.h"

static int contains(
    const struct starstruck_desktop_rect *rect,
    int32_t x,
    int32_t y)
{
    int64_t right, bottom;
    if (rect == 0 || rect->width == 0U || rect->height == 0U ||
        x < rect->x || y < rect->y)
        return 0;
    right = (int64_t)rect->x + rect->width;
    bottom = (int64_t)rect->y + rect->height;
    return (int64_t)x < right && (int64_t)y < bottom;
}

/*
 * Window, title bar and caption buttons. controls[] keeps its meaning
 * (0 maximize, 1 minimize, 2 close) but the buttons are laid out the way
 * Windows users expect: minimize, maximize, then a wider close at the
 * right end of the title bar.
 */
static void place_window(struct starstruck_desktop_layout *layout,
    int32_t x, int32_t y, uint32_t width, uint32_t height)
{
    int32_t right = x + (int32_t)width - (int32_t)STARSTRUCK_DESKTOP_WINDOW_FRAME;
    int32_t close_x = right - (int32_t)STARSTRUCK_DESKTOP_CAPTION_CLOSE_WIDTH;
    int32_t max_x = close_x - (int32_t)STARSTRUCK_DESKTOP_CAPTION_GAP -
        (int32_t)STARSTRUCK_DESKTOP_CAPTION_WIDTH;
    int32_t min_x = max_x - (int32_t)STARSTRUCK_DESKTOP_CAPTION_GAP -
        (int32_t)STARSTRUCK_DESKTOP_CAPTION_WIDTH;
    int32_t top = y + STARSTRUCK_DESKTOP_CAPTION_TOP;

    layout->window.x = x;
    layout->window.y = y;
    layout->window.width = width;
    layout->window.height = height;
    layout->titlebar.x = x;
    layout->titlebar.y = y;
    layout->titlebar.width = width;
    layout->titlebar.height = height < STARSTRUCK_DESKTOP_TITLEBAR_HEIGHT ?
        height : STARSTRUCK_DESKTOP_TITLEBAR_HEIGHT;
    layout->controls[0] = (struct starstruck_desktop_rect){
        max_x, top, STARSTRUCK_DESKTOP_CAPTION_WIDTH,
        STARSTRUCK_DESKTOP_CAPTION_HEIGHT};
    layout->controls[1] = (struct starstruck_desktop_rect){
        min_x, top, STARSTRUCK_DESKTOP_CAPTION_WIDTH,
        STARSTRUCK_DESKTOP_CAPTION_HEIGHT};
    layout->controls[2] = (struct starstruck_desktop_rect){
        close_x, top, STARSTRUCK_DESKTOP_CAPTION_CLOSE_WIDTH,
        STARSTRUCK_DESKTOP_CAPTION_HEIGHT};
}

static enum starstruck_desktop_hit dock_hit(uint32_t slot)
{
    if (slot < STARSTRUCK_DESKTOP_PINNED_SLOTS)
        return (enum starstruck_desktop_hit)(STARSTRUCK_DESKTOP_HIT_DOCK_0 + slot);
    return (enum starstruck_desktop_hit)(STARSTRUCK_DESKTOP_HIT_DOCK_5 +
        (slot - STARSTRUCK_DESKTOP_PINNED_SLOTS));
}

uint32_t starstruck_desktop_hit_dock_slot(enum starstruck_desktop_hit hit)
{
    if (hit >= STARSTRUCK_DESKTOP_HIT_DOCK_0 &&
        hit <= STARSTRUCK_DESKTOP_HIT_DOCK_4)
        return (uint32_t)(hit - STARSTRUCK_DESKTOP_HIT_DOCK_0);
    if (hit >= STARSTRUCK_DESKTOP_HIT_DOCK_5 &&
        hit <= STARSTRUCK_DESKTOP_HIT_DOCK_7)
        return STARSTRUCK_DESKTOP_PINNED_SLOTS +
            (uint32_t)(hit - STARSTRUCK_DESKTOP_HIT_DOCK_5);
    return STARSTRUCK_DESKTOP_DOCK_SLOTS;
}

static int layout_init(
    struct starstruck_desktop_layout *layout,
    uint32_t width,
    uint32_t height,
    uint32_t dock_count);

int starstruck_desktop_layout_init(
    struct starstruck_desktop_layout *layout,
    uint32_t width,
    uint32_t height)
{
    return layout_init(layout, width, height, STARSTRUCK_DESKTOP_PINNED_SLOTS);
}

int starstruck_desktop_layout_set_dock_count(
    struct starstruck_desktop_layout *layout, uint32_t count)
{
    struct starstruck_desktop_rect window;
    struct starstruck_desktop_start_search search;
    uint8_t has_window, start_open, audio_open;
    if (layout == 0 || count < STARSTRUCK_DESKTOP_PINNED_SLOTS ||
        count > STARSTRUCK_DESKTOP_DOCK_SLOTS)
        return 0;
    if (count == layout->dock_count)
        return 1;
    window = layout->window;
    search = layout->search;
    has_window = layout->has_window;
    start_open = layout->start_menu_open;
    audio_open = layout->audio_menu_open;
    if (!layout_init(layout, layout->width, layout->height, count))
        return 0;
    if (has_window != 0U) {
        place_window(layout, window.x, window.y, window.width, window.height);
        layout->has_window = 1U;
    } else {
        layout->has_window = 0U;
    }
    layout->start_menu_open = start_open != 0U && layout->has_start_menu != 0U;
    layout->audio_menu_open = audio_open != 0U && layout->has_audio_menu != 0U;
    layout->search = search;
    return 1;
}

static int layout_init(
    struct starstruck_desktop_layout *layout,
    uint32_t width,
    uint32_t height,
    uint32_t dock_count)
{
    uint32_t i;
    uint32_t dock_width = STARSTRUCK_DESKTOP_ICON_SIZE;
    uint32_t dock_gap = STARSTRUCK_DESKTOP_ICON_GAP;
    uint32_t dock_total = dock_width * dock_count + dock_gap * (dock_count - 1U);
    uint32_t group_total;
    uint32_t group_start;
    uint32_t dock_start;
    uint32_t shelf_width;

    if (layout == 0 || width < 80U || height < 80U ||
        width > 0x7FFFFFFFU || height > 0x7FFFFFFFU)
        return 0;

    layout->width = width;
    layout->height = height;
    starstruck_desktop_start_search_reset(layout);
    layout->dock_count = dock_count;
    layout->has_shelf = 0U;
    layout->has_window = 0U;
    layout->shelf = (struct starstruck_desktop_rect){0};
    layout->window = (struct starstruck_desktop_rect){0};
    layout->titlebar = (struct starstruck_desktop_rect){0};
    for (i = 0U; i < STARSTRUCK_DESKTOP_DOCK_SLOTS; ++i)
        layout->dock[i] = (struct starstruck_desktop_rect){0};
    for (i = 0U; i < 3U; ++i)
        layout->controls[i] = (struct starstruck_desktop_rect){0};
    layout->has_orb = 0U;
    layout->has_start_menu = 0U;
    layout->start_menu_open = 0U;
    layout->orb = (struct starstruck_desktop_rect){0};
    layout->start_menu = (struct starstruck_desktop_rect){0};
    for (i = 0U; i < STARSTRUCK_DESKTOP_START_ITEMS; ++i)
        layout->start_items[i] = (struct starstruck_desktop_rect){0};
    for (i = 0U; i < STARSTRUCK_DESKTOP_START_LINKS; ++i)
        layout->start_links[i] = (struct starstruck_desktop_rect){0};
    for (i = 0U; i < STARSTRUCK_DESKTOP_START_POWER; ++i)
        layout->start_power[i] = (struct starstruck_desktop_rect){0};
    layout->has_volume = 0U;
    layout->has_audio_menu = 0U;
    layout->audio_menu_open = 0U;
    layout->context_menu_open = 0U;
    layout->context_menu = (struct starstruck_desktop_rect){0};
    for (i = 0U; i < STARSTRUCK_DESKTOP_CONTEXT_ITEMS; ++i)
        layout->context_items[i] = (struct starstruck_desktop_rect){0};
    layout->volume_button = (struct starstruck_desktop_rect){0};
    layout->has_clock = 0U;
    layout->clock = (struct starstruck_desktop_rect){0};
    layout->audio_menu = (struct starstruck_desktop_rect){0};

    if (width >= 320U && height >= 160U) {
        /*
         * The start orb sits left of the buttons and the whole group is
         * centred on the shelf, with SHELF_PAD pixels of glass either side.
         */
        group_total = dock_total;
        if (width >= STARSTRUCK_DESKTOP_ORB_MIN_WIDTH)
            group_total += STARSTRUCK_DESKTOP_ORB_SIZE + dock_gap;
        shelf_width = group_total + STARSTRUCK_DESKTOP_SHELF_PAD * 2U;
        if (shelf_width > width - 24U)
            shelf_width = width - 24U;
        layout->shelf.x = (int32_t)((width - shelf_width) / 2U);
        layout->shelf.y = (int32_t)(height - STARSTRUCK_DESKTOP_SHELF_HEIGHT -
            STARSTRUCK_DESKTOP_SHELF_MARGIN);
        layout->shelf.width = shelf_width;
        layout->shelf.height = STARSTRUCK_DESKTOP_SHELF_HEIGHT;
        layout->has_shelf = 1U;
        /* renderer2d.c's draw_aero_background makes the same choice. */
        if (width >= STARSTRUCK_DESKTOP_ORB_MIN_WIDTH &&
            (uint32_t)layout->shelf.x + shelf_width +
                STARSTRUCK_DESKTOP_TRAY_WIDTH + 12U <= width) {
            layout->volume_button.x = layout->shelf.x + (int32_t)shelf_width;
            layout->volume_button.y =
                layout->shelf.y + STARSTRUCK_DESKTOP_VOLUME_TOP;
            layout->volume_button.width = STARSTRUCK_DESKTOP_VOLUME_SIZE;
            layout->volume_button.height = STARSTRUCK_DESKTOP_VOLUME_SIZE;
            layout->shelf.width += STARSTRUCK_DESKTOP_TRAY_WIDTH;
            layout->has_volume = 1U;
            /* The clock after the speaker, when the screen has room. */
            if ((uint32_t)layout->shelf.x + layout->shelf.width +
                    STARSTRUCK_DESKTOP_CLOCK_WIDTH + 12U <= width) {
                layout->clock.x = layout->shelf.x + (int32_t)layout->shelf.width - 6;
                layout->clock.y = layout->shelf.y + 6;
                layout->clock.width = STARSTRUCK_DESKTOP_CLOCK_WIDTH;
                layout->clock.height = 30U;
                layout->shelf.width += STARSTRUCK_DESKTOP_CLOCK_WIDTH;
                layout->has_clock = 1U;
            }
        }

        group_start = (width - group_total) / 2U;
        dock_start = group_start;
        if (width >= STARSTRUCK_DESKTOP_ORB_MIN_WIDTH) {
            /* The orb floats a little higher than the icons, like Aero's. */
            layout->orb.x = (int32_t)group_start;
            layout->orb.y = layout->shelf.y + STARSTRUCK_DESKTOP_ORB_TOP;
            layout->orb.width = STARSTRUCK_DESKTOP_ORB_SIZE;
            layout->orb.height = STARSTRUCK_DESKTOP_ORB_SIZE;
            layout->has_orb = 1U;
            dock_start += STARSTRUCK_DESKTOP_ORB_SIZE + dock_gap;
        }
        for (i = 0U; i < dock_count; ++i) {
            layout->dock[i].x =
                (int32_t)(dock_start + i * (dock_width + dock_gap));
            layout->dock[i].y = layout->shelf.y + STARSTRUCK_DESKTOP_ICON_TOP;
            layout->dock[i].width = dock_width;
            layout->dock[i].height = dock_width;
        }
    }

    /* The audio menu opens above the speaker, lined up with the shelf's
     * right end, like the start menu above the orb. */
    if (layout->has_volume != 0U && width >= 640U && height >= 400U &&
        (uint32_t)layout->shelf.y >= STARSTRUCK_DESKTOP_AUDIO_MENU_HEIGHT + 16U) {
        int64_t menu_x = (int64_t)layout->shelf.x + layout->shelf.width -
            STARSTRUCK_DESKTOP_AUDIO_MENU_WIDTH;
        if (menu_x + STARSTRUCK_DESKTOP_AUDIO_MENU_WIDTH + 8 > (int64_t)width)
            menu_x = (int64_t)width - STARSTRUCK_DESKTOP_AUDIO_MENU_WIDTH - 8;
        if (menu_x < 8)
            menu_x = 8;
        layout->audio_menu.x = (int32_t)menu_x;
        layout->audio_menu.y = layout->shelf.y - 8 -
            (int32_t)STARSTRUCK_DESKTOP_AUDIO_MENU_HEIGHT;
        layout->audio_menu.width = STARSTRUCK_DESKTOP_AUDIO_MENU_WIDTH;
        layout->audio_menu.height = STARSTRUCK_DESKTOP_AUDIO_MENU_HEIGHT;
        layout->has_audio_menu = 1U;
    }

    if (width >= 640U && height >= 400U) {
        int32_t window_x = (int32_t)(width / 2U) - 260;
        int32_t window_y = (int32_t)(height / 2U) - 145;

        place_window(layout, window_x, window_y, 520U, 290U);
        layout->has_window = 1U;
    }

    if (layout->has_orb != 0U && width >= 640U && height >= 400U) {
        int64_t menu_x = (int64_t)layout->orb.x - 8;
        int64_t max_x = (int64_t)width - STARSTRUCK_DESKTOP_START_MENU_WIDTH - 8;
        uint32_t menu_height = STARSTRUCK_DESKTOP_START_MENU_HEIGHT;

        if (menu_x > max_x)
            menu_x = max_x;
        if (menu_x < 8)
            menu_x = 8;
        /* Sit just above the shelf; shrink on short screens. */
        if ((uint32_t)layout->shelf.y < menu_height + 16U)
            menu_height = (uint32_t)layout->shelf.y - 16U;
        layout->start_menu.x = (int32_t)menu_x;
        layout->start_menu.y = layout->shelf.y - 8 - (int32_t)menu_height;
        layout->start_menu.width = STARSTRUCK_DESKTOP_START_MENU_WIDTH;
        layout->start_menu.height = menu_height;
        for (i = 0U; i < STARSTRUCK_DESKTOP_START_ITEMS; ++i) {
            layout->start_items[i].x =
                layout->start_menu.x + STARSTRUCK_DESKTOP_START_ITEM_X;
            layout->start_items[i].y = layout->start_menu.y +
                STARSTRUCK_DESKTOP_START_ITEM_Y +
                (int32_t)i * STARSTRUCK_DESKTOP_START_ITEM_STEP;
            layout->start_items[i].width = STARSTRUCK_DESKTOP_START_ITEM_WIDTH;
            layout->start_items[i].height = STARSTRUCK_DESKTOP_START_ITEM_HEIGHT;
        }
        for (i = 0U; i < STARSTRUCK_DESKTOP_START_LINKS; ++i) {
            int32_t link_y = STARSTRUCK_DESKTOP_START_LINK_Y +
                (int32_t)i * STARSTRUCK_DESKTOP_START_LINK_STEP;
            /*
             * A short screen shrinks the menu; drop links that no longer fit
             * above the StarstruckOS name at the bottom of the column (the
             * power strip sits under the column).
             */
            if ((uint32_t)link_y + STARSTRUCK_DESKTOP_START_LINK_HEIGHT + 30U +
                    STARSTRUCK_DESKTOP_START_POWER_STRIP > menu_height) {
                layout->start_links[i] = (struct starstruck_desktop_rect){0};
                continue;
            }
            layout->start_links[i].x =
                layout->start_menu.x + STARSTRUCK_DESKTOP_START_LINK_X;
            layout->start_links[i].y = layout->start_menu.y + link_y;
            layout->start_links[i].width = STARSTRUCK_DESKTOP_START_LINK_WIDTH;
            layout->start_links[i].height = STARSTRUCK_DESKTOP_START_LINK_HEIGHT;
        }
        /*
         * Power strip: Lock, Restart, Shut down, right-aligned on the
         * menu's bottom strip. Only on a menu at full height, so the
         * buttons never squeeze the apps.
         */
        if (menu_height == STARSTRUCK_DESKTOP_START_MENU_HEIGHT) {
            static const uint32_t widths[STARSTRUCK_DESKTOP_START_POWER] = {
                56U, 70U, 84U
            };
            int32_t right = layout->start_menu.x +
                (int32_t)STARSTRUCK_DESKTOP_START_MENU_WIDTH - 12;
            int32_t top = layout->start_menu.y + (int32_t)menu_height -
                (int32_t)STARSTRUCK_DESKTOP_START_POWER_STRIP + 2;
            uint32_t k = STARSTRUCK_DESKTOP_START_POWER;
            while (k > 0U) {
                --k;
                right -= (int32_t)widths[k];
                layout->start_power[k] = (struct starstruck_desktop_rect){
                    right, top, widths[k], STARSTRUCK_DESKTOP_START_POWER_HEIGHT};
                right -= (int32_t)STARSTRUCK_DESKTOP_START_POWER_GAP;
            }
        }
        layout->has_start_menu = 1U;
    }

    return 1;
}

int starstruck_desktop_layout_set_start_menu_open(
    struct starstruck_desktop_layout *layout,
    uint8_t open)
{
    if (layout == 0)
        return 0;
    if (open != 0U && layout->has_start_menu == 0U)
        return 0;
    if ((open != 0U) != (layout->start_menu_open != 0U))
        starstruck_desktop_start_search_reset(layout);
    layout->start_menu_open = open != 0U ? 1U : 0U;
    return 1;
}

int starstruck_desktop_layout_set_audio_menu_open(
    struct starstruck_desktop_layout *layout,
    uint8_t open)
{
    if (layout == 0)
        return 0;
    if (open != 0U && layout->has_audio_menu == 0U)
        return 0;
    layout->audio_menu_open = open != 0U ? 1U : 0U;
    return 1;
}

enum starstruck_desktop_hit starstruck_desktop_hit_test(
    const struct starstruck_desktop_layout *layout,
    int32_t x,
    int32_t y)
{
    uint32_t i;

    if (layout == 0)
        return STARSTRUCK_DESKTOP_HIT_NONE;

    /* The right-click menu is the newest thing on screen: on top. */
    if (layout->context_menu_open != 0U) {
        for (i = 0U; i < STARSTRUCK_DESKTOP_CONTEXT_ITEMS; ++i) {
            if (contains(&layout->context_items[i], x, y))
                return (enum starstruck_desktop_hit)
                    (STARSTRUCK_DESKTOP_HIT_CONTEXT_ITEM_0 + i);
        }
        if (contains(&layout->context_menu, x, y))
            return STARSTRUCK_DESKTOP_HIT_CONTEXT_MENU;
    }

    /* An open menu sits above everything, the window included. */
    if (layout->audio_menu_open != 0U && layout->has_audio_menu != 0U &&
        contains(&layout->audio_menu, x, y))
        return STARSTRUCK_DESKTOP_HIT_AUDIO_MENU;
    if (layout->start_menu_open != 0U && layout->has_start_menu != 0U) {
        for (i = 0U; i < STARSTRUCK_DESKTOP_START_ITEMS; ++i) {
            if (layout->search.rows[i] != 0U &&
                contains(&layout->start_items[i], x, y))
                return (enum starstruck_desktop_hit)
                    (STARSTRUCK_DESKTOP_HIT_START_ITEM_0 + i);
        }
        for (i = 0U; i < STARSTRUCK_DESKTOP_START_LINKS; ++i) {
            if (contains(&layout->start_links[i], x, y))
                return (enum starstruck_desktop_hit)
                    (STARSTRUCK_DESKTOP_HIT_START_LINK_0 + i);
        }
        for (i = 0U; i < STARSTRUCK_DESKTOP_START_POWER; ++i) {
            if (contains(&layout->start_power[i], x, y))
                return (enum starstruck_desktop_hit)
                    (STARSTRUCK_DESKTOP_HIT_POWER_LOCK + i);
        }
        if (contains(&layout->start_menu, x, y))
            return STARSTRUCK_DESKTOP_HIT_START_MENU;
    }

    if (layout->has_window != 0U) {
        if (contains(&layout->controls[2], x, y))
            return STARSTRUCK_DESKTOP_HIT_WINDOW_CLOSE;
        if (contains(&layout->controls[1], x, y))
            return STARSTRUCK_DESKTOP_HIT_WINDOW_MINIMIZE;
        if (contains(&layout->controls[0], x, y))
            return STARSTRUCK_DESKTOP_HIT_WINDOW_MAXIMIZE;
        if (contains(&layout->titlebar, x, y))
            return STARSTRUCK_DESKTOP_HIT_WINDOW_TITLEBAR;
        if (contains(&layout->window, x, y))
            return STARSTRUCK_DESKTOP_HIT_WINDOW_BODY;
    }

    if (layout->has_shelf != 0U) {
        if (layout->has_orb != 0U && contains(&layout->orb, x, y))
            return STARSTRUCK_DESKTOP_HIT_START_ORB;
        for (i = 0U; i < layout->dock_count; ++i) {
            if (contains(&layout->dock[i], x, y))
                return dock_hit(i);
        }
        if (layout->has_volume != 0U && contains(&layout->volume_button, x, y))
            return STARSTRUCK_DESKTOP_HIT_VOLUME;
    }

    return STARSTRUCK_DESKTOP_HIT_NONE;
}

int starstruck_desktop_layout_set_window(
    struct starstruck_desktop_layout *layout,
    int32_t x,
    int32_t y,
    uint32_t width,
    uint32_t height)
{
    int64_t right, bottom;

    if (layout == 0 || x < 0 || y < 0 ||
        width < 120U || height < 60U)
        return 0;
    right = (int64_t)x + width;
    bottom = (int64_t)y + height;
    if (right > layout->width || bottom > layout->height)
        return 0;

    place_window(layout, x, y, width, height);
    layout->has_window = 1U;
    return 1;
}

void starstruck_desktop_layout_hide_window(
    struct starstruck_desktop_layout *layout)
{
    if (layout != 0)
        layout->has_window = 0U;
}

uint32_t starstruck_desktop_hover_slot(
    const struct starstruck_desktop_layout *layout,
    int32_t x,
    int32_t y)
{
    return starstruck_desktop_hit_dock_slot(
        starstruck_desktop_hit_test(layout, x, y));
}

enum starstruck_desktop_hit starstruck_desktop_hover_target(
    const struct starstruck_desktop_layout *layout,
    int32_t x,
    int32_t y)
{
    enum starstruck_desktop_hit hit = starstruck_desktop_hit_test(layout, x, y);
    switch (hit) {
    case STARSTRUCK_DESKTOP_HIT_DOCK_0:
    case STARSTRUCK_DESKTOP_HIT_DOCK_1:
    case STARSTRUCK_DESKTOP_HIT_DOCK_2:
    case STARSTRUCK_DESKTOP_HIT_DOCK_3:
    case STARSTRUCK_DESKTOP_HIT_DOCK_4:
    case STARSTRUCK_DESKTOP_HIT_DOCK_5:
    case STARSTRUCK_DESKTOP_HIT_DOCK_6:
    case STARSTRUCK_DESKTOP_HIT_DOCK_7:
    case STARSTRUCK_DESKTOP_HIT_START_ORB:
    case STARSTRUCK_DESKTOP_HIT_VOLUME:
    case STARSTRUCK_DESKTOP_HIT_WINDOW_MINIMIZE:
    case STARSTRUCK_DESKTOP_HIT_WINDOW_MAXIMIZE:
    case STARSTRUCK_DESKTOP_HIT_WINDOW_CLOSE:
    case STARSTRUCK_DESKTOP_HIT_CONTEXT_ITEM_0:
    case STARSTRUCK_DESKTOP_HIT_CONTEXT_ITEM_1:
    case STARSTRUCK_DESKTOP_HIT_CONTEXT_ITEM_2:
    case STARSTRUCK_DESKTOP_HIT_CONTEXT_ITEM_3:
        return hit;
    default:
        return STARSTRUCK_DESKTOP_HIT_NONE;
    }
}

/* The orb's hover halo reaches a few pixels above the shelf. */
#define STARSTRUCK_DESKTOP_ORB_HALO_REACH 4U

/* The taskbar's glass: the shelf, the orb's halo above it, the shadow below. */
static int taskbar_glass(const struct starstruck_desktop_layout *layout,
    struct starstruck_desktop_rect *glass)
{
    if (layout == 0 || glass == 0 || layout->has_shelf == 0U ||
        layout->shelf.width == 0U || layout->shelf.height == 0U)
        return 0;
    *glass = layout->shelf;
    glass->y -= (int32_t)STARSTRUCK_DESKTOP_ORB_HALO_REACH;
    glass->height += STARSTRUCK_DESKTOP_ORB_HALO_REACH +
        STARSTRUCK_DESKTOP_SHELF_MARGIN;
    return 1;
}

int starstruck_desktop_taskbar_damage(
    const struct starstruck_desktop_layout *layout,
    struct starstruck_desktop_rect *damage)
{
    if (layout == 0 || damage == 0 || layout->has_shelf == 0U ||
        layout->shelf.width == 0U || layout->shelf.height == 0U)
        return 0;
    *damage = layout->shelf;
    /* The name label reaches higher than the orb's halo, so it sets the
     * top. The label is not glass, so taskbar_glass leaves it out. */
    damage->y -= (int32_t)STARSTRUCK_DESKTOP_TOOLTIP_REACH;
    damage->height += STARSTRUCK_DESKTOP_TOOLTIP_REACH +
        STARSTRUCK_DESKTOP_SHELF_MARGIN;
    return 1;
}

/* Glass surfaces cast shadows a few pixels past their edges; keep clear. */
#define STARSTRUCK_DESKTOP_SHADOW_REACH 16

static int reaches(
    const struct starstruck_desktop_rect *surface,
    const struct starstruck_desktop_rect *area)
{
    int64_t left = (int64_t)surface->x - STARSTRUCK_DESKTOP_SHADOW_REACH;
    int64_t top = (int64_t)surface->y - STARSTRUCK_DESKTOP_SHADOW_REACH;
    int64_t right = (int64_t)surface->x + surface->width +
        STARSTRUCK_DESKTOP_SHADOW_REACH;
    int64_t bottom = (int64_t)surface->y + surface->height +
        STARSTRUCK_DESKTOP_SHADOW_REACH;
    if (surface->width == 0U || surface->height == 0U)
        return 0;
    return left < (int64_t)area->x + area->width &&
        right > (int64_t)area->x &&
        top < (int64_t)area->y + area->height &&
        bottom > (int64_t)area->y;
}

int starstruck_desktop_taskbar_redraw_alone(
    const struct starstruck_desktop_layout *layout)
{
    struct starstruck_desktop_rect damage;
    if (!starstruck_desktop_taskbar_damage(layout, &damage))
        return 0;
    if (layout->has_window != 0U && reaches(&layout->window, &damage))
        return 0;
    if (layout->start_menu_open != 0U && layout->has_start_menu != 0U &&
        reaches(&layout->start_menu, &damage))
        return 0;
    if (layout->audio_menu_open != 0U && layout->has_audio_menu != 0U &&
        reaches(&layout->audio_menu, &damage))
        return 0;
    return 1;
}

int starstruck_desktop_caption_damage(
    const struct starstruck_desktop_layout *layout,
    struct starstruck_desktop_rect *damage)
{
    if (layout == 0 || damage == 0 || layout->has_window == 0U ||
        layout->window.width == 0U || layout->window.height == 0U)
        return 0;
    *damage = layout->window;
    if (damage->height > STARSTRUCK_DESKTOP_TITLEBAR_HEIGHT)
        damage->height = STARSTRUCK_DESKTOP_TITLEBAR_HEIGHT;
    return 1;
}

int starstruck_desktop_caption_redraw_alone(
    const struct starstruck_desktop_layout *layout)
{
    struct starstruck_desktop_rect caption, taskbar;
    if (!starstruck_desktop_caption_damage(layout, &caption))
        return 0;
    if (starstruck_desktop_taskbar_damage(layout, &taskbar) &&
        reaches(&taskbar, &caption))
        return 0;
    if (layout->start_menu_open != 0U && layout->has_start_menu != 0U &&
        reaches(&layout->start_menu, &caption))
        return 0;
    if (layout->audio_menu_open != 0U && layout->has_audio_menu != 0U &&
        reaches(&layout->audio_menu, &caption))
        return 0;
    return 1;
}

static int overlaps(
    const struct starstruck_desktop_rect *a,
    const struct starstruck_desktop_rect *b)
{
    return a->width != 0U && a->height != 0U &&
        b->width != 0U && b->height != 0U &&
        (int64_t)a->x < (int64_t)b->x + b->width &&
        (int64_t)b->x < (int64_t)a->x + a->width &&
        (int64_t)a->y < (int64_t)b->y + b->height &&
        (int64_t)b->y < (int64_t)a->y + a->height;
}

/* Grow a to also cover b; returns 1 when a changed. */
static int take_in(
    struct starstruck_desktop_rect *a,
    const struct starstruck_desktop_rect *b)
{
    int64_t left = a->x < b->x ? a->x : b->x;
    int64_t top = a->y < b->y ? a->y : b->y;
    int64_t right = (int64_t)a->x + a->width;
    int64_t bottom = (int64_t)a->y + a->height;
    struct starstruck_desktop_rect grown;
    if ((int64_t)b->x + b->width > right) right = (int64_t)b->x + b->width;
    if ((int64_t)b->y + b->height > bottom) bottom = (int64_t)b->y + b->height;
    grown.x = (int32_t)left;
    grown.y = (int32_t)top;
    grown.width = (uint32_t)(right - left);
    grown.height = (uint32_t)(bottom - top);
    if (grown.x == a->x && grown.y == a->y &&
        grown.width == a->width && grown.height == a->height)
        return 0;
    *a = grown;
    return 1;
}

/* Cut a rectangle down to the screen; returns 0 when nothing is left. */
static int keep_on_screen(
    const struct starstruck_desktop_layout *layout,
    struct starstruck_desktop_rect *r)
{
    int64_t left = r->x, top = r->y;
    int64_t right = (int64_t)r->x + r->width;
    int64_t bottom = (int64_t)r->y + r->height;
    if (left < 0) left = 0;
    if (top < 0) top = 0;
    if (right > (int64_t)layout->width) right = layout->width;
    if (bottom > (int64_t)layout->height) bottom = layout->height;
    if (right <= left || bottom <= top)
        return 0;
    r->x = (int32_t)left;
    r->y = (int32_t)top;
    r->width = (uint32_t)(right - left);
    r->height = (uint32_t)(bottom - top);
    return 1;
}

int starstruck_desktop_expand_damage(
    const struct starstruck_desktop_layout *layout,
    struct starstruck_desktop_rect *damage)
{
    return starstruck_desktop_expand_damage_with(layout, damage, 0, 0U);
}

int starstruck_desktop_expand_damage_with(
    const struct starstruck_desktop_layout *layout,
    struct starstruck_desktop_rect *damage,
    const struct starstruck_desktop_rect *extra, uint32_t extra_count)
{
    struct starstruck_desktop_rect surfaces[4U +
        STARSTRUCK_DESKTOP_MAX_EXTRA_SURFACES];
    uint32_t count = 0U, round, i;
    if (layout == 0 || damage == 0 ||
        (extra == 0 && extra_count != 0U) ||
        extra_count > STARSTRUCK_DESKTOP_MAX_EXTRA_SURFACES ||
        !keep_on_screen(layout, damage))
        return 0;
    for (i = 0U; i < extra_count; ++i) {
        surfaces[count] = extra[i];
        if (keep_on_screen(layout, &surfaces[count]))
            ++count;
    }
    if (taskbar_glass(layout, &surfaces[count]) &&
        keep_on_screen(layout, &surfaces[count]))
        ++count;
    if (layout->start_menu_open != 0U && layout->has_start_menu != 0U) {
        surfaces[count] = layout->start_menu;
        if (keep_on_screen(layout, &surfaces[count]))
            ++count;
    }
    if (layout->audio_menu_open != 0U && layout->has_audio_menu != 0U) {
        surfaces[count] = layout->audio_menu;
        if (keep_on_screen(layout, &surfaces[count]))
            ++count;
    }
    if (starstruck_desktop_caption_damage(layout, &surfaces[count]) &&
        keep_on_screen(layout, &surfaces[count]))
        ++count;
    /* Taking one surface in can make the area touch another; at most one
     * round per surface, plus one to see that nothing changed. */
    for (round = 0U; round <= count; ++round) {
        int grew = 0;
        for (i = 0U; i < count; ++i)
            if (overlaps(damage, &surfaces[i]))
                grew |= take_in(damage, &surfaces[i]);
        if (!grew)
            break;
    }
    return 1;
}

/*
 * Start menu search. Apps are matched on their name first, then on a few
 * other words people use for them (a Windows or Linux switcher may type
 * "explorer", "cmd" or "control panel"), case does not matter.
 */
/* Each app's other words; names and notes are in desktop_apps.h. */
static const char *const app_words[STARSTRUCK_DESKTOP_APPS] = {
    "file explorer folders documents finder",
    "web internet",
    "command prompt cmd shell console powershell",
    "store install software",
    "control panel options preferences system",
    "processes memory activity monitor",
    "math numbers",
    "text editor notes"
};

static char lower(char c)
{
    return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
}

/* Where `query` starts in `text` (case ignored): 0 for at the very start,
 * 1 for at the start of a later word, 2 for inside a word, 3 for not. */
static uint32_t match_rank(const char *text, const char *query, uint32_t length)
{
    uint32_t i, j, best = 3U;
    for (i = 0U; text[i] != '\0'; ++i) {
        for (j = 0U; j < length && text[i + j] != '\0' &&
             lower(text[i + j]) == lower(query[j]); ++j) {
        }
        if (j == length) {
            uint32_t rank = i == 0U ? 0U : text[i - 1U] == ' ' ? 1U : 2U;
            if (rank < best)
                best = rank;
        }
    }
    return best;
}

static void search_update(struct starstruck_desktop_layout *layout)
{
    struct starstruck_desktop_start_search *search = &layout->search;
    uint32_t rank, app, i;
    for (i = 0U; i < STARSTRUCK_DESKTOP_START_ITEMS; ++i)
        search->rows[i] = 0U;
    search->count = 0U;
    if (search->length == 0U) {
        /* The pinned apps are apps 1 to 4. */
        for (i = 0U; i < STARSTRUCK_DESKTOP_START_ITEMS; ++i)
            search->rows[i] = (uint8_t)(i + 1U);
        search->count = STARSTRUCK_DESKTOP_START_ITEMS;
        search->selected = STARSTRUCK_DESKTOP_SEARCH_NONE;
        return;
    }
    /* Name at its start, name at a word, name anywhere, other words. */
    for (rank = 0U; rank < 4U; ++rank) {
        for (app = 1U; app <= STARSTRUCK_DESKTOP_APPS &&
             search->count < STARSTRUCK_DESKTOP_START_ITEMS; ++app) {
            uint32_t name_rank = match_rank(starstruck_desktop_app_title(app),
                search->query, search->length);
            uint32_t mine = name_rank < 3U ? name_rank :
                match_rank(app_words[app - 1U], search->query,
                    search->length) < 3U ? 3U : 4U;
            if (mine == rank)
                search->rows[search->count++] = (uint8_t)app;
        }
    }
    search->selected = search->count != 0U ? 0U :
        STARSTRUCK_DESKTOP_SEARCH_NONE;
}

void starstruck_desktop_start_search_reset(
    struct starstruck_desktop_layout *layout)
{
    if (layout == 0)
        return;
    layout->search.query[0] = '\0';
    layout->search.length = 0U;
    search_update(layout);
}

int starstruck_desktop_start_search_type(
    struct starstruck_desktop_layout *layout, char c)
{
    struct starstruck_desktop_start_search *search;
    if (layout == 0 || c < ' ' || c > '~')
        return 0;
    search = &layout->search;
    /* No leading space, and no room past the box. */
    if ((c == ' ' && search->length == 0U) ||
        search->length >= STARSTRUCK_DESKTOP_SEARCH_MAX)
        return 0;
    search->query[search->length++] = c;
    search->query[search->length] = '\0';
    search_update(layout);
    return 1;
}

int starstruck_desktop_start_search_erase(
    struct starstruck_desktop_layout *layout)
{
    if (layout == 0 || layout->search.length == 0U)
        return 0;
    layout->search.query[--layout->search.length] = '\0';
    search_update(layout);
    return 1;
}

int starstruck_desktop_start_search_move(
    struct starstruck_desktop_layout *layout, int32_t delta)
{
    struct starstruck_desktop_start_search *search;
    int32_t row;
    if (layout == 0 || layout->search.count == 0U || delta == 0)
        return 0;
    search = &layout->search;
    if (search->selected == STARSTRUCK_DESKTOP_SEARCH_NONE) {
        /* Down starts at the top, Up at the bottom. */
        search->selected = delta > 0 ? 0U : (uint8_t)(search->count - 1U);
        return 1;
    }
    row = (int32_t)search->selected + (delta > 0 ? 1 : -1);
    if (row < 0 || row >= (int32_t)search->count)
        return 0;
    search->selected = (uint8_t)row;
    return 1;
}

uint32_t starstruck_desktop_start_search_choice(
    const struct starstruck_desktop_layout *layout)
{
    if (layout == 0 || layout->search.selected >= layout->search.count)
        return 0U;
    return layout->search.rows[layout->search.selected];
}

int starstruck_desktop_layout_open_context_menu(
    struct starstruck_desktop_layout *layout, int32_t x, int32_t y)
{
    uint32_t height = STARSTRUCK_DESKTOP_CONTEXT_ROW *
        STARSTRUCK_DESKTOP_CONTEXT_ITEMS + STARSTRUCK_DESKTOP_CONTEXT_PAD * 2U;
    int64_t bottom_limit, right_limit;
    uint32_t i;
    if (layout == 0 || layout->width < STARSTRUCK_DESKTOP_CONTEXT_WIDTH ||
        layout->height < height + STARSTRUCK_DESKTOP_SHELF_HEIGHT +
            STARSTRUCK_DESKTOP_SHELF_MARGIN)
        return 0;
    right_limit = (int64_t)layout->width - STARSTRUCK_DESKTOP_CONTEXT_WIDTH;
    bottom_limit = (int64_t)layout->height - STARSTRUCK_DESKTOP_SHELF_HEIGHT -
        STARSTRUCK_DESKTOP_SHELF_MARGIN - height;
    if (x > right_limit)
        x = (int32_t)right_limit;
    if (y > bottom_limit)
        y = (int32_t)bottom_limit;
    if (x < 0)
        x = 0;
    if (y < 0)
        y = 0;
    layout->context_menu.x = x;
    layout->context_menu.y = y;
    layout->context_menu.width = STARSTRUCK_DESKTOP_CONTEXT_WIDTH;
    layout->context_menu.height = height;
    for (i = 0U; i < STARSTRUCK_DESKTOP_CONTEXT_ITEMS; ++i) {
        layout->context_items[i].x = x + (int32_t)STARSTRUCK_DESKTOP_CONTEXT_PAD;
        layout->context_items[i].y = y + (int32_t)STARSTRUCK_DESKTOP_CONTEXT_PAD +
            (int32_t)(i * STARSTRUCK_DESKTOP_CONTEXT_ROW);
        layout->context_items[i].width = STARSTRUCK_DESKTOP_CONTEXT_WIDTH -
            STARSTRUCK_DESKTOP_CONTEXT_PAD * 2U;
        layout->context_items[i].height = STARSTRUCK_DESKTOP_CONTEXT_ROW;
    }
    layout->context_menu_open = 1U;
    return 1;
}

void starstruck_desktop_layout_close_context_menu(
    struct starstruck_desktop_layout *layout)
{
    if (layout != 0)
        layout->context_menu_open = 0U;
}
