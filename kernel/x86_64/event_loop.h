#ifndef STARSTRUCK_X86_64_EVENT_LOOP_H
#define STARSTRUCK_X86_64_EVENT_LOOP_H

#include <stddef.h>
#include <stdint.h>
#include "keyboard.h"
#include "terminal.h"
#include "pointer.h"

#define STARSTRUCK_EVENT_LOOP_MAX_EVENTS 32U

typedef void (*starstruck_command_handler)(
    void *context, const char *line, size_t length);

typedef void (*starstruck_keyboard_event_handler)(
    void *context,
    const struct starstruck_keyboard_event *event);

typedef void (*starstruck_pointer_event_handler)(
    void *context,
    const struct starstruck_mouse_event *event,
    const struct starstruck_pointer_state *state);

struct starstruck_event_loop {
    struct starstruck_keyboard *keyboard;
    struct starstruck_tty *terminal;
    struct starstruck_pointer_queue *pointer_queue;
    struct starstruck_pointer_state *pointer_state;
    starstruck_pointer_event_handler pointer_handler;
    void *pointer_context;
    starstruck_keyboard_event_handler keyboard_handler;
    void *keyboard_context;
    uint8_t terminal_focused;
    uint64_t dispatched_lines;
    /*
     * Keyboard events the focused terminal took in the last step. Mouse
     * events don't change the terminal, so the desktop redraws the terminal
     * only when this is non-zero (or a command line ran).
     */
    size_t terminal_keys;
};

void starstruck_event_loop_init(
    struct starstruck_event_loop *loop,
    struct starstruck_keyboard *keyboard,
    struct starstruck_tty *terminal);

/* Attach an optional pointer queue and foreground-owned cursor state. */
int starstruck_event_loop_attach_pointer(
    struct starstruck_event_loop *loop,
    struct starstruck_pointer_queue *queue,
    struct starstruck_pointer_state *state);
/* Route typed characters to the terminal only while its window is active. */
int starstruck_event_loop_set_keyboard_handler(
    struct starstruck_event_loop *loop,
    starstruck_keyboard_event_handler handler,
    void *context);
int starstruck_event_loop_set_terminal_focus(
    struct starstruck_event_loop *loop,
    int focused);
int starstruck_event_loop_set_pointer_handler(
    struct starstruck_event_loop *loop,
    starstruck_pointer_event_handler handler,
    void *context);

/*
 * Perform one non-blocking foreground pass. Keyboard and pointer events share
 * a total budget capped at 32; at most one completed line is dispatched.
 */
/*
 * Keys that reach the desktop's keyboard handler even while the terminal
 * has focus: Ctrl+Shift+Esc for Task Manager, Alt+Tab to switch windows,
 * the Windows key for the start menu and Alt+F4 to close a window.
 */
int starstruck_event_loop_is_system_shortcut(
    const struct starstruck_keyboard_event *event);
int starstruck_event_loop_is_task_manager_key(
    const struct starstruck_keyboard_event *event);
int starstruck_event_loop_is_alt_tab(
    const struct starstruck_keyboard_event *event);
/* The Windows key (either one), pressed or released. */
int starstruck_event_loop_is_start_key(
    const struct starstruck_keyboard_event *event);
/* Alt+F4, which closes the focused window. */
int starstruck_event_loop_is_alt_f4(
    const struct starstruck_keyboard_event *event);

size_t starstruck_event_loop_step(
    struct starstruck_event_loop *loop,
    size_t event_budget,
    starstruck_command_handler handler,
    void *context);

#endif
