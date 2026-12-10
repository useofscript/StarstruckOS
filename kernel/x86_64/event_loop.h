#ifndef STARSTRUCK_X86_64_EVENT_LOOP_H
#define STARSTRUCK_X86_64_EVENT_LOOP_H

#include <stddef.h>
#include <stdint.h>
#include "keyboard.h"
#include "terminal.h"

#define STARSTRUCK_EVENT_LOOP_MAX_EVENTS 32U

typedef void (*starstruck_command_handler)(
    void *context, const char *line, size_t length);

struct starstruck_event_loop {
    struct starstruck_keyboard *keyboard;
    struct starstruck_tty *terminal;
    uint64_t dispatched_lines;
};

void starstruck_event_loop_init(
    struct starstruck_event_loop *loop,
    struct starstruck_keyboard *keyboard,
    struct starstruck_tty *terminal);

/*
 * Perform one non-blocking foreground pass. At most 32 keyboard events are
 * consumed and at most one completed line is dispatched per call.
 */
size_t starstruck_event_loop_step(
    struct starstruck_event_loop *loop,
    size_t event_budget,
    starstruck_command_handler handler,
    void *context);

#endif
