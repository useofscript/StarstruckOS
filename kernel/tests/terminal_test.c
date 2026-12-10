#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include "terminal.h"

static struct starstruck_keyboard_event key(uint8_t ascii, uint8_t pressed, uint8_t mods)
{
    struct starstruck_keyboard_event e = {0U, 0U, pressed, ascii, mods};
    return e;
}
static void feed(struct starstruck_tty *tty, uint8_t ch)
{
    struct starstruck_keyboard_event e = key(ch, 1U, 0U);
    (void)starstruck_tty_feed(tty, &e);
}
int main(void)
{
    struct starstruck_tty tty;
    struct starstruck_keyboard keyboard;
    struct starstruck_keyboard_event e;
    char output[STARSTRUCK_TTY_LINE_CAPACITY];
    size_t length;
    size_t processed;
    unsigned int i;

    starstruck_tty_init(&tty);
    feed(&tty, 'h'); feed(&tty, 'i'); feed(&tty, '\\b'); feed(&tty, 'e'); feed(&tty, '\\n');
    assert(tty.line_ready && tty.length == 2U);
    assert(starstruck_tty_read_line(&tty, output, sizeof(output), &length));
    assert(length == 2U && output[0] == 'h' && output[1] == 'e' && output[2] == '\\0');
    assert(!tty.line_ready && tty.length == 0U);

    feed(&tty, 'x');
    e = key('c', 1U, STARSTRUCK_KEYBOARD_MOD_CTRL);
    assert(starstruck_tty_feed(&tty, &e) == STARSTRUCK_TTY_CANCELLED);
    assert(tty.length == 0U && !tty.line_ready);

    e = key('a', 0U, 0U);
    assert(starstruck_tty_feed(&tty, &e) == STARSTRUCK_TTY_IGNORED);
    e = key('z', 1U, 0U); e.extended = 1U;
    assert(starstruck_tty_feed(&tty, &e) == STARSTRUCK_TTY_IGNORED);

    starstruck_tty_init(&tty);
    for (i = 0U; i < STARSTRUCK_TTY_LINE_CAPACITY - 1U; ++i) feed(&tty, 'a');
    assert(tty.length == STARSTRUCK_TTY_LINE_CAPACITY - 1U);
    feed(&tty, 'b');
    assert(tty.length == STARSTRUCK_TTY_LINE_CAPACITY - 1U && tty.dropped_lines == 1U);
    feed(&tty, '\\r');
    assert(!starstruck_tty_read_line(&tty, output, 2U, &length));
    assert(starstruck_tty_read_line(&tty, output, sizeof(output), &length));
    assert(length == STARSTRUCK_TTY_LINE_CAPACITY - 1U);

    starstruck_keyboard_init(&keyboard);
    starstruck_tty_init(&tty);
    assert(starstruck_keyboard_enqueue(&keyboard, 0x23U));
    assert(starstruck_keyboard_enqueue(&keyboard, 0x17U));
    assert(starstruck_keyboard_enqueue(&keyboard, 0x1CU));
    processed = starstruck_tty_poll_keyboard(&tty, &keyboard, 1000U);
    assert(processed == 3U && tty.line_ready);
    assert(starstruck_tty_read_line(&tty, output, sizeof(output), &length));
    assert(length == 2U && output[0] == 'h' && output[1] == 'i');
    assert(starstruck_tty_poll_keyboard(0, &keyboard, 5U) == 0U);
    puts("x86-64 terminal line discipline tests passed");
    return 0;
}
