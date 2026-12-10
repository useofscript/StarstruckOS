#include <assert.h>
#include <stdint.h>
#include <stdio.h>

#include "desktop_layout.h"

int main(void)
{
    struct starstruck_desktop_layout layout;

    assert(starstruck_desktop_layout_init(&layout, 1280U, 800U));
    assert(layout.has_shelf == 1U && layout.has_window == 1U);
    assert(starstruck_desktop_hit_test(&layout, 640, 730) ==
           STARSTRUCK_DESKTOP_HIT_DOCK_2);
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

    /* Window is visually above the shelf at compact preview dimensions. */
    assert(starstruck_desktop_layout_init(&layout, 640U, 400U));
    assert(starstruck_desktop_hit_test(&layout, 208, 330) ==
           STARSTRUCK_DESKTOP_HIT_WINDOW_BODY);

    assert(starstruck_desktop_layout_init(&layout, 320U, 200U));
    assert(layout.has_shelf == 1U && layout.has_window == 0U);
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
