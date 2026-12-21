#include "user_process_elf_launch.h"

#include "handle_table.h"

/* Put the caller's objects into the fresh table, in order. */
static int insert_initial_handles(
    struct starstruck_handle_table *handles,
    const struct starstruck_x64_launch_handle *initial_handles,
    size_t initial_handle_count)
{
    size_t i;
    for (i = 0U; i < initial_handle_count; ++i) {
        uint32_t handle = 0U;
        if (initial_handles[i].rights > 0xFFU ||
            starstruck_rust_handle_insert(handles, initial_handles[i].kind,
                initial_handles[i].rights, initial_handles[i].object,
                &handle) != STARSTRUCK_HANDLE_OK)
            return 0;
    }
    return 1;
}

/* Empty the table without releasing: the references go back to the caller. */
static void return_initial_handles(
    struct starstruck_handle_table *handles, size_t initial_handle_count)
{
    if (handles != NULL && initial_handle_count != 0U)
        (void)starstruck_rust_handle_table_init(handles);
}

int starstruck_x64_user_process_launch_elf(
    struct starstruck_x64_scheduler *scheduler,
    struct starstruck_x64_user_process *process,
    struct starstruck_handle_table *handles,
    struct starstruck_address_space *address_space,
    const void *image,
    size_t image_size,
    const char *const argv[],
    size_t argc,
    const char *const envp[],
    size_t envc,
    uint64_t requested_rflags,
    const struct starstruck_x64_launch_handle *initial_handles,
    size_t initial_handle_count,
    uint64_t *task_id_out)
{
    uint64_t entry_point = 0U;
    uint64_t task_id = STARSTRUCK_X64_USER_PROCESS_INVALID_TASK_ID;
    int result;

    if (task_id_out == NULL)
        return STARSTRUCK_X64_USER_PROCESS_ELF_LAUNCH_ERROR_ARGUMENT;
    *task_id_out = STARSTRUCK_X64_USER_PROCESS_INVALID_TASK_ID;

    if (scheduler == NULL || process == NULL || address_space == NULL ||
        image == NULL || image_size == 0U || starstruck_x64_user_process_is_prepared(process) ||
        (initial_handle_count != 0U &&
         (handles == NULL || initial_handles == NULL)) ||
        !starstruck_address_space_validate(address_space) ||
        address_space->execution_bindings != 0U)
        return STARSTRUCK_X64_USER_PROCESS_ELF_LAUNCH_ERROR_ARGUMENT;

    result = starstruck_x64_user_elf_load(
        address_space, image, image_size, &entry_point);
    if (result != STARSTRUCK_X64_USER_ELF_OK)
        return STARSTRUCK_X64_USER_PROCESS_ELF_LAUNCH_ERROR_ELF;

    if (!starstruck_x64_user_process_prepare_with_allocated_stack(
            process, address_space, entry_point,
            argv, argc, envp, envc, requested_rflags)) {
        if (starstruck_x64_user_elf_unload(
                address_space, image, image_size) != STARSTRUCK_X64_USER_ELF_OK)
            return STARSTRUCK_X64_USER_PROCESS_ELF_LAUNCH_ERROR_CLEANUP;
        return STARSTRUCK_X64_USER_PROCESS_ELF_LAUNCH_ERROR_PROCESS;
    }

    /* Give the program its own empty handle table before it can run. */
    if (handles != NULL &&
        (starstruck_rust_handle_table_init(handles) != STARSTRUCK_HANDLE_OK ||
         /* attach takes only an empty table; the process cannot run yet. */
         !starstruck_x64_user_process_attach_handles(process, handles) ||
         !insert_initial_handles(handles, initial_handles, initial_handle_count))) {
        return_initial_handles(handles, initial_handle_count);
        if (!starstruck_x64_user_process_destroy(process) ||
            starstruck_x64_user_elf_unload(
                address_space, image, image_size) != STARSTRUCK_X64_USER_ELF_OK)
            return STARSTRUCK_X64_USER_PROCESS_ELF_LAUNCH_ERROR_CLEANUP;
        return STARSTRUCK_X64_USER_PROCESS_ELF_LAUNCH_ERROR_HANDLES;
    }

    if (!starstruck_x64_user_process_schedule(
            scheduler, process, &task_id)) {
        return_initial_handles(handles, initial_handle_count);
        if (starstruck_x64_user_process_is_prepared(process) &&
            !starstruck_x64_user_process_destroy(process))
            return STARSTRUCK_X64_USER_PROCESS_ELF_LAUNCH_ERROR_CLEANUP;
        if (starstruck_x64_user_elf_unload(
                address_space, image, image_size) != STARSTRUCK_X64_USER_ELF_OK)
            return STARSTRUCK_X64_USER_PROCESS_ELF_LAUNCH_ERROR_CLEANUP;
        return STARSTRUCK_X64_USER_PROCESS_ELF_LAUNCH_ERROR_SCHEDULE;
    }

    if (task_id == STARSTRUCK_X64_USER_PROCESS_INVALID_TASK_ID)
        return STARSTRUCK_X64_USER_PROCESS_ELF_LAUNCH_ERROR_CLEANUP;

    *task_id_out = task_id;
    return STARSTRUCK_X64_USER_PROCESS_ELF_LAUNCH_OK;
}
