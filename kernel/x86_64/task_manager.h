#ifndef STARSTRUCK_TASK_MANAGER_H
#define STARSTRUCK_TASK_MANAGER_H

#include <stddef.h>
#include <stdint.h>

#define STARSTRUCK_TASK_MAX_COUNT 32U
#define STARSTRUCK_TASK_INVALID_ID 0ULL

enum starstruck_task_state {
    STARSTRUCK_TASK_FREE = 0,
    STARSTRUCK_TASK_READY = 1,
    STARSTRUCK_TASK_RUNNING = 2,
    STARSTRUCK_TASK_BLOCKED = 3,
    STARSTRUCK_TASK_ZOMBIE = 4
};

struct starstruck_task {
    uint64_t id;
    enum starstruck_task_state state;
};

struct starstruck_task_manager {
    struct starstruck_task tasks[STARSTRUCK_TASK_MAX_COUNT];
    size_t capacity;
    size_t round_robin_cursor;
    uint64_t current_task_id;
    uint64_t next_task_id;
};

/*
 * Fixed-capacity task lifecycle registry. This module does not perform
 * context switches, allocate stacks, create address spaces, or enter ring 3.
 */
int starstruck_task_manager_init(
    struct starstruck_task_manager *manager,
    size_t capacity);

int starstruck_task_create(
    struct starstruck_task_manager *manager,
    uint64_t *task_id_out);

/* Selects the next READY task in round-robin order; requires no RUNNING task. */
int starstruck_task_schedule_next(
    struct starstruck_task_manager *manager,
    uint64_t *task_id_out);

/* Select the next READY task except IDs supplied by the caller. */
int starstruck_task_schedule_next_excluding(
    struct starstruck_task_manager *manager,
    const uint64_t *excluded_task_ids,
    size_t excluded_count,
    uint64_t *task_id_out);

/* Transition the current task to READY, BLOCKED, or ZOMBIE respectively. */
int starstruck_task_yield_current(struct starstruck_task_manager *manager);
int starstruck_task_block_current(struct starstruck_task_manager *manager);
int starstruck_task_terminate_current(struct starstruck_task_manager *manager);

/* Wake a blocked task, or terminate a non-running READY/BLOCKED task. */
int starstruck_task_wake(
    struct starstruck_task_manager *manager,
    uint64_t task_id);
int starstruck_task_terminate(
    struct starstruck_task_manager *manager,
    uint64_t task_id);

/* Reclaim a ZOMBIE registry slot. Task IDs are never reused. */
int starstruck_task_reap(
    struct starstruck_task_manager *manager,
    uint64_t task_id);

const struct starstruck_task *starstruck_task_find(
    const struct starstruck_task_manager *manager,
    uint64_t task_id);

int starstruck_task_manager_validate(
    const struct starstruck_task_manager *manager);

#endif
