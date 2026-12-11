#ifndef STARSTRUCK_X86_64_TERMINAL_H
#define STARSTRUCK_X86_64_TERMINAL_H

#include <stddef.h>
#include <stdint.h>
#include "keyboard.h"

#define STARSTRUCK_TTY_LINE_CAPACITY 256U
#define STARSTRUCK_TTY_POLL_BUDGET 32U

enum starstruck_tty_feed_result {
    STARSTRUCK_TTY_IGNORED = 0,
    STARSTRUCK_TTY_CHANGED = 1,
    STARSTRUCK_TTY_LINE_READY = 2,
    STARSTRUCK_TTY_CANCELLED = 3
};

struct starstruck_tty {
    char line[STARSTRUCK_TTY_LINE_CAPACITY];
    size_t length;
    uint8_t line_ready;
    uint64_t dropped_lines;
};

void starstruck_tty_init(struct starstruck_tty *tty);
enum starstruck_tty_feed_result starstruck_tty_feed(
    struct starstruck_tty *tty,
    const struct starstruck_keyboard_event *event);
int starstruck_tty_read_line(
    struct starstruck_tty *tty,
    char *destination,
    size_t destination_capacity,
    size_t *length_out);
size_t starstruck_tty_poll_keyboard(
    struct starstruck_tty *tty,
    struct starstruck_keyboard *keyboard,
    size_t event_budget);

#endif
