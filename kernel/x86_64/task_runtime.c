#include "task_runtime.h"

#include <stddef.h>

static void zero_bytes(void *destination, size_t size)
{
    uint8_t *bytes = (uint8_t *)destination;
    size_t i;
    for (i = 0U; i < size; ++i)
        bytes[i] = 0U;
}

static size_t task_slot_index(
    const struct starstruck_task_runtime *runtime,
    uint64_t task_id)
{
    size_t i;
    for (i = 0U; i < runtime->manager.capacity; ++i) {
        if (runtime->manager.tasks[i].id == task_id &&
            runtime->manager.tasks[i].state != STARSTRUCK_TASK_FREE)
            return i;
    }
    return STARSTRUCK_TASK_RUNTIME_MAX_COUNT;
}

static int runtime_dependencies_valid(
    const struct starstruck_task_runtime *runtime)
{
    return runtime != NULL && runtime->ranges != NULL &&
        runtime->pmm != NULL && runtime->vmm != NULL &&
        runtime->stack_pages >= STARSTRUCK_KERNEL_STACK_MIN_PAGES &&
        runtime->stack_pages <= STARSTRUCK_KERNEL_STACK_MAX_PAGES &&
        starstruck_vrange_validate(runtime->ranges) &&
        starstruck_pmm_validate(runtime->pmm);
}

int starstruck_task_runtime_init(
    struct starstruck_task_runtime *runtime,
    size_t capacity,
    struct starstruck_vrange_allocator *ranges,
    struct starstruck_pmm *pmm,
    struct starstruck_vmm *vmm,
    uint64_t stack_pages)
{
    size_t i;

    if (runtime == NULL || ranges == NULL || pmm == NULL || vmm == NULL ||
        stack_pages < STARSTRUCK_KERNEL_STACK_MIN_PAGES ||
        stack_pages > STARSTRUCK_KERNEL_STACK_MAX_PAGES ||
        !starstruck_vrange_validate(ranges) ||
        !starstruck_pmm_validate(pmm) ||
        !starstruck_task_manager_init(&runtime->manager, capacity))
        return 0;

    zero_bytes(runtime->slots, sizeof(runtime->slots));
    runtime->ranges = ranges;
    runtime->pmm = pmm;
    runtime->vmm = vmm;
    runtime->stack_pages = stack_pages;
    for (i = 0U; i < STARSTRUCK_TASK_RUNTIME_MAX_COUNT; ++i)
        starstruck_kernel_stack_backing_init(&runtime->slots[i].stack);
    return starstruck_task_runtime_validate(runtime);
}

int starstruck_task_runtime_validate(
    const struct starstruck_task_runtime *runtime)
{
    size_t i;

    if (!runtime_dependencies_valid(runtime) ||
        !starstruck_task_manager_validate(&runtime->manager))
        return 0;

    for (i = 0U; i < STARSTRUCK_TASK_RUNTIME_MAX_COUNT; ++i) {
        const struct starstruck_task *task;
        const struct starstruck_task_runtime_slot *slot = &runtime->slots[i];

        if (i >= runtime->manager.capacity) {
            if (slot->stack.reservation_active != 0U ||
                slot->context.flags != 0U ||
                slot->context.stack_base != 0U ||
                slot->context.stack_size != 0U ||
                slot->execution_active != 0U)
                return 0;
            continue;
        }

        task = &runtime->manager.tasks[i];
        if (task->state == STARSTRUCK_TASK_FREE) {
            if (!starstruck_kernel_stack_backing_validate(
                    &slot->stack, runtime->ranges) ||
                slot->context.flags != 0U ||
                slot->context.stack_base != 0U ||
                slot->context.stack_size != 0U ||
                slot->execution_active != 0U)
                return 0;
            continue;
        }

        if (slot->execution_active > 1U ||
            (task->state == STARSTRUCK_TASK_RUNNING &&
             slot->execution_active == 0U) ||
            slot->stack.reservation_active == 0U ||
            !starstruck_kernel_stack_backing_validate(
                &slot->stack, runtime->ranges))
            return 0;

        if (task->state != STARSTRUCK_TASK_ZOMBIE &&
            !starstruck_x64_task_context_valid(&slot->context))
            return 0;
        if (slot->context.flags != 0U &&
            !starstruck_x64_task_context_valid(&slot->context))
            return 0;
    }
    return 1;
}

int starstruck_task_runtime_create(
    struct starstruck_task_runtime *runtime,
    starstruck_x64_task_entry entry,
    void *argument,
    starstruck_x64_task_exit on_exit,
    uint64_t *task_id_out)
{
    uint64_t task_id;
    size_t index;
    struct starstruck_task_runtime_slot *slot;

    if (task_id_out == NULL)
        return 0;
    *task_id_out = STARSTRUCK_TASK_INVALID_ID;
    if (!starstruck_task_runtime_validate(runtime) ||
        entry == NULL || on_exit == NULL)
        return 0;

    if (!starstruck_task_create(&runtime->manager, &task_id))
        return 0;
    index = task_slot_index(runtime, task_id);
    if (index >= runtime->manager.capacity) {
        (void)starstruck_task_terminate(&runtime->manager, task_id);
        (void)starstruck_task_reap(&runtime->manager, task_id);
        return 0;
    }
    slot = &runtime->slots[index];

    starstruck_kernel_stack_backing_init(&slot->stack);
    if (!starstruck_kernel_stack_backing_reserve(
            &slot->stack, runtime->ranges, runtime->pmm, runtime->vmm,
            runtime->stack_pages)) {
        (void)starstruck_task_terminate(&runtime->manager, task_id);
        if (slot->stack.reservation_active != 0U) {
            *task_id_out = task_id;
            return 0;
        }
        (void)starstruck_task_reap(&runtime->manager, task_id);
        return 0;
    }

    if (!starstruck_x64_task_context_initialize(
            &slot->context, slot->stack.stack.stack_base,
            slot->stack.stack.stack_size, entry, argument, on_exit)) {
        (void)starstruck_task_terminate(&runtime->manager, task_id);
        if (!starstruck_kernel_stack_backing_release(
                &slot->stack, runtime->ranges, runtime->pmm, runtime->vmm)) {
            *task_id_out = task_id;
            return 0;
        }
        zero_bytes(&slot->context, sizeof(slot->context));
        (void)starstruck_task_reap(&runtime->manager, task_id);
        return 0;
    }

    if (!starstruck_task_runtime_validate(runtime)) {
        (void)starstruck_task_terminate(&runtime->manager, task_id);
        *task_id_out = task_id;
        return 0;
    }
    *task_id_out = task_id;
    return 1;
}

