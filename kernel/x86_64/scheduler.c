#include "scheduler.h"

#include <stddef.h>

static struct starstruck_x64_scheduler *active_scheduler;

static void scheduler_trap(void) __attribute__((noreturn));

static void scheduler_trap(void)
{
    __builtin_trap();
}

static size_t scheduler_task_index(
    const struct starstruck_x64_scheduler *scheduler,
    uint64_t task_id)
{
    size_t i;
    for (i = 0U; i < STARSTRUCK_X64_SCHEDULER_MAX_TASKS; ++i) {
        if (scheduler->tasks[i].occupied != 0U &&
            scheduler->tasks[i].id == task_id)
            return i;
    }
    return STARSTRUCK_X64_SCHEDULER_MAX_TASKS;
}

static int scheduler_complete_pending_switch(
    struct starstruck_x64_scheduler *scheduler)
{
    uint64_t outgoing_id = scheduler->pending_outgoing_id;
    if (outgoing_id == STARSTRUCK_TASK_INVALID_ID)
        return 1;
    scheduler->pending_outgoing_id = STARSTRUCK_TASK_INVALID_ID;
    if (!starstruck_task_runtime_mark_switched_off(
            scheduler->runtime, outgoing_id))
        return 0;
    return 1;
}

static int scheduler_select_task(
    struct starstruck_x64_scheduler *scheduler,
    struct starstruck_x64_task_context **context_out)
{
    uint64_t task_id = STARSTRUCK_TASK_INVALID_ID;
    const struct starstruck_x64_task_context *context;
    if (context_out == NULL ||
        !starstruck_task_runtime_select_next(scheduler->runtime, &task_id))
        return 0;
    context = starstruck_task_runtime_context(scheduler->runtime, task_id);
    if (context == NULL)
        scheduler_trap();
    *context_out = (struct starstruck_x64_task_context *)(uintptr_t)context;
    return 1;
}

static int scheduler_apply_rsp0(
    const struct starstruck_x64_scheduler *scheduler,
    const struct starstruck_x64_task_context *context)
{
    if (scheduler->tss_configured == 0U)
        return 1;
    if (scheduler->tss == NULL || context == NULL)
        return 0;
    return starstruck_tss_configure_rsp0(
        scheduler->tss, context->stack_base, context->stack_size);
}

static uint64_t scheduler_task_entry(void *argument)
{
    struct starstruck_x64_scheduler_task *task =
        (struct starstruck_x64_scheduler_task *)argument;
    struct starstruck_x64_scheduler *scheduler;
    if (task == NULL || task->occupied == 0U ||
        task->scheduler == NULL || task->entry == NULL)
        scheduler_trap();
    scheduler = task->scheduler;
    if (scheduler != active_scheduler || scheduler->initialized == 0U)
        scheduler_trap();
    scheduler->current = task;
    scheduler->current_task_id = task->id;
    if (!scheduler_complete_pending_switch(scheduler))
        scheduler_trap();
    return task->entry(task->argument);
}

static void scheduler_task_exit(uint64_t result)
    __attribute__((noreturn));

static void scheduler_task_exit(uint64_t result)
{
    struct starstruck_x64_scheduler *scheduler = active_scheduler;
    struct starstruck_x64_scheduler_task *outgoing;
    struct starstruck_x64_task_context *next_context = NULL;
    (void)result;

    if (scheduler == NULL || scheduler->initialized == 0U ||
        scheduler->current == NULL ||
        scheduler->current_task_id != scheduler->current->id)
        scheduler_trap();
    outgoing = scheduler->current;
    if (!starstruck_task_runtime_terminate_current(scheduler->runtime))
        scheduler_trap();

    scheduler->pending_outgoing_id = outgoing->id;
    if (scheduler_select_task(scheduler, &next_context)) {
        if (!scheduler_apply_rsp0(scheduler, next_context) ||
            !starstruck_x64_task_context_switch(
                outgoing->context, next_context))
            scheduler_trap();
    } else {
        if (!scheduler_apply_rsp0(scheduler, &scheduler->bootstrap_context) ||
            !starstruck_x64_task_context_switch(
                outgoing->context, &scheduler->bootstrap_context))
            scheduler_trap();
    }
    /* A ZOMBIE task must never resume after its exit callback. */
    scheduler_trap();
}

