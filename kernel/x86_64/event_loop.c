#include "event_loop.h"

void starstruck_event_loop_init(
    struct starstruck_event_loop *loop,
    struct starstruck_keyboard *keyboard,
    struct starstruck_tty *terminal)
{
    if (loop == 0) return;
    loop->keyboard = keyboard;
    loop->terminal = terminal;
    loop->dispatched_lines = 0U;
}

size_t starstruck_event_loop_step(
    struct starstruck_event_loop *loop,
    size_t event_budget,
    starstruck_command_handler handler,
    void *context)
{
    char line[STARSTRUCK_TTY_LINE_CAPACITY];
    size_t length = 0U;
    size_t processed;

    if (loop == 0 || loop->keyboard == 0 || loop->terminal == 0)
        return 0U;

    if (event_budget > STARSTRUCK_EVENT_LOOP_MAX_EVENTS)
        event_budget = STARSTRUCK_EVENT_LOOP_MAX_EVENTS;

    processed = starstruck_tty_poll_keyboard(
        loop->terminal, loop->keyboard, event_budget);

    if (handler != 0 &&
        starstruck_tty_read_line(
            loop->terminal, line, sizeof(line), &length)) {
        handler(context, line, length);
        ++loop->dispatched_lines;
    }

    return processed;
}
