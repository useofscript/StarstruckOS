#include "user_process.h"

#include "user_stack.h"

int starstruck_x64_user_process_prepare_with_args(
    struct starstruck_x64_user_process *process,
    struct starstruck_address_space *address_space,
    uint64_t entry,
    uint64_t stack_top,
    const char *const argv[],
    size_t argc,
    const char *const envp[],
    size_t envc,
    uint64_t requested_rflags)
{
    uint64_t stack_pointer;

    /*
     * Reject descriptor and entry errors before writing anything to the user
     * stack. The caller owns the mapped stack and must discard it on any later
     * failure, because a failed copy can leave a partial, unbound image there.
     */
    if (process == NULL || process->initialized != 0U ||
        address_space == NULL ||
        !starstruck_address_space_validate(address_space) ||
        entry < STARSTRUCK_ADDRESS_SPACE_USER_BASE ||
        entry >= STARSTRUCK_ADDRESS_SPACE_USER_LIMIT ||
        !starstruck_address_space_user_range_accessible(
            address_space, entry, 1U,
            STARSTRUCK_VMM_USER_ACCESS_READ |
                STARSTRUCK_VMM_USER_ACCESS_EXECUTE))
        return 0;

    if (!starstruck_x64_user_stack_build(
            address_space, stack_top, argv, argc, envp, envc,
            &stack_pointer))
        return 0;

    return starstruck_x64_user_process_prepare(
        process, address_space, entry, stack_pointer, requested_rflags);
}
