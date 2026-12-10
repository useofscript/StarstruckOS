#include "mouse.h"

void starstruck_mouse_init(struct starstruck_ps2_mouse *mouse)
{
    if (mouse == 0)
        return;
    mouse->packet[0] = 0U;
    mouse->packet[1] = 0U;
    mouse->packet[2] = 0U;
    mouse->packet_length = 0U;
    mouse->buttons = 0U;
    mouse->dropped_packets = 0U;
}

int starstruck_mouse_feed(
    struct starstruck_ps2_mouse *mouse,
    uint8_t value,
    struct starstruck_mouse_event *event_out)
{
    uint8_t flags;
    uint8_t buttons;
    uint8_t changed;
    int16_t delta_x;
    int16_t delta_y;

    if (mouse == 0 || event_out == 0)
        return 0;

    if (mouse->packet_length == 0U) {
        /* Bit 3 is always set in the first byte; use it to regain alignment. */
        if ((value & 0x08U) == 0U)
            return 0;
        mouse->packet[0] = value;
        mouse->packet_length = 1U;
        return 0;
    }

    mouse->packet[mouse->packet_length] = value;
    ++mouse->packet_length;
    if (mouse->packet_length < STARSTRUCK_MOUSE_PACKET_SIZE)
        return 0;

    mouse->packet_length = 0U;
    flags = mouse->packet[0];

    /* X/Y overflow makes the displacement untrustworthy; discard the packet. */
    if ((flags & 0xC0U) != 0U) {
        ++mouse->dropped_packets;
        return 0;
    }

    delta_x = (int16_t)(int8_t)mouse->packet[1];
    delta_y = (int16_t)-(int16_t)(int8_t)mouse->packet[2];
    buttons = (uint8_t)(flags & 0x07U);
    changed = (uint8_t)(buttons ^ mouse->buttons);

    if (delta_x == 0 && delta_y == 0 && changed == 0U)
        return 0;

    mouse->buttons = buttons;
    event_out->delta_x = delta_x;
    event_out->delta_y = delta_y;
    event_out->buttons = buttons;
    event_out->changed_buttons = changed;
    return 1;
}
