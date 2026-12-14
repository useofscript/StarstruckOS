#ifndef STARSTRUCK_X86_64_POINTER_H
#define STARSTRUCK_X86_64_POINTER_H

#include <stddef.h>
#include <stdint.h>
#include "mouse.h"

/*
 * Implemented in Rust (rust/kernel/src/drivers/pointer.rs). This header is
 * the C ABI; the asserts below must match the Rust layout asserts.
 */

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

_Static_assert(offsetof(struct starstruck_pointer_queue, events) == 8U,
               "pointer queue layout must match Rust");
_Static_assert(sizeof(struct starstruck_pointer_queue) ==
                   8U + 6U * STARSTRUCK_POINTER_QUEUE_CAPACITY,
               "pointer queue layout must match Rust");
_Static_assert(offsetof(struct starstruck_pointer_state, buttons) == 16U,
               "pointer state layout must match Rust");
_Static_assert(offsetof(struct starstruck_pointer_state, events_applied) == 24U,
               "pointer state layout must match Rust");
_Static_assert(sizeof(struct starstruck_pointer_state) == 32U,
               "pointer state layout must match Rust");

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
