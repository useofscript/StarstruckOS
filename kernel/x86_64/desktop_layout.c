#include "desktop_layout.h"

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

int starstruck_desktop_layout_init(
    struct starstruck_desktop_layout *layout,
    uint32_t width,
    uint32_t height)
{
    uint32_t i;
    uint32_t dock_width = 40U;
    uint32_t dock_gap = 16U;
    uint32_t dock_total = dock_width * 5U + dock_gap * 4U;
    uint32_t dock_start;
    uint32_t shelf_width;

    if (layout == 0 || width < 80U || height < 80U ||
        width > 0x7FFFFFFFU || height > 0x7FFFFFFFU)
        return 0;

    layout->width = width;
    layout->height = height;
    layout->has_shelf = 0U;
    layout->has_window = 0U;
    layout->shelf = (struct starstruck_desktop_rect){0};
    layout->window = (struct starstruck_desktop_rect){0};
    layout->titlebar = (struct starstruck_desktop_rect){0};
    for (i = 0U; i < STARSTRUCK_DESKTOP_DOCK_SLOTS; ++i)
        layout->dock[i] = (struct starstruck_desktop_rect){0};
    for (i = 0U; i < 3U; ++i)
        layout->controls[i] = (struct starstruck_desktop_rect){0};

    if (width >= 320U && height >= 160U) {
        shelf_width = 328U;
        if (shelf_width > width - 24U)
            shelf_width = width - 24U;
        layout->shelf.x = (int32_t)((width - shelf_width) / 2U);
        layout->shelf.y = (int32_t)(height - 100U);
        layout->shelf.width = shelf_width;
        layout->shelf.height = 64U;
        layout->has_shelf = 1U;

        dock_start = (width - dock_total) / 2U;
        for (i = 0U; i < STARSTRUCK_DESKTOP_DOCK_SLOTS; ++i) {
            layout->dock[i].x =
                (int32_t)(dock_start + i * (dock_width + dock_gap));
            layout->dock[i].y = layout->shelf.y + 10;
            layout->dock[i].width = dock_width;
            layout->dock[i].height = dock_width;
        }
    }

    if (width >= 640U && height >= 400U) {
        int32_t window_x = (int32_t)(width / 2U) - 260;
        int32_t window_y = (int32_t)(height / 2U) - 145;
        int32_t centers[3];

        layout->window.x = window_x;
        layout->window.y = window_y;
        layout->window.width = 520U;
        layout->window.height = 290U;
        layout->titlebar.x = window_x;
        layout->titlebar.y = window_y;
        layout->titlebar.width = 520U;
        layout->titlebar.height = 42U;

        /* Drawn left-to-right as maximize, minimize, close. */
        centers[0] = window_x + 520 - 66;
        centers[1] = window_x + 520 - 44;
        centers[2] = window_x + 520 - 22;
        for (i = 0U; i < 3U; ++i) {
            layout->controls[i].x = centers[i] - 8;
            layout->controls[i].y = window_y + 12;
            layout->controls[i].width = 16U;
            layout->controls[i].height = 16U;
        }
        layout->has_window = 1U;
    }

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
        for (i = 0U; i < STARSTRUCK_DESKTOP_DOCK_SLOTS; ++i) {
            if (contains(&layout->dock[i], x, y))
                return (enum starstruck_desktop_hit)
                    (STARSTRUCK_DESKTOP_HIT_DOCK_0 + i);
        }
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
    int32_t centers[3];
    uint32_t i;

    if (layout == 0 || x < 0 || y < 0 ||
        width < 120U || height < 60U)
        return 0;
    right = (int64_t)x + width;
    bottom = (int64_t)y + height;
    if (right > layout->width || bottom > layout->height)
        return 0;

    layout->window.x = x;
    layout->window.y = y;
    layout->window.width = width;
    layout->window.height = height;
    layout->titlebar.x = x;
    layout->titlebar.y = y;
    layout->titlebar.width = width;
    layout->titlebar.height = height < 42U ? height : 42U;

    centers[0] = x + (int32_t)width - 66;
    centers[1] = x + (int32_t)width - 44;
    centers[2] = x + (int32_t)width - 22;
    for (i = 0U; i < 3U; ++i) {
        layout->controls[i].x = centers[i] - 8;
        layout->controls[i].y = y + 12;
        layout->controls[i].width = 16U;
        layout->controls[i].height = 16U;
    }
    layout->has_window = 1U;
    return 1;
}

void starstruck_desktop_layout_hide_window(
    struct starstruck_desktop_layout *layout)
{
    if (layout != 0)
        layout->has_window = 0U;
}