int starstruck_x64_scheduler_init(
    struct starstruck_x64_scheduler *scheduler,
    struct starstruck_task_runtime *runtime,
    uint64_t bootstrap_stack_base,
    uint64_t bootstrap_stack_size)
{
    size_t i;
    if (scheduler == NULL || runtime == NULL ||
        !starstruck_task_runtime_validate(runtime) ||
        (active_scheduler != NULL && active_scheduler != scheduler))
        return 0;

    for (i = 0U; i < sizeof(*scheduler); ++i)
        ((uint8_t *)scheduler)[i] = 0U;
    if (!starstruck_x64_task_context_prepare_current(
            &scheduler->bootstrap_context,
            bootstrap_stack_base,
            bootstrap_stack_size))
        return 0;

    scheduler->runtime = runtime;
    scheduler->pending_outgoing_id = STARSTRUCK_TASK_INVALID_ID;
    scheduler->current_task_id = STARSTRUCK_TASK_INVALID_ID;
    scheduler->initialized = 1U;
    active_scheduler = scheduler;
    return 1;
}

int starstruck_x64_scheduler_configure_tss(
    struct starstruck_x64_scheduler *scheduler,
    struct starstruck_x64_tss *tss)
{
    if (scheduler == NULL || scheduler != active_scheduler ||
        scheduler->initialized == 0U || tss == NULL ||
        scheduler->tss_configured != 0U || scheduler->current != NULL ||
        scheduler->runtime->manager.current_task_id !=
            STARSTRUCK_TASK_INVALID_ID ||
        !starstruck_tss_configure_rsp0(
            tss,
            scheduler->bootstrap_context.stack_base,
            scheduler->bootstrap_context.stack_size))
        return 0;

    scheduler->tss = tss;
    scheduler->tss_configured = 1U;
    return 1;
}

int starstruck_x64_scheduler_create(
    struct starstruck_x64_scheduler *scheduler,
    starstruck_x64_task_entry entry,
    void *argument,
    uint64_t *task_id_out)
{
    size_t i, slot_index;
    uint64_t task_id = STARSTRUCK_TASK_INVALID_ID;
    struct starstruck_x64_scheduler_task *task;

    if (task_id_out == NULL)
        return 0;
    *task_id_out = STARSTRUCK_TASK_INVALID_ID;
    if (scheduler == NULL || scheduler != active_scheduler ||
        scheduler->initialized == 0U || entry == NULL ||
        !starstruck_task_runtime_validate(scheduler->runtime))
        return 0;

    for (i = 0U; i < STARSTRUCK_X64_SCHEDULER_MAX_TASKS; ++i) {
        if (scheduler->tasks[i].occupied == 0U)
            break;
    }
    if (i == STARSTRUCK_X64_SCHEDULER_MAX_TASKS)
        return 0;

    task = &scheduler->tasks[i];
    task->scheduler = scheduler;
    task->entry = entry;
    task->argument = argument;
    task->occupied = 1U;

    if (!starstruck_task_runtime_create(
            scheduler->runtime,
            scheduler_task_entry,
            task,
            scheduler_task_exit,
            &task_id)) {
        if (task_id == STARSTRUCK_TASK_INVALID_ID) {
            for (slot_index = 0U; slot_index < sizeof(*task); ++slot_index)
                ((uint8_t *)task)[slot_index] = 0U;
        } else {
            task->id = task_id;
            slot_index = scheduler_task_index(scheduler, task_id);
            (void)slot_index;
            for (slot_index = 0U;
                 slot_index < scheduler->runtime->manager.capacity;
                 ++slot_index) {
                if (scheduler->runtime->manager.tasks[slot_index].id == task_id) {
                    task->context = &scheduler->runtime->slots[slot_index].context;
                    break;
                }
            }
            *task_id_out = task_id;
        }
        return 0;
    }

    task->id = task_id;
    slot_index = STARSTRUCK_TASK_RUNTIME_MAX_COUNT;
    for (i = 0U; i < scheduler->runtime->manager.capacity; ++i) {
        if (scheduler->runtime->manager.tasks[i].id == task_id) {
            slot_index = i;
            break;
        }
    }
    if (slot_index >= scheduler->runtime->manager.capacity)
        scheduler_trap();
    task->context = &scheduler->runtime->slots[slot_index].context;
    *task_id_out = task_id;
    return 1;
}

