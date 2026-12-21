#include "event_loop.h"

int starstruck_event_loop_is_task_manager_key(
    const struct starstruck_keyboard_event *event)
{
    const uint8_t want = STARSTRUCK_KEYBOARD_MOD_CTRL | STARSTRUCK_KEYBOARD_MOD_SHIFT;
    /* Ctrl+Shift+Esc (Esc is set-1 scancode 0x01), pressed or released. */
    return event != 0 && event->extended == 0U && event->scancode == 0x01U &&
        (event->modifiers & want) == want;
}

int starstruck_event_loop_is_alt_tab(
    const struct starstruck_keyboard_event *event)
{
    /* Alt+Tab (Tab is set-1 scancode 0x0F), without Ctrl. */
    return event != 0 && event->extended == 0U && event->scancode == 0x0FU &&
        (event->modifiers & STARSTRUCK_KEYBOARD_MOD_ALT) != 0U &&
        (event->modifiers & STARSTRUCK_KEYBOARD_MOD_CTRL) == 0U;
}

int starstruck_event_loop_is_start_key(
    const struct starstruck_keyboard_event *event)
{
    /* Left or right Windows key (E0 5B / E0 5C), pressed or released. */
    return event != 0 && event->extended != 0U &&
        (event->scancode == 0x5BU || event->scancode == 0x5CU);
}

int starstruck_event_loop_is_alt_f4(
    const struct starstruck_keyboard_event *event)
{
    /* Alt+F4 (F4 is set-1 scancode 0x3E), without Ctrl. */
    return event != 0 && event->extended == 0U && event->scancode == 0x3EU &&
        (event->modifiers & STARSTRUCK_KEYBOARD_MOD_ALT) != 0U &&
        (event->modifiers & STARSTRUCK_KEYBOARD_MOD_CTRL) == 0U;
}

int starstruck_event_loop_is_system_shortcut(
    const struct starstruck_keyboard_event *event)
{
    return starstruck_event_loop_is_task_manager_key(event) ||
        starstruck_event_loop_is_alt_tab(event) ||
        starstruck_event_loop_is_start_key(event) ||
        starstruck_event_loop_is_alt_f4(event);
}

void starstruck_event_loop_init(
    struct starstruck_event_loop *loop,
    struct starstruck_keyboard *keyboard,
    struct starstruck_tty *terminal)
{
    if (loop == 0) return;
    loop->keyboard = keyboard;
    loop->terminal = terminal;
    loop->pointer_queue = 0;
    loop->pointer_state = 0;
    loop->pointer_handler = 0;
    loop->pointer_context = 0;
    loop->keyboard_handler = 0;
    loop->keyboard_context = 0;
    loop->terminal_focused = 1U;
    loop->terminal_keys = 0U;
    loop->dispatched_lines = 0U;
}

int starstruck_event_loop_attach_pointer(
    struct starstruck_event_loop *loop,
    struct starstruck_pointer_queue *queue,
    struct starstruck_pointer_state *state)
{
    if (loop == 0 || (queue == 0) != (state == 0))
        return 0;
    loop->pointer_queue = queue;
    loop->pointer_state = state;
    return 1;
}

int starstruck_event_loop_set_keyboard_handler(
    struct starstruck_event_loop *loop,
    starstruck_keyboard_event_handler handler,
    void *context)
{
    if (loop == 0)
        return 0;
    loop->keyboard_handler = handler;
    loop->keyboard_context = context;
    return 1;
}

int starstruck_event_loop_set_terminal_focus(
    struct starstruck_event_loop *loop,
    int focused)
{
    uint8_t next;
    if (loop == 0 || loop->keyboard == 0 || loop->terminal == 0)
        return 0;
    next = (uint8_t)(focused != 0);
    if (next == 0U && loop->terminal_focused != 0U)
        starstruck_tty_init(loop->terminal);
    loop->terminal_focused = next;
    return 1;
}

int starstruck_event_loop_set_pointer_handler(
    struct starstruck_event_loop *loop,
    starstruck_pointer_event_handler handler,
    void *context)
{
    if (loop == 0)
        return 0;
    loop->pointer_handler = handler;
    loop->pointer_context = context;
    return 1;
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

    processed = 0U;
    loop->terminal_keys = 0U;
    if (loop->terminal_focused != 0U) {
        /*
         * Keys go to the terminal, except system shortcuts such as
         * Ctrl+Shift+Esc (Task Manager), which always reach the desktop.
         */
        struct starstruck_keyboard_event event;
        if (event_budget > STARSTRUCK_TTY_POLL_BUDGET)
            event_budget = STARSTRUCK_TTY_POLL_BUDGET;
        while (processed < event_budget &&
               starstruck_keyboard_next_event(loop->keyboard, &event)) {
            if (starstruck_event_loop_is_system_shortcut(&event)) {
                if (loop->keyboard_handler != 0)
                    loop->keyboard_handler(loop->keyboard_context, &event);
            } else {
                (void)starstruck_tty_feed(loop->terminal, &event);
                ++loop->terminal_keys;
            }
            ++processed;
        }
    } else {
        struct starstruck_keyboard_event event;
        while (processed < event_budget &&
               starstruck_keyboard_next_event(loop->keyboard, &event)) {
            if (loop->keyboard_handler != 0)
                loop->keyboard_handler(loop->keyboard_context, &event);
            ++processed;
        }
    }

    while (processed < event_budget &&
           loop->pointer_queue != 0 && loop->pointer_state != 0) {
        struct starstruck_mouse_event pointer_event;
        if (!starstruck_pointer_queue_pop(
                loop->pointer_queue, &pointer_event))
            break;
        if (starstruck_pointer_state_apply(
                loop->pointer_state, &pointer_event) &&
            loop->pointer_handler != 0) {
            loop->pointer_handler(
                loop->pointer_context, &pointer_event, loop->pointer_state);
        }
        ++processed;
    }

    if (loop->terminal_focused != 0U && handler != 0 &&
        starstruck_tty_read_line(
            loop->terminal, line, sizeof(line), &length)) {
        handler(context, line, length);
        ++loop->dispatched_lines;
    }

    return processed;
}
