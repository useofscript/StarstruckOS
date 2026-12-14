#ifndef STARSTRUCK_X86_64_MOUSE_H
#define STARSTRUCK_X86_64_MOUSE_H

#include <stddef.h>
#include <stdint.h>

/*
 * Implemented in Rust (rust/kernel/src/drivers/ps2_mouse.rs). This header is
 * the C ABI; the asserts below must match the Rust layout asserts.
 */

#define STARSTRUCK_MOUSE_PACKET_SIZE 3U
#define STARSTRUCK_MOUSE_BUTTON_LEFT 0x01U
#define STARSTRUCK_MOUSE_BUTTON_RIGHT 0x02U
#define STARSTRUCK_MOUSE_BUTTON_MIDDLE 0x04U

struct starstruck_mouse_event {
    int16_t delta_x;
    int16_t delta_y;
    uint8_t buttons;
    uint8_t changed_buttons;
};

struct starstruck_ps2_mouse {
    uint8_t packet[STARSTRUCK_MOUSE_PACKET_SIZE];
    uint8_t packet_length;
    uint8_t buttons;
    uint32_t dropped_packets;
};

_Static_assert(sizeof(struct starstruck_mouse_event) == 6U,
               "mouse event layout must match Rust");
_Static_assert(offsetof(struct starstruck_mouse_event, buttons) == 4U,
               "mouse event layout must match Rust");
_Static_assert(sizeof(struct starstruck_ps2_mouse) == 12U,
               "mouse decoder layout must match Rust");
_Static_assert(offsetof(struct starstruck_ps2_mouse, dropped_packets) == 8U,
               "mouse decoder layout must match Rust");

/* Feed one standard three-byte PS/2 packet byte; returns 1 for a valid event. */
int starstruck_mouse_feed(
    struct starstruck_ps2_mouse *mouse,
    uint8_t value,
    struct starstruck_mouse_event *event_out);

void starstruck_mouse_init(struct starstruck_ps2_mouse *mouse);

#endif
