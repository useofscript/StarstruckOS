#ifndef STARSTRUCK_X86_64_USER_PROCESS_H
#define STARSTRUCK_X86_64_USER_PROCESS_H

#include <stddef.h>
#include <stdint.h>

#include "address_space.h"
#include "user_iret_frame.h"

struct starstruck_x64_scheduler;
struct starstruck_handle_table;

#define STARSTRUCK_X64_USER_PROCESS_INVALID_TASK_ID UINT64_MAX
#define STARSTRUCK_X64_USER_STACK_PAGE_COUNT 2U
#define STARSTRUCK_X64_USER_STACK_BYTES \
    ((uint64_t)STARSTRUCK_X64_USER_STACK_PAGE_COUNT * STARSTRUCK_VMM_PAGE_SIZE)
#define STARSTRUCK_X64_USER_STACK_TOP STARSTRUCK_ADDRESS_SPACE_USER_LIMIT
#define STARSTRUCK_X64_USER_STACK_BASE \
    (STARSTRUCK_X64_USER_STACK_TOP - STARSTRUCK_X64_USER_STACK_BYTES)
#define STARSTRUCK_X64_USER_STACK_GUARD \
    (STARSTRUCK_X64_USER_STACK_BASE - STARSTRUCK_VMM_PAGE_SIZE)

/*
 * Kernel-owned launch metadata for a ring-3 process. Preparing or binding the
 * descriptor does not enter ring 3; an explicit user_process_enter call is
 * required. Callers must zero-initialize it before the first prepare operation.
 *
 * The contents are private. Callers may declare, zero-initialize, copy and
 * pass a descriptor, but must read and change it only through the functions
 * below. The layout lives in user_process_state.h, which only the lifecycle
 * implementation may include (enforced by `make test-x64-user-process-private`).
 */
#define STARSTRUCK_X64_USER_PROCESS_STORAGE_BYTES 120U

struct starstruck_x64_user_process {
    _Alignas(8) uint8_t opaque[STARSTRUCK_X64_USER_PROCESS_STORAGE_BYTES];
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

/*
 * Allocate a two-page process-owned user stack at the top of the user window.
 * The immediately lower page remains unmapped as a stack-overflow guard.
 * Allocation is rolled back if argument construction or process preparation
 * fails. The process releases these pages when it is destroyed.
 */
int starstruck_x64_user_process_prepare_with_allocated_stack(
    struct starstruck_x64_user_process *process,
    struct starstruck_address_space *address_space,
    uint64_t entry,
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
 * Non-zero once a prepare call has succeeded and until destroy clears the
 * descriptor. This reads the lifecycle flag only; it does not validate.
 */
int starstruck_x64_user_process_is_prepared(
    const struct starstruck_x64_user_process *process);

/*
 * Record that a prepared, unbound process owns the standard two-page stack at
 * the top of the user window (already mapped by the caller), so destroy
 * releases those pages. Fails, leaving ownership unchanged, unless the
 * resulting descriptor validates.
 */
int starstruck_x64_user_process_adopt_owned_stack(
    struct starstruck_x64_user_process *process);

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

/*
 * Create a scheduler task whose entry trampoline performs the validated
 * CPL0-to-CPL3 transition. The process descriptor must remain alive until the
 * task is reaped. The transition occurs when the scheduler runs the task.
 */
int starstruck_x64_user_process_schedule(
    struct starstruck_x64_scheduler *scheduler,
    struct starstruck_x64_user_process *process,
    uint64_t *task_id_out);

/* Perform the non-returning CPL0-to-CPL3 IRETQ transition. */
void starstruck_x64_user_process_enter(
    struct starstruck_x64_scheduler *scheduler,
    struct starstruck_x64_user_process *process) __attribute__((noreturn));

/*
 * Give a prepared, unbound process its handle table (see handle_table.h and
 * docs/architecture/handles.md). The table must be valid and empty, and the
 * caller keeps the storage alive until the process is destroyed. A process
 * has at most one table; it cannot be swapped once attached.
 */
int starstruck_x64_user_process_attach_handles(
    struct starstruck_x64_user_process *process,
    struct starstruck_handle_table *table);

/* The attached handle table, or NULL if none is attached. */
struct starstruck_handle_table *starstruck_x64_user_process_handles(
    const struct starstruck_x64_user_process *process);

/*
 * Process teardown: close every open handle, calling `release` once per
 * handle with its kind and object so the caller can drop the kernel object's
 * reference. Succeeds (returns 1) with no table attached or an empty table.
 * Returns 0 if `release` is NULL, the process is still bound to a scheduler
 * task, or the table fails validation.
 */
int starstruck_x64_user_process_close_handles(
    struct starstruck_x64_user_process *process,
    void (*release)(void *context, uint32_t kind, uint32_t object),
    void *context);

/*
 * Release the retained address-space reference and clear the descriptor.
 * Refuses while the attached handle table still has open handles, so object
 * references can never leak: close them first with
 * starstruck_x64_user_process_close_handles.
 */
int starstruck_x64_user_process_destroy(
    struct starstruck_x64_user_process *process);

#endif
