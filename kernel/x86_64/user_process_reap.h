#ifndef STARSTRUCK_X64_USER_PROCESS_REAP_H
#define STARSTRUCK_X64_USER_PROCESS_REAP_H

#include <stdint.h>

#include "scheduler.h"
#include "user_process.h"

enum starstruck_x64_user_process_reap_result {
    STARSTRUCK_X64_USER_PROCESS_REAP_OK = 0,
    /* Bad arguments, or the process is not bound to this task. Nothing changed. */
    STARSTRUCK_X64_USER_PROCESS_REAP_ERROR_ARGUMENT = 1,
    /* The task is still running or cannot be reaped yet. Nothing changed. */
    STARSTRUCK_X64_USER_PROCESS_REAP_ERROR_RUNNING = 2,
    /* The task was reaped, but its handles could not be closed. */
    STARSTRUCK_X64_USER_PROCESS_REAP_ERROR_HANDLES = 3,
    /* The task was reaped and handles closed, but the descriptor stays. */
    STARSTRUCK_X64_USER_PROCESS_REAP_ERROR_DESTROY = 4
};

/*
 * Finish a user process whose scheduler task has ended (exit or fault), in
 * ownership order:
 *
 *   1. read its exit status, if it exited with one,
 *   2. reap the scheduler task (drops the execution binding and pins),
 *   3. close every open handle, calling `release` once per handle so the
 *      owner can drop the kernel object's reference,
 *   4. destroy the descriptor (drops its address-space reference).
 *
 * Everything that can be checked is checked before step 2, so an ARGUMENT or
 * RUNNING result leaves the process, its task and its handles untouched.
 * `release` may be NULL only if the process has no open handles.
 * `status_out` and `status_valid_out` are optional; *status_valid_out is 1
 * only when the task exited through the exit system call.
 *
 * Must be called from scheduler context (no task running), like
 * starstruck_x64_scheduler_reap.
 */
int starstruck_x64_user_process_reap(
    struct starstruck_x64_scheduler *scheduler,
    struct starstruck_x64_user_process *process,
    uint64_t task_id,
    void (*release)(void *context, uint32_t kind, uint32_t object),
    void *context,
    uint64_t *status_out,
    int *status_valid_out);

#endif
