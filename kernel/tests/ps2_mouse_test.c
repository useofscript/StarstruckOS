#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "ps2_mouse.h"

struct mock_ps2 {
    uint8_t config;
    uint8_t data[16];
    uint8_t head;
    uint8_t tail;
    uint8_t awaiting_aux;
    uint8_t fail_port_test;
    uint8_t mouse_id;
    uint8_t commands[16];
    uint8_t command_count;
    uint8_t aux_bytes[8];
    uint8_t aux_count;
};

static void enqueue(struct mock_ps2 *mock, uint8_t value)
{
    assert(mock->tail < sizeof(mock->data));
    mock->data[mock->tail++] = value;
}

static int read_status(void *context, uint8_t *value)
{
    struct mock_ps2 *mock = context;
    *value = mock->head < mock->tail ? 0x01U : 0x00U;
    return 1;
}

static int read_data(void *context, uint8_t *value)
{
    struct mock_ps2 *mock = context;
    if (mock->head >= mock->tail)
        return 0;
    *value = mock->data[mock->head++];
    return 1;
}

static int write_command(void *context, uint8_t value)
{
    struct mock_ps2 *mock = context;
    if (mock->command_count < sizeof(mock->commands))
        mock->commands[mock->command_count++] = value;
    if (value == 0x20U)
        enqueue(mock, mock->config);
    else if (value == 0xA9U)
        enqueue(mock, mock->fail_port_test ? 0x01U : 0x00U);
    else if (value == 0xD4U)
        mock->awaiting_aux = 1U;
    return 1;
}

static int write_data(void *context, uint8_t value)
{
    struct mock_ps2 *mock = context;
    if (mock->awaiting_aux != 0U) {
        mock->awaiting_aux = 0U;
        if (mock->aux_count < sizeof(mock->aux_bytes))
            mock->aux_bytes[mock->aux_count++] = value;
        enqueue(mock, STARSTRUCK_PS2_ACK);
        if (value == 0xF2U)
            enqueue(mock, mock->mouse_id);
    } else {
        mock->config = value;
    }
    return 1;
}

static struct starstruck_ps2_io make_io(struct mock_ps2 *mock)
{
    struct starstruck_ps2_io io = {
        mock, read_status, read_data, write_command, write_data
    };
    return io;
}

int main(void)
{
    struct mock_ps2 mock;
    struct starstruck_ps2_mouse_controller mouse;
    struct starstruck_ps2_io io;

    memset(&mock, 0, sizeof(mock));
    mock.config = 0x61U;
    mock.mouse_id = 0x00U;
    io = make_io(&mock);

    assert(starstruck_ps2_initialize_mouse(&io, &mouse));
    assert(mouse.initialized == 1U);
    assert(mouse.device_id == 0x00U);
    assert((mouse.configuration & 0x22U) == 0U);
    assert((mock.config & 0x22U) == 0U);
    assert(mock.aux_count == 3U);
    assert(mock.aux_bytes[0] == 0xF5U);
    assert(mock.aux_bytes[1] == 0xF6U);
    assert(mock.aux_bytes[2] == 0xF2U);
    assert(mock.command_count >= 5U);
    assert(!starstruck_ps2_initialize_mouse(0, &mouse));
    assert(mouse.initialized == 0U);
    assert(mouse.device_id == 0xFFU);

    memset(&mock, 0, sizeof(mock));
    mock.config = 0x61U;
    mock.fail_port_test = 1U;
    io = make_io(&mock);
    assert(!starstruck_ps2_initialize_mouse(&io, &mouse));
    assert(mouse.initialized == 0U);
    assert(mock.commands[mock.command_count - 1U] == 0xA7U);

    memset(&mock, 0, sizeof(mock));
    mock.config = 0x61U;
    mock.mouse_id = 0x03U; /* Wheel format is not yet supported. */
    io = make_io(&mock);
    assert(!starstruck_ps2_initialize_mouse(&io, &mouse));
    assert(mouse.initialized == 0U);
    assert(mock.commands[mock.command_count - 1U] == 0xA7U);

    assert(!starstruck_ps2_initialize_mouse(0, &mouse));
    assert(!starstruck_ps2_initialize_mouse(&io, 0));

    puts("x86-64 PS/2 mouse controller tests passed");
    return 0;
}
