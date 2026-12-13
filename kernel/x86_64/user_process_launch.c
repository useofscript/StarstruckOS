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

int starstruck_x64_user_process_prepare_with_allocated_stack(
    struct starstruck_x64_user_process *process,
    struct starstruck_address_space *address_space,
    uint64_t entry,
    const char *const argv[],
    size_t argc,
    const char *const envp[],
    size_t envc,
    uint64_t requested_rflags)
{
    uint32_t allocated = 0U;
    uint32_t i;

    if (process == NULL || process->initialized != 0U ||
        address_space == NULL ||
        !starstruck_address_space_validate(address_space) ||
        address_space->execution_bindings != 0U ||
        entry < STARSTRUCK_ADDRESS_SPACE_USER_BASE ||
        entry >= STARSTRUCK_ADDRESS_SPACE_USER_LIMIT ||
        !starstruck_address_space_user_range_accessible(
            address_space, entry, 1U,
            STARSTRUCK_VMM_USER_ACCESS_READ |
                STARSTRUCK_VMM_USER_ACCESS_EXECUTE) ||
        starstruck_address_space_user_range_accessible(
            address_space, STARSTRUCK_X64_USER_STACK_GUARD, 1U,
            STARSTRUCK_VMM_USER_ACCESS_READ))
        return 0;

    for (i = 0U; i < STARSTRUCK_X64_USER_STACK_PAGE_COUNT; ++i) {
        uint64_t physical_address;
        uint64_t virtual_address = STARSTRUCK_X64_USER_STACK_BASE +
            (uint64_t)i * STARSTRUCK_VMM_PAGE_SIZE;
        if (!starstruck_address_space_allocate_user_page(
                address_space, virtual_address, &physical_address))
            goto rollback;
        ++allocated;
    }

    if (!starstruck_x64_user_process_prepare_with_args(
            process, address_space, entry, STARSTRUCK_X64_USER_STACK_TOP,
            argv, argc, envp, envc, requested_rflags))
        goto rollback;

    process->owned_stack_base = STARSTRUCK_X64_USER_STACK_BASE;
    process->owned_stack_top = STARSTRUCK_X64_USER_STACK_TOP;
    process->owned_stack_page_count = STARSTRUCK_X64_USER_STACK_PAGE_COUNT;
    process->owns_stack = 1U;
    if (!starstruck_x64_user_process_validate(process)) {
        process->owned_stack_base = 0U;
        process->owned_stack_top = 0U;
        process->owned_stack_page_count = 0U;
        process->owns_stack = 0U;
        (void)starstruck_x64_user_process_destroy(process);
        goto rollback;
    }
    return 1;

rollback:
    while (allocated > 0U) {
        uint64_t virtual_address = STARSTRUCK_X64_USER_STACK_BASE +
            (uint64_t)(allocated - 1U) * STARSTRUCK_VMM_PAGE_SIZE;
        if (!starstruck_address_space_unmap_user_page(
                address_space, virtual_address))
            return 0;
        --allocated;
    }
    return 0;
}
