#ifndef STARSTRUCK_X86_64_PS2_H
#define STARSTRUCK_X86_64_PS2_H
#include <stddef.h>
#include <stdint.h>

/*
 * The i8042 controller logic is implemented in Rust
 * (rust/kernel/src/drivers/ps2_controller.rs), which exports these functions
 * under the same names. This header is the C ABI. Port I/O goes through the
 * callbacks in struct starstruck_ps2_io; a callback returns nonzero on success.
 */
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
_Static_assert(sizeof(struct starstruck_ps2_controller) == 2U,
               "PS/2 controller layout must match the Rust driver");
_Static_assert(sizeof(struct starstruck_ps2_io) == 5U * sizeof(void *),
               "PS/2 I/O table layout must match the Rust driver");
_Static_assert(offsetof(struct starstruck_ps2_io, write_data) == 4U * sizeof(void *),
               "PS/2 I/O table layout must match the Rust driver");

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
