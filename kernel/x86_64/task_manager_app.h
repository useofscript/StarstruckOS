#ifndef STARSTRUCK_X86_64_TASK_MANAGER_APP_H
#define STARSTRUCK_X86_64_TASK_MANAGER_APP_H

#include <stdint.h>
#include "renderer2d.h"

/*
 * Task Manager (docs/architecture/builtin-apps.md 2.2): open apps with an
 * End task button, and a Performance tab with memory use over the last
 * minute. Opened with Ctrl+Shift+Esc. All state lives in one small struct,
 * under 100 bytes: no heap.
 *
 * It only reads what the kernel already exposes (open apps, page counts,
 * task states, the timer). Per-task names, CPU time and memory need Kernel
 * core first (builtin-apps.md 3.1), so the screen says so plainly.
 */

enum starstruck_taskmgr_tab {
    STARSTRUCK_TASKMGR_TAB_APPS = 0,
    STARSTRUCK_TASKMGR_TAB_PERFORMANCE,
    STARSTRUCK_TASKMGR_TAB_COUNT
};

/* One memory sample a second while the window is on screen. */
#define STARSTRUCK_TASKMGR_HISTORY 60U

/* Body layout, relative to the window body's top-left corner. */
#define STARSTRUCK_TASKMGR_TAB_Y 8
#define STARSTRUCK_TASKMGR_TAB_HEIGHT 22U
#define STARSTRUCK_TASKMGR_TAB0_X 8
#define STARSTRUCK_TASKMGR_TAB0_WIDTH 72U
#define STARSTRUCK_TASKMGR_TAB1_X 86
#define STARSTRUCK_TASKMGR_TAB1_WIDTH 96U
#define STARSTRUCK_TASKMGR_ROW_X 8
#define STARSTRUCK_TASKMGR_ROW_Y 58
#define STARSTRUCK_TASKMGR_ROW_STEP 22
#define STARSTRUCK_TASKMGR_ROW_HEIGHT 20U
/* The list's scroll buttons sit at the right end of its header line. */
#define STARSTRUCK_TASKMGR_SCROLL_Y 38
#define STARSTRUCK_TASKMGR_SCROLL_WIDTH 20U
#define STARSTRUCK_TASKMGR_SCROLL_HEIGHT 14U
#define STARSTRUCK_TASKMGR_BUTTON_WIDTH 96U
#define STARSTRUCK_TASKMGR_BUTTON_HEIGHT 22U
/* The smallest body the app draws into; the default window is larger. */
#define STARSTRUCK_TASKMGR_MIN_WIDTH 400U
#define STARSTRUCK_TASKMGR_MIN_HEIGHT 240U

/* What a click asks the kernel to do. */
#define STARSTRUCK_TASKMGR_CLICK_NONE 0
#define STARSTRUCK_TASKMGR_CLICK_REDRAW 1
#define STARSTRUCK_TASKMGR_CLICK_END_TASK 2

struct starstruck_taskmgr_state {
    uint8_t tab;
    /* The app picked in the list (desktop app id), 0 when none. */
    uint8_t selected_app;
    /* The first open app shown when more are open than the list fits. */
    uint8_t first_row;
    uint8_t history_count;
    uint8_t history_next;
    /* Memory in use, in percent, oldest first from history_next. */
    uint8_t history[STARSTRUCK_TASKMGR_HISTORY];
    uint8_t sampled;
    uint64_t last_sample_second;
};

/* Facts the kernel fills in before each draw, click or sample. */
struct starstruck_taskmgr_info {
    /* Bit N set: desktop app N + 1 is open (desktop_manager open_apps). */
    uint32_t open_apps;
    /* The app in the window, and whether the window is on screen. */
    uint32_t active_app;
    uint8_t window_visible;
    uint64_t memory_total_kib;
    uint64_t memory_used_kib;
    /* Kernel tasks by state, from the task registry. */
    uint32_t tasks_running;
    uint32_t tasks_ready;
    uint32_t tasks_waiting;
    uint64_t uptime_seconds;
};

void starstruck_taskmgr_init(struct starstruck_taskmgr_state *state);

/*
 * Take this second's memory sample. Returns 1 when a new sample was added
 * (the window should be redrawn), 0 when this second was already sampled.
 */
int starstruck_taskmgr_sample(
    struct starstruck_taskmgr_state *state,
    const struct starstruck_taskmgr_info *info);

/* Whether a sample is due at uptime `seconds` (cheap; no state change). */
int starstruck_taskmgr_sample_due(
    const struct starstruck_taskmgr_state *state, uint64_t seconds);

/* Draw the app into the window body at (x, y), width x height pixels. */
void starstruck_taskmgr_draw(
    struct starstruck_renderer2d *renderer,
    int32_t x, int32_t y, uint32_t width, uint32_t height,
    const struct starstruck_taskmgr_state *state,
    const struct starstruck_taskmgr_info *info);

/*
 * A left click at (x, y) relative to the body. Returns one of the
 * STARSTRUCK_TASKMGR_CLICK_* values; for END_TASK, *end_app is the desktop
 * app to end (the kernel ends it and redraws).
 */
int starstruck_taskmgr_click(
    struct starstruck_taskmgr_state *state,
    const struct starstruck_taskmgr_info *info,
    uint32_t width, uint32_t height, int32_t x, int32_t y,
    uint32_t *end_app);

/* "FILE EXPLORER" and so on for a desktop app id; "" when unknown. */
const char *starstruck_taskmgr_app_name(uint32_t app);

#endif
