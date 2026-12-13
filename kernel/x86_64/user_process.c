#include "user_process.h"
#include "scheduler.h"

#include <stddef.h>
#include <stdint.h>

static void clear_process(struct starstruck_x64_user_process *process)
{
    volatile uint8_t *bytes = (volatile uint8_t *)process;
    size_t i;
    for (i = 0U; i < sizeof(*process); ++i)
        bytes[i] = 0U;
}

static int launch_mappings_valid(
    struct starstruck_address_space *address_space,
    uint64_t entry,
    uint64_t stack_pointer)
{
    if (address_space == NULL ||
        !starstruck_address_space_validate(address_space) ||
        entry < STARSTRUCK_ADDRESS_SPACE_USER_BASE ||
        entry >= STARSTRUCK_ADDRESS_SPACE_USER_LIMIT ||
        stack_pointer <= STARSTRUCK_ADDRESS_SPACE_USER_BASE ||
        stack_pointer > STARSTRUCK_ADDRESS_SPACE_USER_LIMIT ||
        (stack_pointer & 0xFULL) != 0U)
        return 0;

    /* Check the actual entry byte, not merely its numeric address shape. */
    if (!starstruck_address_space_user_range_accessible(
            address_space, entry, 1U,
            STARSTRUCK_VMM_USER_ACCESS_READ |
                STARSTRUCK_VMM_USER_ACCESS_EXECUTE))
        return 0;

    /* The byte below the initial stack top must be writable user memory. */
    return starstruck_address_space_user_range_accessible(
        address_space, stack_pointer - 1U, 1U,
        STARSTRUCK_VMM_USER_ACCESS_READ |
            STARSTRUCK_VMM_USER_ACCESS_WRITE);
}

int starstruck_x64_user_process_prepare(
    struct starstruck_x64_user_process *process,
    struct starstruck_address_space *address_space,
    uint64_t entry,
    uint64_t stack_pointer,
    uint64_t requested_rflags)
{
    struct starstruck_x64_user_iret_frame frame;

    if (process == NULL || process->initialized != 0U ||
        !launch_mappings_valid(address_space, entry, stack_pointer))
        return 0;

    if (!starstruck_x64_build_user_iret_frame(
            &frame, entry, stack_pointer, requested_rflags))
        return 0;

    if (!starstruck_address_space_retain(address_space))
        return 0;

    process->address_space = address_space;
    process->initial_frame = frame;
    process->entry = entry;
    process->stack_pointer = stack_pointer;
    process->scheduler = NULL;
    process->scheduler_task_id = STARSTRUCK_X64_USER_PROCESS_INVALID_TASK_ID;
    process->task_bound = 0U;
    process->initialized = 1U;
    return 1;
}

int starstruck_x64_user_process_matches_snapshot(
    const struct starstruck_x64_user_process *process,
    const struct starstruck_x64_user_process *snapshot)
{
    if (process == NULL || snapshot == NULL ||
        process->address_space != snapshot->address_space ||
        process->entry != snapshot->entry ||
        process->stack_pointer != snapshot->stack_pointer ||
        process->scheduler != snapshot->scheduler ||
        process->scheduler_task_id != snapshot->scheduler_task_id ||
        process->task_bound != snapshot->task_bound ||
        process->initialized != snapshot->initialized ||
        process->initial_frame.instruction_pointer !=
            snapshot->initial_frame.instruction_pointer ||
        process->initial_frame.code_segment !=
            snapshot->initial_frame.code_segment ||
        process->initial_frame.rflags != snapshot->initial_frame.rflags ||
        process->initial_frame.stack_pointer !=
            snapshot->initial_frame.stack_pointer ||
        process->initial_frame.stack_segment !=
            snapshot->initial_frame.stack_segment)
        return 0;
    return 1;
}

int starstruck_x64_user_process_validate(
    const struct starstruck_x64_user_process *process)
{
    struct starstruck_x64_user_iret_frame expected;

    if (process == NULL || process->initialized != 1U ||
        process->address_space == NULL || process->task_bound > 1U ||
        (process->task_bound == 0U &&
         (process->scheduler != NULL ||
          process->scheduler_task_id != STARSTRUCK_X64_USER_PROCESS_INVALID_TASK_ID)) ||
        (process->task_bound == 1U &&
         (process->scheduler == NULL ||
          process->scheduler_task_id == STARSTRUCK_X64_USER_PROCESS_INVALID_TASK_ID)) ||
        !launch_mappings_valid(
            process->address_space, process->entry, process->stack_pointer) ||
        !starstruck_x64_build_user_iret_frame(
            &expected,
            process->entry,
            process->stack_pointer,
            process->initial_frame.rflags) ||
        process->initial_frame.instruction_pointer != expected.instruction_pointer ||
        process->initial_frame.code_segment != expected.code_segment ||
        process->initial_frame.rflags != expected.rflags ||
        process->initial_frame.stack_pointer != expected.stack_pointer ||
        process->initial_frame.stack_segment != expected.stack_segment)
        return 0;

    return 1;
}

