#ifndef STARSTRUCK_X86_64_PS2_H
#define STARSTRUCK_X86_64_PS2_H
#include <stdint.h>
#define STARSTRUCK_PS2_POLL_LIMIT 100000U
#define STARSTRUCK_PS2_ACK 0xFAU
#define STARSTRUCK_PS2_RESEND 0xFEU
struct starstruck_ps2_io {
 void *context;
 int (*read_status)(void *, uint8_t *);
 int (*read_data)(void *, uint8_t *);
 int (*write_command)(void *, uint8_t);
 int (*write_data)(void *, uint8_t);
};
struct starstruck_ps2_controller { uint8_t configuration; uint8_t initialized; };
int starstruck_ps2_wait_input_empty(const struct starstruck_ps2_io *);
int starstruck_ps2_wait_output_full(const struct starstruck_ps2_io *);
int starstruck_ps2_keyboard_command(const struct starstruck_ps2_io *, uint8_t);
int starstruck_ps2_initialize_keyboard(const struct starstruck_ps2_io *, struct starstruck_ps2_controller *);
int starstruck_ps2_set_device_irqs(
    const struct starstruck_ps2_io *,
    struct starstruck_ps2_controller *,
    int keyboard_enabled,
    int mouse_enabled);
#endif
