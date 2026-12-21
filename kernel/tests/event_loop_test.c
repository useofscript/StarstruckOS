#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include "event_loop.h"

struct capture {
    char line[STARSTRUCK_TTY_LINE_CAPACITY];
    size_t length;
    unsigned int calls;
};

struct keyboard_capture {
    unsigned int calls;
    uint8_t last_ascii;
    uint8_t last_scancode;
};

struct pointer_capture {
    unsigned int calls;
    int32_t x;
    int32_t y;
    uint8_t buttons;
};

static void capture_keyboard(
    void *context,
    const struct starstruck_keyboard_event *event)
{
    struct keyboard_capture *capture = context;
    assert(capture != 0 && event != 0);
    ++capture->calls;
    capture->last_ascii = event->ascii;
    capture->last_scancode = event->scancode;
}

static void capture_pointer(
    void *context,
    const struct starstruck_mouse_event *event,
    const struct starstruck_pointer_state *state)
{
    struct pointer_capture *capture = context;
    assert(capture != 0 && event != 0 && state != 0);
    ++capture->calls;
    capture->x = state->x;
    capture->y = state->y;
    capture->buttons = state->buttons;
}

static void capture_line(void *context, const char *line, size_t length)
{
    struct capture *capture = (struct capture *)context;
    size_t i;
    assert(capture != 0 && line != 0);
    assert(length < sizeof(capture->line));
    for (i = 0U; i < length; ++i) capture->line[i] = line[i];
    capture->line[length] = '\0';
    capture->length = length;
    ++capture->calls;
}

