#ifndef STARSTRUCK_X86_64_MOUSE_H
#define STARSTRUCK_X86_64_MOUSE_H

#include <stdint.h>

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

/* Feed one standard three-byte PS/2 packet byte; returns 1 for a valid event. */
int starstruck_mouse_feed(
    struct starstruck_ps2_mouse *mouse,
    uint8_t value,
    struct starstruck_mouse_event *event_out);

void starstruck_mouse_init(struct starstruck_ps2_mouse *mouse);

#endif
