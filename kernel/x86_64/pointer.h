#ifndef STARSTRUCK_X86_64_POINTER_H
#define STARSTRUCK_X86_64_POINTER_H

#include <stdint.h>
#include "mouse.h"

#define STARSTRUCK_POINTER_QUEUE_CAPACITY 64U

struct starstruck_pointer_queue {
    volatile uint16_t head;
    volatile uint16_t tail;
    volatile uint32_t dropped_events;
    struct starstruck_mouse_event events[STARSTRUCK_POINTER_QUEUE_CAPACITY];
};

struct starstruck_pointer_state {
    int32_t x;
    int32_t y;
    uint32_t width;
    uint32_t height;
    uint8_t buttons;
    uint64_t events_applied;
};

void starstruck_pointer_queue_init(struct starstruck_pointer_queue *queue);
int starstruck_pointer_queue_push(
    struct starstruck_pointer_queue *queue,
    const struct starstruck_mouse_event *event);
int starstruck_pointer_queue_pop(
    struct starstruck_pointer_queue *queue,
    struct starstruck_mouse_event *event_out);

int starstruck_pointer_state_init(
    struct starstruck_pointer_state *state,
    uint32_t width,
    uint32_t height);
int starstruck_pointer_state_apply(
    struct starstruck_pointer_state *state,
    const struct starstruck_mouse_event *event);

#endif
