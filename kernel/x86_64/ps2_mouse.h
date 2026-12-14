#ifndef STARSTRUCK_X86_64_PS2_MOUSE_H
#define STARSTRUCK_X86_64_PS2_MOUSE_H

#include <stdint.h>
#include "ps2.h"

struct starstruck_ps2_mouse_controller {
    uint8_t configuration;
    uint8_t device_id;
    uint8_t initialized;
};

_Static_assert(sizeof(struct starstruck_ps2_mouse_controller) == 3U,
               "PS/2 mouse controller layout must match the Rust driver");

/*
 * Implemented in Rust (rust/kernel/src/drivers/ps2_controller.rs).
 * Probe and configure the auxiliary PS/2 port for a standard three-byte mouse.
 * Mouse scanning and IRQ12 remain disabled on return.
 */
int starstruck_ps2_initialize_mouse(
    const struct starstruck_ps2_io *io,
    struct starstruck_ps2_mouse_controller *mouse);
int starstruck_ps2_mouse_enable_scanning(
    const struct starstruck_ps2_io *io,
    const struct starstruck_ps2_mouse_controller *mouse);

#endif
