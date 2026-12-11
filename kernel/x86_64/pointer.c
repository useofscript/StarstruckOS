#include "pointer.h"

void starstruck_pointer_queue_init(struct starstruck_pointer_queue *queue)
{
    if (queue == 0)
        return;
    queue->head = 0U;
    queue->tail = 0U;
    queue->dropped_events = 0U;
}

int starstruck_pointer_queue_push(
    struct starstruck_pointer_queue *queue,
    const struct starstruck_mouse_event *event)
{
    uint16_t head;
    uint16_t next;

    if (queue == 0 || event == 0)
        return 0;

    head = queue->head;
    next = (uint16_t)((head + 1U) % STARSTRUCK_POINTER_QUEUE_CAPACITY);
    if (next == queue->tail) {
        ++queue->dropped_events;
        return 0;
    }

    queue->events[head] = *event;
    __asm__ __volatile__("" : : : "memory");
    queue->head = next;
    return 1;
}

int starstruck_pointer_queue_pop(
    struct starstruck_pointer_queue *queue,
    struct starstruck_mouse_event *event_out)
{
    uint16_t tail;

    if (queue == 0 || event_out == 0)
        return 0;

    tail = queue->tail;
    if (tail == queue->head)
        return 0;

    __asm__ __volatile__("" : : : "memory");
    *event_out = queue->events[tail];
    queue->tail = (uint16_t)(
        (tail + 1U) % STARSTRUCK_POINTER_QUEUE_CAPACITY);
    return 1;
}

int starstruck_pointer_state_init(
    struct starstruck_pointer_state *state,
    uint32_t width,
    uint32_t height)
{
    if (state == 0 || width == 0U || height == 0U ||
        width > 0x7FFFFFFFU || height > 0x7FFFFFFFU)
        return 0;

    state->width = width;
    state->height = height;
    state->x = (int32_t)(width / 2U);
    state->y = (int32_t)(height / 2U);
    state->buttons = 0U;
    state->events_applied = 0U;
    return 1;
}

int starstruck_pointer_state_apply(
    struct starstruck_pointer_state *state,
    const struct starstruck_mouse_event *event)
{
    int64_t next_x;
    int64_t next_y;

    if (state == 0 || event == 0 || state->width == 0U ||
        state->height == 0U)
        return 0;

    next_x = (int64_t)state->x + event->delta_x;
    next_y = (int64_t)state->y + event->delta_y;

    if (next_x < 0)
        next_x = 0;
    else if (next_x >= (int64_t)state->width)
        next_x = (int64_t)state->width - 1;

    if (next_y < 0)
        next_y = 0;
    else if (next_y >= (int64_t)state->height)
        next_y = (int64_t)state->height - 1;

    state->x = (int32_t)next_x;
    state->y = (int32_t)next_y;
    state->buttons = event->buttons;
    ++state->events_applied;
    return 1;
}
