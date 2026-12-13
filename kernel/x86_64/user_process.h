#ifndef STARSTRUCK_X86_64_USER_PROCESS_H
#define STARSTRUCK_X86_64_USER_PROCESS_H

#include <stddef.h>
#include <stdint.h>

#include "address_space.h"
#include "user_iret_frame.h"

struct starstruck_x64_scheduler;

#define STARSTRUCK_X64_USER_PROCESS_INVALID_TASK_ID UINT64_MAX

/*
 * Kernel-owned launch metadata for a ring-3 process. Preparing or binding the
 * descriptor does not enter ring 3; an explicit user_process_enter call is
 * required. Callers must zero-initialize it before the first prepare operation.
 */
struct starstruck_x64_user_process {
    struct starstruck_address_space *address_space;
    struct starstruck_x64_user_iret_frame initial_frame;
    uint64_t entry;
    uint64_t stack_pointer;
    struct starstruck_x64_scheduler *scheduler;
    uint64_t scheduler_task_id;
    uint8_t task_bound;
    uint8_t initialized;
};

/*
 * Validate executable entry and writable stack mappings in one trusted
 * address space, retain that address space, and build a sanitized IRETQ frame.
 * The stack pointer is the initial top-of-stack and must be 16-byte aligned.
 */
int starstruck_x64_user_process_prepare(
    struct starstruck_x64_user_process *process,
    struct starstruck_address_space *address_space,
    uint64_t entry,
    uint64_t stack_pointer,
    uint64_t requested_rflags);

/*
 * Build argv/envp on an already-mapped writable user stack, then prepare the
 * process descriptor. The stack region must be discarded/cleared by the caller
 * if this operation fails after stack construction has begun. This prepares
 * launch metadata only; it does not bind a task or enter ring 3.
 */
int starstruck_x64_user_process_prepare_with_args(
    struct starstruck_x64_user_process *process,
    struct starstruck_address_space *address_space,
    uint64_t entry,
    uint64_t stack_top,
    const char *const argv[],
    size_t argc,
    const char *const envp[],
    size_t envc,
    uint64_t requested_rflags);

/* Revalidate launch mappings and the immutable privilege-transition frame. */
int starstruck_x64_user_process_matches_snapshot(
    const struct starstruck_x64_user_process *process,
    const struct starstruck_x64_user_process *snapshot);
int starstruck_x64_user_process_validate(
    const struct starstruck_x64_user_process *process);
/* Read-only accessors for scheduler and syscall subsystems. */
struct starstruck_address_space *starstruck_x64_user_process_address_space(
    const struct starstruck_x64_user_process *process);
int starstruck_x64_user_process_is_bound_to(
    const struct starstruck_x64_user_process *process,
    const struct starstruck_x64_scheduler *scheduler,
    uint64_t task_id);
int starstruck_x64_user_process_is_unbound(
    const struct starstruck_x64_user_process *process);

/*
 * Bind a prepared process to a scheduler-owned kernel task. Binding alone does
 * not enter ring 3; the kernel entry callback must explicitly call
 * user_process_enter when the launch path is ready.
 */
int starstruck_x64_user_process_bind_task(
    struct starstruck_x64_user_process *process,
    struct starstruck_x64_scheduler *scheduler,
    uint64_t task_id);

/* Clear a task binding after the scheduler has safely reaped that task. */
int starstruck_x64_user_process_unbind_task(
    struct starstruck_x64_user_process *process,
    struct starstruck_x64_scheduler *scheduler,
    uint64_t task_id);

/* Validate the complete scheduler, CR3, TSS, and process launch contract. */
int starstruck_x64_user_process_can_enter(
    struct starstruck_x64_scheduler *scheduler,
    struct starstruck_x64_user_process *process);

/* Perform the non-returning CPL0-to-CPL3 IRETQ transition. */
void starstruck_x64_user_process_enter(
    struct starstruck_x64_scheduler *scheduler,
    struct starstruck_x64_user_process *process) __attribute__((noreturn));

/* Release the retained address-space reference and clear the descriptor. */
int starstruck_x64_user_process_destroy(
    struct starstruck_x64_user_process *process);

#endif