int main(void)
{
    struct starstruck_keyboard keyboard;
    struct starstruck_tty terminal;
    struct starstruck_event_loop loop;
    struct capture capture = {{0}, 0U, 0U};
    struct keyboard_capture keyboard_capture = {0U, 0U, 0U};
    size_t processed;
    unsigned int i;

    starstruck_keyboard_init(&keyboard);
    starstruck_tty_init(&terminal);
    starstruck_event_loop_init(&loop, &keyboard, &terminal);

    /* 'h', 'i', Enter in Set-1 make codes. */
    assert(starstruck_keyboard_enqueue(&keyboard, 0x23U));
    assert(starstruck_keyboard_enqueue(&keyboard, 0x17U));
    processed = starstruck_event_loop_step(&loop, 2U, capture_line, &capture);
    assert(processed == 2U && capture.calls == 0U);
    assert(loop.terminal_keys == 2U);
    processed = starstruck_event_loop_step(&loop, 2U, capture_line, &capture);
    assert(processed == 0U && capture.calls == 0U);
    assert(loop.terminal_keys == 0U);

    assert(starstruck_keyboard_enqueue(&keyboard, 0x1CU));
    processed = starstruck_event_loop_step(&loop, 64U, capture_line, &capture);
    assert(processed == 1U && capture.calls == 1U);
    assert(capture.length == 2U);
    assert(capture.line[0] == 'h' && capture.line[1] == 'i');
    assert(loop.dispatched_lines == 1U);

    /* An oversized budget is clamped; no pass drains more than 32 events. */
    for (i = 0U; i < 40U; ++i)
        assert(starstruck_keyboard_enqueue(&keyboard, 0x23U));
    processed = starstruck_event_loop_step(&loop, 1000U, capture_line, &capture);
    assert(processed == STARSTRUCK_EVENT_LOOP_MAX_EVENTS);
    processed = starstruck_event_loop_step(&loop, 1000U, capture_line, &capture);
    assert(processed == 8U);

    /* Unfocused windows drain keyboard input without feeding the terminal. */
    assert(starstruck_event_loop_set_keyboard_handler(
        &loop, capture_keyboard, &keyboard_capture));
    assert(starstruck_event_loop_set_terminal_focus(&loop, 0));
    assert(starstruck_keyboard_enqueue(&keyboard, 0x23U)); /* h */
    assert(starstruck_keyboard_enqueue(&keyboard, 0x17U)); /* i */
    assert(starstruck_keyboard_enqueue(&keyboard, 0x1CU)); /* Enter */
    processed = starstruck_event_loop_step(&loop, 8U, capture_line, &capture);
    assert(processed == 3U && capture.calls == 1U);
    assert(terminal.length == 0U && terminal.line_ready == 0U);
    assert(keyboard_capture.calls == 3U);
    assert(keyboard_capture.last_ascii == '\n');
    assert(keyboard_capture.last_scancode == 0x1CU);
    assert(starstruck_event_loop_set_keyboard_handler(&loop, 0, 0));

    /* Restoring Terminal focus starts with a clean line and accepts new input. */
    assert(starstruck_event_loop_set_terminal_focus(&loop, 1));
    assert(starstruck_keyboard_enqueue(&keyboard, 0x18U)); /* o */
    assert(starstruck_keyboard_enqueue(&keyboard, 0x25U)); /* k */
    assert(starstruck_keyboard_enqueue(&keyboard, 0x1CU)); /* Enter */
    processed = starstruck_event_loop_step(&loop, 8U, capture_line, &capture);
    assert(processed == 3U && capture.calls == 2U);
    assert(keyboard_capture.calls == 3U);
    assert(capture.length == 2U && capture.line[0] == 'o' && capture.line[1] == 'k');
    assert(loop.dispatched_lines == 2U);

    /* Ctrl+Shift+Esc reaches the desktop even while the terminal has focus. */
    assert(starstruck_event_loop_set_keyboard_handler(
        &loop, capture_keyboard, &keyboard_capture));
    assert(starstruck_keyboard_enqueue(&keyboard, 0x1DU)); /* Ctrl down */
    assert(starstruck_keyboard_enqueue(&keyboard, 0x2AU)); /* Shift down */
    assert(starstruck_keyboard_enqueue(&keyboard, 0x01U)); /* Esc down */
    assert(starstruck_keyboard_enqueue(&keyboard, 0x81U)); /* Esc up */
    assert(starstruck_keyboard_enqueue(&keyboard, 0xAAU)); /* Shift up */
    assert(starstruck_keyboard_enqueue(&keyboard, 0x9DU)); /* Ctrl up */
    processed = starstruck_event_loop_step(&loop, 8U, capture_line, &capture);
    assert(keyboard_capture.calls == 5U);
    assert(keyboard_capture.last_scancode == 0x01U);
    assert(terminal.length == 0U && terminal.line_ready == 0U);
    /* Esc alone still goes to the terminal, not the desktop. */
    assert(starstruck_keyboard_enqueue(&keyboard, 0x01U));
    processed = starstruck_event_loop_step(&loop, 8U, capture_line, &capture);
    assert(processed == 1U && keyboard_capture.calls == 5U);
    assert(loop.terminal_keys == 1U);
    assert(starstruck_event_loop_set_keyboard_handler(&loop, 0, 0));
    {
        struct starstruck_keyboard_event shortcut = {0x01U, 0U, 1U, 0x1BU,
            STARSTRUCK_KEYBOARD_MOD_CTRL | STARSTRUCK_KEYBOARD_MOD_SHIFT};
        assert(starstruck_event_loop_is_system_shortcut(&shortcut));
        shortcut.modifiers = STARSTRUCK_KEYBOARD_MOD_CTRL;
        assert(!starstruck_event_loop_is_system_shortcut(&shortcut));
        shortcut.modifiers = STARSTRUCK_KEYBOARD_MOD_CTRL | STARSTRUCK_KEYBOARD_MOD_SHIFT;
        shortcut.extended = 1U;
        assert(!starstruck_event_loop_is_system_shortcut(&shortcut));
        assert(!starstruck_event_loop_is_system_shortcut(0));
        /* Alt+Tab switches windows from anywhere; Tab and Ctrl+Alt+Tab do not. */
        shortcut.scancode = 0x0FU;
        shortcut.extended = 0U;
        shortcut.ascii = '\t';
        shortcut.modifiers = STARSTRUCK_KEYBOARD_MOD_ALT;
        assert(starstruck_event_loop_is_alt_tab(&shortcut));
        assert(starstruck_event_loop_is_system_shortcut(&shortcut));
        assert(!starstruck_event_loop_is_task_manager_key(&shortcut));
        shortcut.modifiers = STARSTRUCK_KEYBOARD_MOD_ALT | STARSTRUCK_KEYBOARD_MOD_SHIFT;
        assert(starstruck_event_loop_is_alt_tab(&shortcut));
        shortcut.modifiers = STARSTRUCK_KEYBOARD_MOD_ALT | STARSTRUCK_KEYBOARD_MOD_CTRL;
        assert(!starstruck_event_loop_is_alt_tab(&shortcut));
        shortcut.modifiers = 0U;
        assert(!starstruck_event_loop_is_system_shortcut(&shortcut));
        assert(!starstruck_event_loop_is_alt_tab(0));

        /* The Windows key (E0 5B / E0 5C), pressed and released. */
        shortcut.scancode = 0x5BU;
        shortcut.extended = 1U;
        shortcut.ascii = 0U;
        shortcut.modifiers = 0U;
        assert(starstruck_event_loop_is_start_key(&shortcut));
        assert(starstruck_event_loop_is_system_shortcut(&shortcut));
        shortcut.pressed = 0U;
        assert(starstruck_event_loop_is_start_key(&shortcut));
        shortcut.scancode = 0x5CU;
        assert(starstruck_event_loop_is_start_key(&shortcut));
        shortcut.extended = 0U; /* plain 0x5C is not the Windows key */
        assert(!starstruck_event_loop_is_start_key(&shortcut));
        assert(!starstruck_event_loop_is_start_key(0));

        /* Alt+F4 (0x3E) closes a window; Ctrl+Alt+F4 and plain F4 do not. */
        shortcut.scancode = 0x3EU;
        shortcut.pressed = 1U;
        shortcut.modifiers = STARSTRUCK_KEYBOARD_MOD_ALT;
        assert(starstruck_event_loop_is_alt_f4(&shortcut));
        assert(starstruck_event_loop_is_system_shortcut(&shortcut));
        shortcut.modifiers = STARSTRUCK_KEYBOARD_MOD_ALT | STARSTRUCK_KEYBOARD_MOD_CTRL;
        assert(!starstruck_event_loop_is_alt_f4(&shortcut));
        shortcut.modifiers = 0U;
        assert(!starstruck_event_loop_is_alt_f4(&shortcut));
        assert(!starstruck_event_loop_is_system_shortcut(&shortcut));
    }

    /* Pointer events are applied by the foreground consumer under the same budget. */
    {
        struct starstruck_pointer_queue pointer_queue;
        struct starstruck_pointer_state pointer_state;
        struct starstruck_mouse_event pointer_event = {5, -3, 1U, 1U};
        struct pointer_capture pointer_capture = {0U, 0, 0, 0U};

        starstruck_pointer_queue_init(&pointer_queue);
        assert(starstruck_pointer_state_init(&pointer_state, 640U, 480U));
        assert(starstruck_event_loop_attach_pointer(
            &loop, &pointer_queue, &pointer_state));
        assert(starstruck_event_loop_set_pointer_handler(
            &loop, capture_pointer, &pointer_capture));
        assert(starstruck_pointer_queue_push(&pointer_queue, &pointer_event));
        pointer_event.delta_x = -20;
        pointer_event.delta_y = 10;
        pointer_event.buttons = 0U;
        assert(starstruck_pointer_queue_push(&pointer_queue, &pointer_event));

        processed = starstruck_event_loop_step(&loop, 1U, 0, 0);
        assert(processed == 1U);
        /* Mouse events never count as terminal input. */
        assert(loop.terminal_focused == 1U && loop.terminal_keys == 0U);
        assert(pointer_state.x == 325 && pointer_state.y == 237);
        assert(pointer_state.buttons == 1U);
        assert(pointer_state.events_applied == 1U);
        assert(pointer_capture.calls == 1U);
        assert(pointer_capture.x == 325 && pointer_capture.y == 237);

        processed = starstruck_event_loop_step(&loop, 8U, 0, 0);
        assert(processed == 1U);
        assert(pointer_state.x == 305 && pointer_state.y == 247);
        assert(pointer_state.buttons == 0U);
        assert(pointer_state.events_applied == 2U);
        assert(pointer_capture.calls == 2U);
        assert(pointer_capture.x == 305 && pointer_capture.y == 247);

        /* A key and a mouse move in one step: only the key counts. */
        assert(starstruck_keyboard_enqueue(&keyboard, 0x23U)); /* h */
        pointer_event.delta_x = 1;
        assert(starstruck_pointer_queue_push(&pointer_queue, &pointer_event));
        processed = starstruck_event_loop_step(&loop, 8U, 0, 0);
        assert(processed == 2U && loop.terminal_keys == 1U);
        /* With the terminal unfocused, keys go to the handler instead. */
        assert(starstruck_event_loop_set_terminal_focus(&loop, 0));
        assert(starstruck_keyboard_enqueue(&keyboard, 0x23U));
        processed = starstruck_event_loop_step(&loop, 8U, 0, 0);
        assert(processed == 1U && loop.terminal_keys == 0U);
        assert(starstruck_event_loop_set_terminal_focus(&loop, 1));

        assert(!starstruck_event_loop_attach_pointer(&loop, &pointer_queue, 0));
        assert(starstruck_event_loop_attach_pointer(&loop, 0, 0));
        assert(starstruck_event_loop_set_pointer_handler(&loop, 0, 0));
        assert(!starstruck_event_loop_set_pointer_handler(0, 0, 0));
    }

    assert(starstruck_event_loop_step(0, 4U, capture_line, &capture) == 0U);
    starstruck_event_loop_init(0, &keyboard, &terminal);
    puts("x86-64 foreground event loop tests passed");
    return 0;
}
