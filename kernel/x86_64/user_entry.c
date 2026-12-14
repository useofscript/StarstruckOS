#include "user_process.h"

#include "address_space.h"
#include "scheduler.h"
#include "user_process_state.h"

int starstruck_x64_user_process_can_enter(
    struct starstruck_x64_scheduler *scheduler,
    struct starstruck_x64_user_process *process)
{
    const struct starstruck_x64_user_process_state *state =
        starstruck_x64_user_process_state_const(process);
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
        state->scheduler != scheduler ||
        state->scheduler_task_id != task->id ||
        state->task_bound != 1U ||
        state->address_space != task->address_space ||
        state->address_space->execution_bindings == 0U ||
        scheduler->active_cr3 !=
            state->address_space->vmm.root_physical_address ||
        !starstruck_address_space_validate(state->address_space) ||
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

    starstruck_x64_user_iret_enter(
        &starstruck_x64_user_process_state(process)->initial_frame);
    __builtin_trap();
}


/*
 * Scheduler trampoline for a prepared user process. The scheduler has already
 * bound the descriptor and activated its address space before this callback
 * runs; the explicit entry check then performs the CPL0-to-CPL3 IRETQ.
 */
static uint64_t user_process_scheduler_entry(void *argument)
{
    struct starstruck_x64_user_process *process =
        (struct starstruck_x64_user_process *)argument;

    if (process == NULL ||
        starstruck_x64_user_process_state(process)->scheduler == NULL)
        __builtin_trap();

    starstruck_x64_user_process_enter(
        starstruck_x64_user_process_state(process)->scheduler, process);
}

int starstruck_x64_user_process_schedule(
    struct starstruck_x64_scheduler *scheduler,
    struct starstruck_x64_user_process *process,
    uint64_t *task_id_out)
{
    return starstruck_x64_scheduler_create_user_process(
        scheduler, process, user_process_scheduler_entry,
        process, task_id_out);
}
