#include "terminal.h"

static void clear_line(struct starstruck_tty *tty)
{
    size_t i;
    for (i = 0U; i < STARSTRUCK_TTY_LINE_CAPACITY; ++i)
        tty->line[i] = '\\0';
    tty->length = 0U;
}

void starstruck_tty_init(struct starstruck_tty *tty)
{
    if (tty == 0) return;
    clear_line(tty);
    tty->line_ready = 0U;
    tty->dropped_lines = 0U;
}

enum starstruck_tty_feed_result starstruck_tty_feed(
    struct starstruck_tty *tty,
    const struct starstruck_keyboard_event *event)
{
    uint8_t ch;
    if (tty == 0 || event == 0 || !event->pressed || event->extended)
        return STARSTRUCK_TTY_IGNORED;
    if (tty->line_ready) return STARSTRUCK_TTY_IGNORED;
    if ((event->modifiers & STARSTRUCK_KEYBOARD_MOD_CTRL) != 0U &&
        (event->ascii == 'c' || event->ascii == 'C')) {
        clear_line(tty);
        return STARSTRUCK_TTY_CANCELLED;
    }
    ch = event->ascii;
    if (ch == '\\b' || ch == 0x7FU) {
        if (tty->length == 0U) return STARSTRUCK_TTY_IGNORED;
        --tty->length;
        tty->line[tty->length] = '\\0';
        return STARSTRUCK_TTY_CHANGED;
    }
    if (ch == '\\r' || ch == '\\n') {
        tty->line[tty->length] = '\\0';
        tty->line_ready = 1U;
        return STARSTRUCK_TTY_LINE_READY;
    }
    if (ch < 0x20U || ch > 0x7EU) return STARSTRUCK_TTY_IGNORED;
    if (tty->length >= STARSTRUCK_TTY_LINE_CAPACITY - 1U) {
        ++tty->dropped_lines;
        return STARSTRUCK_TTY_IGNORED;
    }
    tty->line[tty->length++] = (char)ch;
    tty->line[tty->length] = '\\0';
    return STARSTRUCK_TTY_CHANGED;
}

int starstruck_tty_read_line(
    struct starstruck_tty *tty,
    char *destination,
    size_t destination_capacity,
    size_t *length_out)
{
    size_t i;
    if (tty == 0 || destination == 0 || length_out == 0 ||
        destination_capacity == 0U || !tty->line_ready ||
        tty->length >= destination_capacity)
        return 0;
    for (i = 0U; i <= tty->length; ++i)
        destination[i] = tty->line[i];
    *length_out = tty->length;
    clear_line(tty);
    tty->line_ready = 0U;
    return 1;
}

size_t starstruck_tty_poll_keyboard(
    struct starstruck_tty *tty,
    struct starstruck_keyboard *keyboard,
    size_t event_budget)
{
    size_t processed = 0U;
    struct starstruck_keyboard_event event;
    if (tty == 0 || keyboard == 0) return 0U;
    if (event_budget > STARSTRUCK_TTY_POLL_BUDGET)
        event_budget = STARSTRUCK_TTY_POLL_BUDGET;
    while (processed < event_budget &&
           starstruck_keyboard_next_event(keyboard, &event)) {
        (void)starstruck_tty_feed(tty, &event);
        ++processed;
    }
    return processed;
}
