#include <assert.h>
#include <stdint.h>
#include <stdio.h>

#include "mouse.h"

static int packet(
    struct starstruck_ps2_mouse *mouse,
    uint8_t flags,
    uint8_t x,
    uint8_t y,
    struct starstruck_mouse_event *event)
{
    int result = starstruck_mouse_feed(mouse, flags, event);
    assert(result == 0);
    result = starstruck_mouse_feed(mouse, x, event);
    assert(result == 0);
    return starstruck_mouse_feed(mouse, y, event);
}

int main(void)
{
    struct starstruck_ps2_mouse mouse;
    struct starstruck_mouse_event event;

    starstruck_mouse_init(&mouse);

    /* Ignore unsynchronized bytes, then decode positive movement. */
    assert(!starstruck_mouse_feed(&mouse, 0x01U, &event));
    assert(!starstruck_mouse_feed(&mouse, 0x08U, &event));
    assert(!starstruck_mouse_feed(&mouse, 0x05U, &event));
    assert(packet(&mouse, 0x0DU, 12U, 7U, &event));
    assert(event.delta_x == 12 && event.delta_y == -7);
    assert(event.buttons == STARSTRUCK_MOUSE_BUTTON_LEFT);
    assert(event.changed_buttons == STARSTRUCK_MOUSE_BUTTON_LEFT);

    /* Sign bits are represented by the signed movement bytes. */
    assert(packet(&mouse, 0x38U, 0xFBU, 0xFEU, &event));
    assert(event.delta_x == -5 && event.delta_y == 2);
    assert(event.buttons == STARSTRUCK_MOUSE_BUTTON_LEFT);
    assert(event.changed_buttons == 0U);

    /* Button transitions are reported even without pointer movement. */
    assert(packet(&mouse, 0x0AU, 0U, 0U, &event));
    assert(event.delta_x == 0 && event.delta_y == 0);
    assert(event.buttons == STARSTRUCK_MOUSE_BUTTON_RIGHT);
    assert(event.changed_buttons ==
           (STARSTRUCK_MOUSE_BUTTON_LEFT | STARSTRUCK_MOUSE_BUTTON_RIGHT));

    /* Overflow packets are discarded and do not change button state. */
    assert(!packet(&mouse, 0xC9U, 100U, 100U, &event));
    assert(mouse.dropped_packets == 1U);
    assert(mouse.buttons == STARSTRUCK_MOUSE_BUTTON_RIGHT);

    /* A no-op packet produces no event. */
    assert(!packet(&mouse, 0x08U, 0U, 0U, &event));

    /* A new synchronization byte after a partial packet restarts framing. */
    assert(!starstruck_mouse_feed(&mouse, 0x08U, &event));
    assert(!starstruck_mouse_feed(&mouse, 0x09U, &event));
    assert(!starstruck_mouse_feed(&mouse, 0x08U, &event));
    assert(!starstruck_mouse_feed(&mouse, 0U, &event));
    assert(packet(&mouse, 0x08U, 1U, 0U, &event));
    assert(event.delta_x == 1);

    assert(!starstruck_mouse_feed(&mouse, 0x08U, 0));
    starstruck_mouse_init(0);
    puts("x86-64 PS/2 mouse packet decoder tests passed");
    return 0;
}
