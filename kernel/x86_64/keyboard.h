#ifndef STARSTRUCK_X86_64_KEYBOARD_H
#define STARSTRUCK_X86_64_KEYBOARD_H

#include <stdint.h>

#define STARSTRUCK_KEYBOARD_QUEUE_SIZE 128U
#define STARSTRUCK_KEYBOARD_MOD_SHIFT 0x01U
#define STARSTRUCK_KEYBOARD_MOD_CTRL  0x02U
#define STARSTRUCK_KEYBOARD_MOD_ALT   0x04U
#define STARSTRUCK_KEYBOARD_MOD_CAPS  0x08U

struct starstruck_keyboard_event {
    uint8_t scancode;
    uint8_t extended;
    uint8_t pressed;
    uint8_t ascii;
    uint8_t modifiers;
};

struct starstruck_keyboard {
    volatile uint8_t queue[STARSTRUCK_KEYBOARD_QUEUE_SIZE];
    volatile uint16_t head;
    volatile uint16_t tail;
    volatile uint32_t dropped_scancodes;
    uint8_t left_shift_down;
    uint8_t right_shift_down;
    uint8_t left_ctrl_down;
    uint8_t right_ctrl_down;
    uint8_t left_alt_down;
    uint8_t right_alt_down;
    uint8_t caps_lock;
    uint8_t extended_prefix;
    uint8_t pause_bytes_remaining;
};

void starstruck_keyboard_init(struct starstruck_keyboard *keyboard);
int starstruck_keyboard_enqueue(struct starstruck_keyboard *keyboard, uint8_t scancode);
int starstruck_keyboard_dequeue(struct starstruck_keyboard *keyboard, uint8_t *scancode_out);
int starstruck_keyboard_next_event(struct starstruck_keyboard *keyboard, struct starstruck_keyboard_event *event_out);

#endif
