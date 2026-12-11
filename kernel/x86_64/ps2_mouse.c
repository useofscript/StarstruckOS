#include "ps2_mouse.h"

static int valid_io(const struct starstruck_ps2_io *io)
{
    return io != 0 && io->read_status != 0 && io->read_data != 0 &&
           io->write_command != 0 && io->write_data != 0;
}

static int wait_input_empty(const struct starstruck_ps2_io *io)
{
    uint32_t i;
    uint8_t status;

    for (i = 0U; i < STARSTRUCK_PS2_POLL_LIMIT; ++i) {
        if (!io->read_status(io->context, &status))
            return 0;
        if ((status & 0x02U) == 0U)
            return 1;
    }
    return 0;
}

static int wait_output_full(const struct starstruck_ps2_io *io)
{
    uint32_t i;
    uint8_t status;

    for (i = 0U; i < STARSTRUCK_PS2_POLL_LIMIT; ++i) {
        if (!io->read_status(io->context, &status))
            return 0;
        if ((status & 0x01U) != 0U)
            return 1;
    }
    return 0;
}

static int write_controller_command(
    const struct starstruck_ps2_io *io, uint8_t value)
{
    return wait_input_empty(io) && io->write_command(io->context, value);
}

static int write_controller_data(
    const struct starstruck_ps2_io *io, uint8_t value)
{
    return wait_input_empty(io) && io->write_data(io->context, value);
}

static int read_controller_data(
    const struct starstruck_ps2_io *io, uint8_t *value)
{
    return wait_output_full(io) && io->read_data(io->context, value);
}

static int write_aux_byte(
    const struct starstruck_ps2_io *io, uint8_t value)
{
    return write_controller_command(io, 0xD4U) &&
           write_controller_data(io, value);
}

static int mouse_command(
    const struct starstruck_ps2_io *io, uint8_t value)
{
    uint8_t response;
    unsigned int attempt;

    for (attempt = 0U; attempt < 3U; ++attempt) {
        if (!write_aux_byte(io, value) ||
            !read_controller_data(io, &response))
            return 0;
        if (response == STARSTRUCK_PS2_ACK)
            return 1;
        if (response != STARSTRUCK_PS2_RESEND)
            return 0;
    }
    return 0;
}

static void disable_auxiliary_port(const struct starstruck_ps2_io *io)
{
    (void)write_controller_command(io, 0xA7U);
}

int starstruck_ps2_initialize_mouse(
    const struct starstruck_ps2_io *io,
    struct starstruck_ps2_mouse_controller *mouse)
{
    uint8_t configuration;
    uint8_t response;

    if (!valid_io(io) || mouse == 0)
        return 0;

    mouse->initialized = 0U;
    mouse->device_id = 0xFFU;

    /* Start from a quiescent auxiliary port and enable it without IRQ delivery. */
    if (!write_controller_command(io, 0xA7U) ||
        !write_controller_command(io, 0xA8U) ||
        !write_controller_command(io, 0x20U) ||
        !read_controller_data(io, &configuration))
        goto fail;

    /* IRQ12 off, second-port clock enabled; preserve unrelated config bits. */
    configuration = (uint8_t)((configuration & (uint8_t)~0x22U));
    if (!write_controller_command(io, 0x60U) ||
        !write_controller_data(io, configuration) ||
        !write_controller_command(io, 0xA9U) ||
        !read_controller_data(io, &response) ||
        response != 0x00U)
        goto fail;

    /* Defaults + identify; scanning remains disabled (F5). */
    if (!mouse_command(io, 0xF5U) ||
        !mouse_command(io, 0xF6U) ||
        !mouse_command(io, 0xF2U) ||
        !read_controller_data(io, &response))
        goto fail;

    /* This decoder currently implements only the standard three-byte format. */
    if (response != 0x00U)
        goto fail;

    mouse->configuration = configuration;
    mouse->device_id = response;
    mouse->initialized = 1U;
    return 1;

fail:
    disable_auxiliary_port(io);
    return 0;
}

int starstruck_ps2_mouse_enable_scanning(
    const struct starstruck_ps2_io *io,
    const struct starstruck_ps2_mouse_controller *mouse)
{
    if (!valid_io(io) || mouse == 0 || mouse->initialized == 0U)
        return 0;
    return mouse_command(io, 0xF4U);
}