int starstruck_x64_scheduler_run(
    struct starstruck_x64_scheduler *scheduler)
{
    struct starstruck_x64_task_context *next_context = NULL;
    if (scheduler == NULL || scheduler != active_scheduler ||
        scheduler->initialized == 0U || scheduler->current != NULL ||
        scheduler->runtime->manager.current_task_id !=
            STARSTRUCK_TASK_INVALID_ID)
        return 0;
    if (!scheduler_select_task(scheduler, &next_context))
        return 0;
    if (!scheduler_apply_rsp0(scheduler, next_context))
        scheduler_trap();

    scheduler->pending_outgoing_id = STARSTRUCK_TASK_INVALID_ID;
    if (!starstruck_x64_task_context_switch(
            &scheduler->bootstrap_context, next_context))
        scheduler_trap();

    scheduler->current = NULL;
    scheduler->current_task_id = STARSTRUCK_TASK_INVALID_ID;
    if (!scheduler_complete_pending_switch(scheduler))
        scheduler_trap();
    return 1;
}

static int scheduler_switch_from_current(
    struct starstruck_x64_scheduler *scheduler,
    int block)
{
    struct starstruck_x64_scheduler_task *outgoing;
    struct starstruck_x64_task_context *next_context = NULL;
    int transitioned;

    if (scheduler == NULL || scheduler != active_scheduler ||
        scheduler->initialized == 0U || scheduler->current == NULL ||
        scheduler->current_task_id != scheduler->current->id)
        return 0;
    outgoing = scheduler->current;
    transitioned = block
        ? starstruck_task_runtime_block_current(scheduler->runtime)
        : starstruck_task_runtime_yield_current(scheduler->runtime);
    if (!transitioned)
        return 0;

    scheduler->pending_outgoing_id = outgoing->id;
    if (scheduler_select_task(scheduler, &next_context)) {
        if (!scheduler_apply_rsp0(scheduler, next_context) ||
            !starstruck_x64_task_context_switch(
                outgoing->context, next_context))
            scheduler_trap();
    } else {
        if (!scheduler_apply_rsp0(scheduler, &scheduler->bootstrap_context) ||
            !starstruck_x64_task_context_switch(
                outgoing->context, &scheduler->bootstrap_context))
            scheduler_trap();
    }

    /* This continuation runs only after this task has been selected again. */
    scheduler->current = outgoing;
    scheduler->current_task_id = outgoing->id;
    if (!scheduler_complete_pending_switch(scheduler))
        scheduler_trap();
    return 1;
}

int starstruck_x64_scheduler_yield_current(
    struct starstruck_x64_scheduler *scheduler)
{
    return scheduler_switch_from_current(scheduler, 0);
}

int starstruck_x64_scheduler_block_current(
    struct starstruck_x64_scheduler *scheduler)
{
    return scheduler_switch_from_current(scheduler, 1);
}

int starstruck_x64_scheduler_wake(
    struct starstruck_x64_scheduler *scheduler,
    uint64_t task_id)
{
    if (scheduler == NULL || scheduler != active_scheduler ||
        scheduler->initialized == 0U ||
        !starstruck_task_runtime_validate(scheduler->runtime))
        return 0;
    return starstruck_task_runtime_wake(scheduler->runtime, task_id);
}

int starstruck_x64_scheduler_reap(
    struct starstruck_x64_scheduler *scheduler,
    uint64_t task_id)
{
    size_t index;
    struct starstruck_x64_scheduler_task *task;
    if (scheduler == NULL || scheduler != active_scheduler ||
        scheduler->initialized == 0U || scheduler->current != NULL ||
        scheduler->runtime->manager.current_task_id !=
            STARSTRUCK_TASK_INVALID_ID)
        return 0;
    index = scheduler_task_index(scheduler, task_id);
    if (index >= STARSTRUCK_X64_SCHEDULER_MAX_TASKS)
        return 0;
    task = &scheduler->tasks[index];
    if (!starstruck_task_runtime_reap(scheduler->runtime, task_id))
        return 0;
    for (index = 0U; index < sizeof(*task); ++index)
        ((uint8_t *)task)[index] = 0U;
    return 1;
}
