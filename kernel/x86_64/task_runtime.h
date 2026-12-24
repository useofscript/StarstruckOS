#ifndef STARSTRUCK_X64_TASK_RUNTIME_H
#define STARSTRUCK_X64_TASK_RUNTIME_H

#include <stddef.h>
#include <stdint.h>

#include "kernel_stack_backing.h"
#include "task_context.h"
#include "task_manager.h"

#define STARSTRUCK_TASK_RUNTIME_MAX_COUNT STARSTRUCK_TASK_MAX_COUNT

struct starstruck_task_runtime_slot {
    struct starstruck_kernel_stack_backing stack;
    struct starstruck_x64_task_context context;
    uint8_t execution_active;
};

/*
 * Resource-owning layer over the lifecycle registry. It prepares contexts and
 * owns guarded kernel stacks, but does not perform CPU context switches.
 * Callers must serialize all operations on one CPU.
 */
struct starstruck_task_runtime {
    struct starstruck_task_manager manager;
    struct starstruck_task_runtime_slot slots[STARSTRUCK_TASK_RUNTIME_MAX_COUNT];
    struct starstruck_vrange_allocator *ranges;
    struct starstruck_pmm *pmm;
    struct starstruck_vmm *vmm;
    uint64_t stack_pages;
};

int starstruck_task_runtime_init(
    struct starstruck_task_runtime *runtime,
    size_t capacity,
    struct starstruck_vrange_allocator *ranges,
    struct starstruck_pmm *pmm,
    struct starstruck_vmm *vmm,
    uint64_t stack_pages);

int starstruck_task_runtime_validate(
    const struct starstruck_task_runtime *runtime);

/*
 * On success, task_id_out receives a READY task with an initialized context
 * and owned stack. If rollback itself fails, the task is retained as ZOMBIE
 * and task_id_out identifies it so starstruck_task_runtime_reap() can retry.
 */
int starstruck_task_runtime_create(
    struct starstruck_task_runtime *runtime,
    starstruck_x64_task_entry entry,
    void *argument,
    starstruck_x64_task_exit on_exit,
    uint64_t *task_id_out);

int starstruck_task_runtime_select_next(
    struct starstruck_task_runtime *runtime,
    uint64_t *task_id_out);
/* As select_next, also skipping the held_count task IDs at held (paused). */
int starstruck_task_runtime_select_next_excluding(
    struct starstruck_task_runtime *runtime,
    const uint64_t *held,
    size_t held_count,
    uint64_t *task_id_out);
int starstruck_task_runtime_yield_current(
    struct starstruck_task_runtime *runtime);
int starstruck_task_runtime_block_current(
    struct starstruck_task_runtime *runtime);
int starstruck_task_runtime_terminate_current(
    struct starstruck_task_runtime *runtime);
int starstruck_task_runtime_wake(
    struct starstruck_task_runtime *runtime,
    uint64_t task_id);
int starstruck_task_runtime_terminate(
    struct starstruck_task_runtime *runtime,
    uint64_t task_id);

/*
 * A scheduler calls this only after context switching onto a different stack.
 * It acknowledges that the task no longer executes on its owned stack.
 */
int starstruck_task_runtime_mark_switched_off(
    struct starstruck_task_runtime *runtime,
    uint64_t task_id);

/* Reap only a ZOMBIE task whose execution_active flag has been cleared. */
int starstruck_task_runtime_reap(
    struct starstruck_task_runtime *runtime,
    uint64_t task_id);

const struct starstruck_x64_task_context *starstruck_task_runtime_context(
    const struct starstruck_task_runtime *runtime,
    uint64_t task_id);

#endif
