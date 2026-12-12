#include "task_manager.h"

static void zero_bytes(void *destination, size_t size)
{
    unsigned char *bytes = (unsigned char *)destination;
    size_t i;
    for (i = 0U; i < size; ++i)
        bytes[i] = 0U;
}

static struct starstruck_task *find_mutable(
    struct starstruck_task_manager *manager,
    uint64_t task_id)
{
    size_t i;
    if (manager == NULL || task_id == STARSTRUCK_TASK_INVALID_ID)
        return NULL;
    for (i = 0U; i < manager->capacity; ++i) {
        if (manager->tasks[i].id == task_id &&
            manager->tasks[i].state != STARSTRUCK_TASK_FREE)
            return &manager->tasks[i];
    }
    return NULL;
}

int starstruck_task_manager_init(
    struct starstruck_task_manager *manager,
    size_t capacity)
{
    if (manager == NULL || capacity == 0U ||
        capacity > STARSTRUCK_TASK_MAX_COUNT)
        return 0;
    zero_bytes(manager, sizeof(*manager));
    manager->capacity = capacity;
    manager->round_robin_cursor = capacity - 1U;
    manager->next_task_id = 1U;
    return 1;
}

int starstruck_task_create(
    struct starstruck_task_manager *manager,
    uint64_t *task_id_out)
{
    size_t i;
    if (manager == NULL || task_id_out == NULL ||
        !starstruck_task_manager_validate(manager) ||
        manager->next_task_id == STARSTRUCK_TASK_INVALID_ID ||
        manager->next_task_id == UINT64_MAX)
        return 0;

    for (i = 0U; i < manager->capacity; ++i) {
        if (manager->tasks[i].state == STARSTRUCK_TASK_FREE) {
            manager->tasks[i].id = manager->next_task_id++;
            manager->tasks[i].state = STARSTRUCK_TASK_READY;
            *task_id_out = manager->tasks[i].id;
            return 1;
        }
    }
    return 0;
}

static int task_id_excluded(
    uint64_t task_id,
    const uint64_t *excluded_task_ids,
    size_t excluded_count)
{
    size_t i;
    for (i = 0U; i < excluded_count; ++i) {
        if (excluded_task_ids[i] == task_id)
            return 1;
    }
    return 0;
}

int starstruck_task_schedule_next_excluding(
    struct starstruck_task_manager *manager,
    const uint64_t *excluded_task_ids,
    size_t excluded_count,
    uint64_t *task_id_out)
{
    size_t step;
    if (manager == NULL || task_id_out == NULL ||
        (excluded_count != 0U && excluded_task_ids == NULL) ||
        excluded_count > STARSTRUCK_TASK_MAX_COUNT ||
        !starstruck_task_manager_validate(manager) ||
        manager->current_task_id != STARSTRUCK_TASK_INVALID_ID)
        return 0;

    *task_id_out = STARSTRUCK_TASK_INVALID_ID;
    for (step = 1U; step <= manager->capacity; ++step) {
        size_t index = (manager->round_robin_cursor + step) % manager->capacity;
        struct starstruck_task *task = &manager->tasks[index];
        if (task->state == STARSTRUCK_TASK_READY &&
            !task_id_excluded(task->id, excluded_task_ids, excluded_count)) {
            task->state = STARSTRUCK_TASK_RUNNING;
            manager->current_task_id = task->id;
            manager->round_robin_cursor = index;
            *task_id_out = task->id;
            return 1;
        }
    }
    return 0;
}

int starstruck_task_schedule_next(
    struct starstruck_task_manager *manager,
    uint64_t *task_id_out)
{
    return starstruck_task_schedule_next_excluding(
        manager, NULL, 0U, task_id_out);
}

static int transition_current(
    struct starstruck_task_manager *manager,
    enum starstruck_task_state next_state)
{
    struct starstruck_task *task;
    if (manager == NULL ||
        (next_state != STARSTRUCK_TASK_READY &&
         next_state != STARSTRUCK_TASK_BLOCKED &&
         next_state != STARSTRUCK_TASK_ZOMBIE) ||
        !starstruck_task_manager_validate(manager) ||
        manager->current_task_id == STARSTRUCK_TASK_INVALID_ID)
        return 0;

    task = find_mutable(manager, manager->current_task_id);
    if (task == NULL || task->state != STARSTRUCK_TASK_RUNNING)
        return 0;
    task->state = next_state;
    manager->current_task_id = STARSTRUCK_TASK_INVALID_ID;
    return 1;
}