int starstruck_task_runtime_select_next(
    struct starstruck_task_runtime *runtime,
    uint64_t *task_id_out)
{
    uint64_t excluded[STARSTRUCK_TASK_RUNTIME_MAX_COUNT];
    size_t excluded_count = 0U;
    size_t i;
    size_t index;

    if (task_id_out == NULL)
        return 0;
    *task_id_out = STARSTRUCK_TASK_INVALID_ID;
    if (!starstruck_task_runtime_validate(runtime))
        return 0;

    for (i = 0U; i < runtime->manager.capacity; ++i) {
        if (runtime->slots[i].execution_active != 0U)
            excluded[excluded_count++] = runtime->manager.tasks[i].id;
    }

    if (!starstruck_task_schedule_next_excluding(
            &runtime->manager, excluded, excluded_count, task_id_out))
        return 0;

    index = task_slot_index(runtime, *task_id_out);
    if (index >= runtime->manager.capacity) {
        /* A valid runtime must have a slot for every registered task. */
        return 0;
    }
    runtime->slots[index].execution_active = 1U;
    return starstruck_task_runtime_validate(runtime);
}

int starstruck_task_runtime_yield_current(
    struct starstruck_task_runtime *runtime)
{
    return starstruck_task_runtime_validate(runtime) &&
        starstruck_task_yield_current(&runtime->manager);
}

int starstruck_task_runtime_block_current(
    struct starstruck_task_runtime *runtime)
{
    return starstruck_task_runtime_validate(runtime) &&
        starstruck_task_block_current(&runtime->manager);
}

int starstruck_task_runtime_terminate_current(
    struct starstruck_task_runtime *runtime)
{
    return starstruck_task_runtime_validate(runtime) &&
        starstruck_task_terminate_current(&runtime->manager);
}

int starstruck_task_runtime_wake(
    struct starstruck_task_runtime *runtime,
    uint64_t task_id)
{
    return starstruck_task_runtime_validate(runtime) &&
        starstruck_task_wake(&runtime->manager, task_id);
}

int starstruck_task_runtime_terminate(
    struct starstruck_task_runtime *runtime,
    uint64_t task_id)
{
    return starstruck_task_runtime_validate(runtime) &&
        starstruck_task_terminate(&runtime->manager, task_id);
}

int starstruck_task_runtime_mark_switched_off(
    struct starstruck_task_runtime *runtime,
    uint64_t task_id)
{
    size_t index;
    const struct starstruck_task *task;

    if (!starstruck_task_runtime_validate(runtime))
        return 0;
    task = starstruck_task_find(&runtime->manager, task_id);
    if (task == NULL || task->state == STARSTRUCK_TASK_RUNNING)
        return 0;
    index = task_slot_index(runtime, task_id);
    if (index >= runtime->manager.capacity ||
        runtime->slots[index].execution_active != 1U)
        return 0;
    runtime->slots[index].execution_active = 0U;
    return starstruck_task_runtime_validate(runtime);
}

int starstruck_task_runtime_reap(
    struct starstruck_task_runtime *runtime,
    uint64_t task_id)
{
    size_t index;
    struct starstruck_task_runtime_slot *slot;
    const struct starstruck_task *task;

    if (!starstruck_task_runtime_validate(runtime))
        return 0;
    task = starstruck_task_find(&runtime->manager, task_id);
    if (task == NULL || task->state != STARSTRUCK_TASK_ZOMBIE ||
        runtime->manager.current_task_id == task_id)
        return 0;

    index = task_slot_index(runtime, task_id);
    if (index >= runtime->manager.capacity)
        return 0;
    slot = &runtime->slots[index];
    if (slot->execution_active != 0U)
        return 0;

    if (!starstruck_kernel_stack_backing_release(
            &slot->stack, runtime->ranges, runtime->pmm, runtime->vmm))
        return 0;
    zero_bytes(&slot->context, sizeof(slot->context));
    if (!starstruck_task_reap(&runtime->manager, task_id))
        return 0;
    return starstruck_task_runtime_validate(runtime);
}

const struct starstruck_x64_task_context *starstruck_task_runtime_context(
    const struct starstruck_task_runtime *runtime,
    uint64_t task_id)
{
    size_t index;
    const struct starstruck_task *task;

    if (!starstruck_task_runtime_validate(runtime))
        return NULL;
    task = starstruck_task_find(&runtime->manager, task_id);
    if (task == NULL || task->state == STARSTRUCK_TASK_ZOMBIE)
        return NULL;
    index = task_slot_index(runtime, task_id);
    if (index >= runtime->manager.capacity ||
        !starstruck_x64_task_context_valid(&runtime->slots[index].context))
        return NULL;
    return &runtime->slots[index].context;
}
