#include "user_process_elf_launch.h"

#include "handle_table.h"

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
        if (!starstruck_x64_user_elf_unload(
                address_space, image, image_size))
            return STARSTRUCK_X64_USER_PROCESS_ELF_LAUNCH_ERROR_CLEANUP;
        return STARSTRUCK_X64_USER_PROCESS_ELF_LAUNCH_ERROR_PROCESS;
    }

    /* Give the program its own empty handle table before it can run. */
    if (handles != NULL &&
        (starstruck_rust_handle_table_init(handles) != STARSTRUCK_HANDLE_OK ||
         !starstruck_x64_user_process_attach_handles(process, handles))) {
        if (!starstruck_x64_user_process_destroy(process) ||
            !starstruck_x64_user_elf_unload(address_space, image, image_size))
            return STARSTRUCK_X64_USER_PROCESS_ELF_LAUNCH_ERROR_CLEANUP;
        return STARSTRUCK_X64_USER_PROCESS_ELF_LAUNCH_ERROR_HANDLES;
    }

    if (!starstruck_x64_user_process_schedule(
            scheduler, process, &task_id)) {
        if (starstruck_x64_user_process_is_prepared(process) &&
            !starstruck_x64_user_process_destroy(process))
            return STARSTRUCK_X64_USER_PROCESS_ELF_LAUNCH_ERROR_CLEANUP;
        if (!starstruck_x64_user_elf_unload(
                address_space, image, image_size))
            return STARSTRUCK_X64_USER_PROCESS_ELF_LAUNCH_ERROR_CLEANUP;
        return STARSTRUCK_X64_USER_PROCESS_ELF_LAUNCH_ERROR_SCHEDULE;
    }

    if (task_id == STARSTRUCK_X64_USER_PROCESS_INVALID_TASK_ID)
        return STARSTRUCK_X64_USER_PROCESS_ELF_LAUNCH_ERROR_CLEANUP;

    *task_id_out = task_id;
    return STARSTRUCK_X64_USER_PROCESS_ELF_LAUNCH_OK;
}
