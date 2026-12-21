#ifndef STARSTRUCK_DESKTOP_APPS_H
#define STARSTRUCK_DESKTOP_APPS_H

#include <stdint.h>
#include "desktop_layout.h"

/*
 * The desktop's apps by id (1-8, as in desktop_manager.h): the name the
 * taskbar and start menu show, and the start menu's short line under it.
 * In a header so the renderer and the layout share one list without
 * linking each other.
 */
#define STARSTRUCK_DESKTOP_APPS 8U

static inline const char *starstruck_desktop_app_title(uint32_t app)
{
    static const char *const titles[STARSTRUCK_DESKTOP_APPS] = {
        "Files", "Browser", "Terminal", "App Store",
        "Settings", "Task Manager", "Calculator", "Notepad"
    };
    return app >= 1U && app <= STARSTRUCK_DESKTOP_APPS ? titles[app - 1U] : "";
}

static inline const char *starstruck_desktop_app_note(uint32_t app)
{
    static const char *const notes[STARSTRUCK_DESKTOP_APPS] = {
        "Browse your files", "Open web pages", "Run commands",
        "Get more apps", "Change how your PC works", "See running apps",
        "Do sums", "Write a quick note"
    };
    return app >= 1U && app <= STARSTRUCK_DESKTOP_APPS ? notes[app - 1U] : "";
}

/*
 * The Welcome window's app button `index` (0-3: Files, Browser, Terminal,
 * App Store) for a window at `window`, in screen pixels: icon and name
 * side by side, 6 px apart. Returns 0 when the window is too small.
 */
static inline int starstruck_desktop_welcome_link(
    const struct starstruck_desktop_rect *window, uint32_t index,
    struct starstruck_desktop_rect *out)
{
    static const uint32_t widths[STARSTRUCK_DESKTOP_WELCOME_LINKS] = {
        62U, 80U, 84U, 72U
    };
    int32_t x;
    uint32_t i;
    if (window == 0 || out == 0 || index >= STARSTRUCK_DESKTOP_WELCOME_LINKS ||
        window->width < STARSTRUCK_DESKTOP_WELCOME_MIN_WIDTH ||
        window->height < STARSTRUCK_DESKTOP_WELCOME_MIN_HEIGHT)
        return 0;
    x = window->x + 20;
    for (i = 0U; i < index; ++i)
        x += (int32_t)widths[i] + 6;
    out->x = x;
    out->y = window->y + 98;
    out->width = widths[index];
    out->height = 32U;
    return 1;
}

#endif