int starstruck_task_yield_current(struct starstruck_task_manager *manager)
{
    return transition_current(manager, STARSTRUCK_TASK_READY);
}

int starstruck_task_block_current(struct starstruck_task_manager *manager)
{
    return transition_current(manager, STARSTRUCK_TASK_BLOCKED);
}

int starstruck_task_terminate_current(struct starstruck_task_manager *manager)
{
    return transition_current(manager, STARSTRUCK_TASK_ZOMBIE);
}

int starstruck_task_wake(
    struct starstruck_task_manager *manager,
    uint64_t task_id)
{
    struct starstruck_task *task;
    if (manager == NULL || !starstruck_task_manager_validate(manager))
        return 0;
    task = find_mutable(manager, task_id);
    if (task == NULL || task->state != STARSTRUCK_TASK_BLOCKED)
        return 0;
    task->state = STARSTRUCK_TASK_READY;
    return 1;
}

int starstruck_task_terminate(
    struct starstruck_task_manager *manager,
    uint64_t task_id)
{
    struct starstruck_task *task;
    if (manager == NULL || !starstruck_task_manager_validate(manager))
        return 0;
    task = find_mutable(manager, task_id);
    if (task == NULL || task->state == STARSTRUCK_TASK_RUNNING ||
        (task->state != STARSTRUCK_TASK_READY &&
         task->state != STARSTRUCK_TASK_BLOCKED))
        return 0;
    task->state = STARSTRUCK_TASK_ZOMBIE;
    return 1;
}

int starstruck_task_reap(
    struct starstruck_task_manager *manager,
    uint64_t task_id)
{
    struct starstruck_task *task;
    if (manager == NULL || !starstruck_task_manager_validate(manager))
        return 0;
    task = find_mutable(manager, task_id);
    if (task == NULL || task->state != STARSTRUCK_TASK_ZOMBIE ||
        manager->current_task_id == task_id)
        return 0;
    task->id = STARSTRUCK_TASK_INVALID_ID;
    task->state = STARSTRUCK_TASK_FREE;
    return 1;
}

const struct starstruck_task *starstruck_task_find(
    const struct starstruck_task_manager *manager,
    uint64_t task_id)
{
    size_t i;
    if (manager == NULL || task_id == STARSTRUCK_TASK_INVALID_ID ||
        !starstruck_task_manager_validate(manager))
        return NULL;
    for (i = 0U; i < manager->capacity; ++i) {
        if (manager->tasks[i].id == task_id &&
            manager->tasks[i].state != STARSTRUCK_TASK_FREE)
            return &manager->tasks[i];
    }
    return NULL;
}

int starstruck_task_manager_validate(
    const struct starstruck_task_manager *manager)
{
    size_t i, j;
    size_t running_count = 0U;
    uint64_t maximum_id = 0U;

    if (manager == NULL || manager->capacity == 0U ||
        manager->capacity > STARSTRUCK_TASK_MAX_COUNT ||
        manager->round_robin_cursor >= manager->capacity ||
        manager->next_task_id == STARSTRUCK_TASK_INVALID_ID)
        return 0;

    for (i = 0U; i < manager->capacity; ++i) {
        const struct starstruck_task *task = &manager->tasks[i];
        if (task->state == STARSTRUCK_TASK_FREE) {
            if (task->id != STARSTRUCK_TASK_INVALID_ID)
                return 0;
            continue;
        }
        if (task->id == STARSTRUCK_TASK_INVALID_ID ||
            task->state < STARSTRUCK_TASK_READY ||
            task->state > STARSTRUCK_TASK_ZOMBIE)
            return 0;
        if (task->id > maximum_id)
            maximum_id = task->id;
        if (task->state == STARSTRUCK_TASK_RUNNING) {
            ++running_count;
            if (task->id != manager->current_task_id)
                return 0;
        }
        for (j = i + 1U; j < manager->capacity; ++j) {
            if (manager->tasks[j].state != STARSTRUCK_TASK_FREE &&
                manager->tasks[j].id == task->id)
                return 0;
        }
    }

    if ((manager->current_task_id == STARSTRUCK_TASK_INVALID_ID &&
         running_count != 0U) ||
        (manager->current_task_id != STARSTRUCK_TASK_INVALID_ID &&
         running_count != 1U) ||
        manager->next_task_id <= maximum_id)
        return 0;
    return 1;
}
