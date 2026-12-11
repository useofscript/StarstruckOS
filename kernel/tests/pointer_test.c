#include <assert.h>
#include <stdint.h>
#include <stdio.h>

#include "pointer.h"

static struct starstruck_mouse_event event(
    int16_t dx, int16_t dy, uint8_t buttons)
{
    struct starstruck_mouse_event value = {dx, dy, buttons, 0U};
    return value;
}

static void test_queue(void)
{
    struct starstruck_pointer_queue queue;
    struct starstruck_mouse_event input, output;
    unsigned int i;

    starstruck_pointer_queue_init(&queue);
    input = event(3, -2, STARSTRUCK_MOUSE_BUTTON_LEFT);
    assert(starstruck_pointer_queue_push(&queue, &input));
    assert(starstruck_pointer_queue_pop(&queue, &output));
    assert(output.delta_x == 3 && output.delta_y == -2);
    assert(output.buttons == STARSTRUCK_MOUSE_BUTTON_LEFT);
    assert(!starstruck_pointer_queue_pop(&queue, &output));

    for (i = 0U; i < STARSTRUCK_POINTER_QUEUE_CAPACITY - 1U; ++i) {
        input = event((int16_t)i, 0, 0U);
        assert(starstruck_pointer_queue_push(&queue, &input));
    }
    assert(!starstruck_pointer_queue_push(&queue, &input));
    assert(queue.dropped_events == 1U);

    for (i = 0U; i < STARSTRUCK_POINTER_QUEUE_CAPACITY / 2U; ++i)
        assert(starstruck_pointer_queue_pop(&queue, &output));
    for (i = 0U; i < STARSTRUCK_POINTER_QUEUE_CAPACITY / 2U; ++i)
        assert(starstruck_pointer_queue_push(&queue, &input));

    while (starstruck_pointer_queue_pop(&queue, &output)) {
        /* Drain after exercising head/tail wrap-around. */
    }
    assert(!starstruck_pointer_queue_pop(&queue, &output));
    assert(!starstruck_pointer_queue_push(0, &input));
    assert(!starstruck_pointer_queue_push(&queue, 0));
    assert(!starstruck_pointer_queue_pop(0, &output));
    assert(!starstruck_pointer_queue_pop(&queue, 0));
}

static void test_pointer_bounds(void)
{
    struct starstruck_pointer_state state;
    struct starstruck_mouse_event movement;

    assert(starstruck_pointer_state_init(&state, 800U, 600U));
    assert(state.x == 400 && state.y == 300);
    movement = event(20, -15, STARSTRUCK_MOUSE_BUTTON_LEFT);
    assert(starstruck_pointer_state_apply(&state, &movement));
    assert(state.x == 420 && state.y == 285);
    assert(state.buttons == STARSTRUCK_MOUSE_BUTTON_LEFT);

    movement = event(32767, 32767, STARSTRUCK_MOUSE_BUTTON_RIGHT);
    assert(starstruck_pointer_state_apply(&state, &movement));
    assert(state.x == 799 && state.y == 599);
    assert(state.buttons == STARSTRUCK_MOUSE_BUTTON_RIGHT);

    movement = event(-32768, -32768, 0U);
    assert(starstruck_pointer_state_apply(&state, &movement));
    assert(state.x == 0 && state.y == 0);
    assert(state.buttons == 0U);
    assert(state.events_applied == 3U);

    assert(!starstruck_pointer_state_init(&state, 0U, 10U));
    assert(!starstruck_pointer_state_init(&state, 10U, 0U));
    assert(!starstruck_pointer_state_init(&state, 0x80000000U, 10U));
    assert(!starstruck_pointer_state_init(0, 10U, 10U));
    assert(!starstruck_pointer_state_apply(0, &movement));
    assert(!starstruck_pointer_state_apply(&state, 0));
}

int main(void)
{
    test_queue();
    test_pointer_bounds();
    puts("x86-64 pointer queue and bounds tests passed");
    return 0;
}