int starstruck_x64_user_process_can_enter(
    struct starstruck_x64_scheduler *scheduler,
    struct starstruck_x64_user_process *process)
{
    struct starstruck_x64_scheduler_task *task;
    uint64_t stack_end;
    uint64_t expected_rsp0;
    uint64_t current_rsp;

    if (scheduler == NULL || process == NULL ||
        scheduler->initialized == 0U ||
        scheduler->cr3_switching_enabled == 0U ||
        scheduler->tss_configured == 0U || scheduler->tss == NULL ||
        scheduler->current == NULL || scheduler->current_task_id == 0U)
        return 0;

    task = scheduler->current;
    if (task->id != scheduler->current_task_id ||
        task->user_process != process || task->address_space == NULL ||
        process->scheduler != scheduler ||
        process->scheduler_task_id != task->id ||
        process->task_bound != 1U ||
        process->address_space != task->address_space ||
        process->address_space->execution_bindings == 0U ||
        scheduler->active_cr3 !=
            process->address_space->vmm.root_physical_address ||
        !starstruck_address_space_validate(process->address_space) ||
        !starstruck_x64_user_process_matches_snapshot(
            process, &task->user_process_snapshot) ||
        !starstruck_x64_user_process_validate(process) ||
        task->context == NULL ||
        !starstruck_x64_task_context_valid(task->context) ||
        task->context->stack_size <=
            STARSTRUCK_X64_USER_INTERRUPT_STACK_RESERVE ||
        task->context->stack_size -
            STARSTRUCK_X64_USER_INTERRUPT_STACK_RESERVE <
                STARSTRUCK_X64_TASK_CONTEXT_STACK_MINIMUM ||
        task->context->stack_size >
            UINT64_MAX - task->context->stack_base)
        return 0;

    stack_end = task->context->stack_base + task->context->stack_size;
    expected_rsp0 = stack_end;
    __asm__ __volatile__("movq %%rsp, %0" : "=r"(current_rsp));
    if (scheduler->tss->rsp0 != expected_rsp0 ||
        current_rsp < task->context->stack_base ||
        current_rsp >= stack_end - STARSTRUCK_X64_USER_INTERRUPT_STACK_RESERVE)
        return 0;

    return 1;
}

extern void starstruck_x64_user_iret_enter(
    const struct starstruck_x64_user_iret_frame *frame)
    __attribute__((noreturn));

void starstruck_x64_user_process_enter(
    struct starstruck_x64_scheduler *scheduler,
    struct starstruck_x64_user_process *process)
{
    if (!starstruck_x64_user_process_can_enter(scheduler, process)) {
        if (scheduler != NULL && scheduler->current != NULL &&
            scheduler->current->address_space != NULL &&
            scheduler->active_cr3 ==
                scheduler->current->address_space->vmm.root_physical_address)
            starstruck_x64_scheduler_fault_current(scheduler);
        __builtin_trap();
    }

    starstruck_x64_user_iret_enter(&process->initial_frame);
    __builtin_trap();
}

int starstruck_x64_user_process_bind_task(
    struct starstruck_x64_user_process *process,
    struct starstruck_x64_scheduler *scheduler,
    uint64_t task_id)
{
    if (process == NULL || scheduler == NULL ||
        task_id == 0U ||
        task_id == STARSTRUCK_X64_USER_PROCESS_INVALID_TASK_ID ||
        !starstruck_x64_user_process_validate(process) ||
        process->task_bound != 0U ||
        !starstruck_address_space_bind_execution(process->address_space))
        return 0;

    process->scheduler = scheduler;
    process->scheduler_task_id = task_id;
    process->task_bound = 1U;
    return 1;
}

int starstruck_x64_user_process_unbind_task(
    struct starstruck_x64_user_process *process,
    struct starstruck_x64_scheduler *scheduler,
    uint64_t task_id)
{
    if (process == NULL || scheduler == NULL ||
        process->initialized != 1U || process->task_bound != 1U ||
        process->scheduler != scheduler ||
        process->scheduler_task_id != task_id ||
        !starstruck_address_space_unbind_execution(process->address_space))
        return 0;

    process->scheduler = NULL;
    process->scheduler_task_id = STARSTRUCK_X64_USER_PROCESS_INVALID_TASK_ID;
    process->task_bound = 0U;
    return 1;
}

int starstruck_x64_user_process_destroy(
    struct starstruck_x64_user_process *process)
{
    struct starstruck_address_space *address_space;

    if (process == NULL || process->initialized != 1U ||
        process->task_bound != 0U || process->scheduler != NULL ||
        process->scheduler_task_id != STARSTRUCK_X64_USER_PROCESS_INVALID_TASK_ID ||
        process->address_space == NULL)
        return 0;

    address_space = process->address_space;
    if (address_space->reference_count == 1U) {
        if (!starstruck_address_space_destroy(address_space))
            return 0;
    } else if (!starstruck_address_space_release(address_space)) {
        return 0;
    }

    clear_process(process);
    return 1;
}
