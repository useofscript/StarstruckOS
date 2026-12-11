#ifndef STARSTRUCK_X86_64_DESKTOP_LAYOUT_H
#define STARSTRUCK_X86_64_DESKTOP_LAYOUT_H

#include <stdint.h>

#define STARSTRUCK_DESKTOP_DOCK_SLOTS 5U

enum starstruck_desktop_hit {
    STARSTRUCK_DESKTOP_HIT_NONE = 0,
    STARSTRUCK_DESKTOP_HIT_DOCK_0,
    STARSTRUCK_DESKTOP_HIT_DOCK_1,
    STARSTRUCK_DESKTOP_HIT_DOCK_2,
    STARSTRUCK_DESKTOP_HIT_DOCK_3,
    STARSTRUCK_DESKTOP_HIT_DOCK_4,
    STARSTRUCK_DESKTOP_HIT_WINDOW_CLOSE,
    STARSTRUCK_DESKTOP_HIT_WINDOW_MINIMIZE,
    STARSTRUCK_DESKTOP_HIT_WINDOW_MAXIMIZE,
    STARSTRUCK_DESKTOP_HIT_WINDOW_TITLEBAR,
    STARSTRUCK_DESKTOP_HIT_WINDOW_BODY
};

struct starstruck_desktop_rect {
    int32_t x;
    int32_t y;
    uint32_t width;
    uint32_t height;
};

struct starstruck_desktop_layout {
    uint32_t width;
    uint32_t height;
    uint8_t has_shelf;
    uint8_t has_window;
    struct starstruck_desktop_rect shelf;
    struct starstruck_desktop_rect dock[STARSTRUCK_DESKTOP_DOCK_SLOTS];
    struct starstruck_desktop_rect window;
    struct starstruck_desktop_rect controls[3];
    struct starstruck_desktop_rect titlebar;
};

int starstruck_desktop_layout_init(
    struct starstruck_desktop_layout *layout,
    uint32_t width,
    uint32_t height);

int starstruck_desktop_layout_set_window(
    struct starstruck_desktop_layout *layout,
    int32_t x,
    int32_t y,
    uint32_t width,
    uint32_t height);
void starstruck_desktop_layout_hide_window(
    struct starstruck_desktop_layout *layout);

enum starstruck_desktop_hit starstruck_desktop_hit_test(
    const struct starstruck_desktop_layout *layout,
    int32_t x,
    int32_t y);

#endif
