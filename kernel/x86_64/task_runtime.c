#include "task_runtime.h"

extern uint32_t starstruck_rust_task_runtime_init(
    struct starstruck_task_runtime *runtime,
    size_t capacity,
    struct starstruck_vrange_allocator *ranges,
    struct starstruck_pmm *pmm,
    struct starstruck_vmm *vmm,
    uint64_t stack_pages);
extern uint32_t starstruck_rust_task_runtime_validate(
    const struct starstruck_task_runtime *runtime);
extern uint32_t starstruck_rust_task_runtime_create(
    struct starstruck_task_runtime *runtime,
    starstruck_x64_task_entry entry,
    void *argument,
    starstruck_x64_task_exit on_exit,
    uint64_t *task_id_out);
extern uint32_t starstruck_rust_task_runtime_select_next_excluding(
    struct starstruck_task_runtime *runtime,
    const uint64_t *held,
    size_t held_count,
    uint64_t *task_id_out);
extern uint32_t starstruck_rust_task_runtime_select_next(
    struct starstruck_task_runtime *runtime,
    uint64_t *task_id_out);
extern uint32_t starstruck_rust_task_runtime_yield_current(
    struct starstruck_task_runtime *runtime);
extern uint32_t starstruck_rust_task_runtime_block_current(
    struct starstruck_task_runtime *runtime);
extern uint32_t starstruck_rust_task_runtime_terminate_current(
    struct starstruck_task_runtime *runtime);
extern uint32_t starstruck_rust_task_runtime_wake(
    struct starstruck_task_runtime *runtime,
    uint64_t task_id);
extern uint32_t starstruck_rust_task_runtime_terminate(
    struct starstruck_task_runtime *runtime,
    uint64_t task_id);
extern uint32_t starstruck_rust_task_runtime_mark_switched_off(
    struct starstruck_task_runtime *runtime,
    uint64_t task_id);
extern uint32_t starstruck_rust_task_runtime_reap(
    struct starstruck_task_runtime *runtime,
    uint64_t task_id);
extern const struct starstruck_x64_task_context *starstruck_rust_task_runtime_context(
    const struct starstruck_task_runtime *runtime,
    uint64_t task_id);

int starstruck_task_runtime_init(
    struct starstruck_task_runtime *runtime,
    size_t capacity,
    struct starstruck_vrange_allocator *ranges,
    struct starstruck_pmm *pmm,
    struct starstruck_vmm *vmm,
    uint64_t stack_pages)
{
    return starstruck_rust_task_runtime_init(
        runtime, capacity, ranges, pmm, vmm, stack_pages) != 0U;
}

int starstruck_task_runtime_validate(
    const struct starstruck_task_runtime *runtime)
{
    return starstruck_rust_task_runtime_validate(runtime) != 0U;
}

int starstruck_task_runtime_create(
    struct starstruck_task_runtime *runtime,
    starstruck_x64_task_entry entry,
    void *argument,
    starstruck_x64_task_exit on_exit,
    uint64_t *task_id_out)
{
    return starstruck_rust_task_runtime_create(
        runtime, entry, argument, on_exit, task_id_out) != 0U;
}

int starstruck_task_runtime_select_next(
    struct starstruck_task_runtime *runtime,
    uint64_t *task_id_out)
{
    return starstruck_rust_task_runtime_select_next(runtime, task_id_out) != 0U;
}

int starstruck_task_runtime_select_next_excluding(
    struct starstruck_task_runtime *runtime,
    const uint64_t *held,
    size_t held_count,
    uint64_t *task_id_out)
{
    return starstruck_rust_task_runtime_select_next_excluding(
        runtime, held, held_count, task_id_out) != 0U;
}

int starstruck_task_runtime_yield_current(struct starstruck_task_runtime *runtime)
{
    return starstruck_rust_task_runtime_yield_current(runtime) != 0U;
}

int starstruck_task_runtime_block_current(struct starstruck_task_runtime *runtime)
{
    return starstruck_rust_task_runtime_block_current(runtime) != 0U;
}

int starstruck_task_runtime_terminate_current(struct starstruck_task_runtime *runtime)
{
    return starstruck_rust_task_runtime_terminate_current(runtime) != 0U;
}

int starstruck_task_runtime_wake(
    struct starstruck_task_runtime *runtime,
    uint64_t task_id)
{
    return starstruck_rust_task_runtime_wake(runtime, task_id) != 0U;
}

int starstruck_task_runtime_terminate(
    struct starstruck_task_runtime *runtime,
    uint64_t task_id)
{
    return starstruck_rust_task_runtime_terminate(runtime, task_id) != 0U;
}

int starstruck_task_runtime_mark_switched_off(
    struct starstruck_task_runtime *runtime,
    uint64_t task_id)
{
    return starstruck_rust_task_runtime_mark_switched_off(runtime, task_id) != 0U;
}

int starstruck_task_runtime_reap(
    struct starstruck_task_runtime *runtime,
    uint64_t task_id)
{
    return starstruck_rust_task_runtime_reap(runtime, task_id) != 0U;
}

const struct starstruck_x64_task_context *starstruck_task_runtime_context(
    const struct starstruck_task_runtime *runtime,
    uint64_t task_id)
{
    return starstruck_rust_task_runtime_context(runtime, task_id);
}
