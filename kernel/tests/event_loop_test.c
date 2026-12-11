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
    processed = starstruck_event_loop_step(&loop, 2U, capture_line, &capture);
    assert(processed == 0U && capture.calls == 0U);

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

    /* Pointer events are applied by the foreground consumer under the same budget. */
    {
        struct starstruck_pointer_queue pointer_queue;
        struct starstruck_pointer_state pointer_state;
        struct starstruck_mouse_event pointer_event = {5, -3, 1U, 1U};

        starstruck_pointer_queue_init(&pointer_queue);
        assert(starstruck_pointer_state_init(&pointer_state, 640U, 480U));
        assert(starstruck_event_loop_attach_pointer(
            &loop, &pointer_queue, &pointer_state));
        assert(starstruck_pointer_queue_push(&pointer_queue, &pointer_event));
        pointer_event.delta_x = -20;
        pointer_event.delta_y = 10;
        pointer_event.buttons = 0U;
        assert(starstruck_pointer_queue_push(&pointer_queue, &pointer_event));

        processed = starstruck_event_loop_step(&loop, 1U, 0, 0);
        assert(processed == 1U);
        assert(pointer_state.x == 325 && pointer_state.y == 237);
        assert(pointer_state.buttons == 1U);
        assert(pointer_state.events_applied == 1U);

        processed = starstruck_event_loop_step(&loop, 8U, 0, 0);
        assert(processed == 1U);
        assert(pointer_state.x == 305 && pointer_state.y == 247);
        assert(pointer_state.buttons == 0U);
        assert(pointer_state.events_applied == 2U);

        assert(!starstruck_event_loop_attach_pointer(&loop, &pointer_queue, 0));
        assert(starstruck_event_loop_attach_pointer(&loop, 0, 0));
    }

    assert(starstruck_event_loop_step(0, 4U, capture_line, &capture) == 0U);
    starstruck_event_loop_init(0, &keyboard, &terminal);
    puts("x86-64 foreground event loop tests passed");
    return 0;
}
