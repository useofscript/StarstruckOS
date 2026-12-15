#include "user_process_reap.h"

#include "handle_table.h"

int starstruck_x64_user_process_reap(
    struct starstruck_x64_scheduler *scheduler,
    struct starstruck_x64_user_process *process,
    uint64_t task_id,
    void (*release)(void *context, uint32_t kind, uint32_t object),
    void *context,
    uint64_t *status_out,
    int *status_valid_out)
{
    struct starstruck_handle_table *handles;
    uint64_t status = 0U;
    int status_valid;

    if (status_valid_out != NULL)
        *status_valid_out = 0;
    if (scheduler == NULL || process == NULL ||
        task_id == STARSTRUCK_X64_USER_PROCESS_INVALID_TASK_ID ||
        !starstruck_x64_user_process_is_bound_to(process, scheduler, task_id))
        return STARSTRUCK_X64_USER_PROCESS_REAP_ERROR_ARGUMENT;

    /* Check the handles now, so a bad table never strands a reaped task. */
    handles = starstruck_x64_user_process_handles(process);
    if (handles != NULL) {
        int32_t live = starstruck_rust_handle_table_validate(handles);
        if (live < 0 || (live > 0 && release == NULL))
            return STARSTRUCK_X64_USER_PROCESS_REAP_ERROR_ARGUMENT;
    }

    status_valid = starstruck_x64_scheduler_get_exit_status(
        scheduler, task_id, &status);

    /* Refuses without side effects while the task's stack is still live. */
    if (!starstruck_x64_scheduler_reap(scheduler, task_id))
        return STARSTRUCK_X64_USER_PROCESS_REAP_ERROR_RUNNING;

    if (status_valid) {
        if (status_out != NULL)
            *status_out = status;
        if (status_valid_out != NULL)
            *status_valid_out = 1;
    }

    if (handles != NULL &&
        !starstruck_x64_user_process_close_handles(process, release, context))
        return STARSTRUCK_X64_USER_PROCESS_REAP_ERROR_HANDLES;

    if (!starstruck_x64_user_process_destroy(process))
        return STARSTRUCK_X64_USER_PROCESS_REAP_ERROR_DESTROY;
    return STARSTRUCK_X64_USER_PROCESS_REAP_OK;
}
