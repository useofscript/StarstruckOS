#include "task_manager.h"

extern uint32_t starstruck_rust_task_manager_init(
    struct starstruck_task_manager *manager,
    size_t capacity);
extern uint32_t starstruck_rust_task_manager_validate(
    const struct starstruck_task_manager *manager);
extern uint32_t starstruck_rust_task_create(
    struct starstruck_task_manager *manager,
    uint64_t *task_id_out);
extern uint32_t starstruck_rust_task_schedule_next(
    struct starstruck_task_manager *manager,
    uint64_t *task_id_out);
extern uint32_t starstruck_rust_task_schedule_next_excluding(
    struct starstruck_task_manager *manager,
    const uint64_t *excluded_task_ids,
    size_t excluded_count,
    uint64_t *task_id_out);
extern uint32_t starstruck_rust_task_yield_current(
    struct starstruck_task_manager *manager);
extern uint32_t starstruck_rust_task_block_current(
    struct starstruck_task_manager *manager);
extern uint32_t starstruck_rust_task_terminate_current(
    struct starstruck_task_manager *manager);
extern uint32_t starstruck_rust_task_wake(
    struct starstruck_task_manager *manager,
    uint64_t task_id);
extern uint32_t starstruck_rust_task_terminate(
    struct starstruck_task_manager *manager,
    uint64_t task_id);
extern uint32_t starstruck_rust_task_reap(
    struct starstruck_task_manager *manager,
    uint64_t task_id);
extern const struct starstruck_task *starstruck_rust_task_find(
    const struct starstruck_task_manager *manager,
    uint64_t task_id);

int starstruck_task_manager_init(
    struct starstruck_task_manager *manager,
    size_t capacity)
{
    return starstruck_rust_task_manager_init(manager, capacity) != 0U;
}

int starstruck_task_manager_validate(
    const struct starstruck_task_manager *manager)
{
    return starstruck_rust_task_manager_validate(manager) != 0U;
}

int starstruck_task_create(
    struct starstruck_task_manager *manager,
    uint64_t *task_id_out)
{
    return starstruck_rust_task_create(manager, task_id_out) != 0U;
}

int starstruck_task_schedule_next(
    struct starstruck_task_manager *manager,
    uint64_t *task_id_out)
{
    return starstruck_rust_task_schedule_next(manager, task_id_out) != 0U;
}

int starstruck_task_schedule_next_excluding(
    struct starstruck_task_manager *manager,
    const uint64_t *excluded_task_ids,
    size_t excluded_count,
    uint64_t *task_id_out)
{
    return starstruck_rust_task_schedule_next_excluding(
        manager, excluded_task_ids, excluded_count, task_id_out) != 0U;
}

int starstruck_task_yield_current(struct starstruck_task_manager *manager)
{
    return starstruck_rust_task_yield_current(manager) != 0U;
}

int starstruck_task_block_current(struct starstruck_task_manager *manager)
{
    return starstruck_rust_task_block_current(manager) != 0U;
}

int starstruck_task_terminate_current(struct starstruck_task_manager *manager)
{
    return starstruck_rust_task_terminate_current(manager) != 0U;
}

int starstruck_task_wake(
    struct starstruck_task_manager *manager,
    uint64_t task_id)
{
    return starstruck_rust_task_wake(manager, task_id) != 0U;
}

int starstruck_task_terminate(
    struct starstruck_task_manager *manager,
    uint64_t task_id)
{
    return starstruck_rust_task_terminate(manager, task_id) != 0U;
}

int starstruck_task_reap(
    struct starstruck_task_manager *manager,
    uint64_t task_id)
{
    return starstruck_rust_task_reap(manager, task_id) != 0U;
}

const struct starstruck_task *starstruck_task_find(
    const struct starstruck_task_manager *manager,
    uint64_t task_id)
{
    return starstruck_rust_task_find(manager, task_id);
}
