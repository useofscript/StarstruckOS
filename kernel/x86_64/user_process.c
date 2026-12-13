#include "user_process.h"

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
    process->owned_stack_base = 0U;
    process->owned_stack_top = 0U;
    process->owned_stack_page_count = 0U;
    process->owns_stack = 0U;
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
        process->owned_stack_base != snapshot->owned_stack_base ||
        process->owned_stack_top != snapshot->owned_stack_top ||
        process->owned_stack_page_count != snapshot->owned_stack_page_count ||
        process->owns_stack != snapshot->owns_stack ||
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
        process->owns_stack > 1U ||
        (process->owns_stack == 0U &&
         (process->owned_stack_base != 0U ||
          process->owned_stack_top != 0U ||
          process->owned_stack_page_count != 0U)) ||
        (process->owns_stack == 1U &&
         (process->owned_stack_base != STARSTRUCK_X64_USER_STACK_BASE ||
          process->owned_stack_top != STARSTRUCK_X64_USER_STACK_TOP ||
          process->owned_stack_page_count != STARSTRUCK_X64_USER_STACK_PAGE_COUNT ||
          process->stack_pointer < process->owned_stack_base ||
          process->stack_pointer >= process->owned_stack_top ||
          !starstruck_address_space_user_range_accessible(
              process->address_space,
              process->owned_stack_base,
              (size_t)STARSTRUCK_X64_USER_STACK_BYTES,
              STARSTRUCK_VMM_USER_ACCESS_READ |
                  STARSTRUCK_VMM_USER_ACCESS_WRITE) ||
          starstruck_address_space_user_range_accessible(
              process->address_space,
              STARSTRUCK_X64_USER_STACK_GUARD,
              1U,
              STARSTRUCK_VMM_USER_ACCESS_READ))) ||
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

struct starstruck_address_space *starstruck_x64_user_process_address_space(
    const struct starstruck_x64_user_process *process)
{
    if (!starstruck_x64_user_process_validate(process))
        return NULL;
    return process->address_space;
}

int starstruck_x64_user_process_is_bound_to(
    const struct starstruck_x64_user_process *process,
    const struct starstruck_x64_scheduler *scheduler,
    uint64_t task_id)
{
    return scheduler != NULL &&
        task_id != STARSTRUCK_X64_USER_PROCESS_INVALID_TASK_ID &&
        starstruck_x64_user_process_validate(process) &&
        process->task_bound == 1U &&
        process->scheduler == scheduler &&
        process->scheduler_task_id == task_id;
}

int starstruck_x64_user_process_is_unbound(
    const struct starstruck_x64_user_process *process)
{
    return starstruck_x64_user_process_validate(process) &&
        process->task_bound == 0U &&
        process->scheduler == NULL &&
        process->scheduler_task_id ==
            STARSTRUCK_X64_USER_PROCESS_INVALID_TASK_ID;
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
        process->address_space == NULL ||
        !starstruck_x64_user_process_validate(process))
        return 0;

    address_space = process->address_space;
    if (address_space->reference_count == 1U) {
        /* Destroying the final address-space reference reclaims every mapping. */
        if (!starstruck_address_space_destroy(address_space))
            return 0;
    } else {
        size_t i;
        if (address_space->execution_bindings != 0U)
            return 0;
        if (process->owns_stack == 1U) {
            /* Preflight every owned frame before changing the mapping set. */
            for (i = 0U; i < process->owned_stack_page_count; ++i) {
                uint64_t address = process->owned_stack_base +
                    (uint64_t)i * STARSTRUCK_VMM_PAGE_SIZE;
                size_t j;
                int found = 0;
                for (j = 0U; j < address_space->mapping_count; ++j) {
                    const struct starstruck_address_space_mapping *mapping =
                        &address_space->mappings[j];
                    uint32_t references, pins;
                    if (mapping->virtual_address != address)
                        continue;
                    if (!starstruck_pmm_frame_metadata_get(
                            address_space->pmm, mapping->physical_address,
                            &references, &pins) ||
                        references != 2U || pins != 0U)
                        return 0;
                    found = 1;
                    break;
                }
                if (!found)
                    return 0;
            }
            for (i = process->owned_stack_page_count; i > 0U; --i) {
                uint64_t address = process->owned_stack_base +
                    (uint64_t)(i - 1U) * STARSTRUCK_VMM_PAGE_SIZE;
                if (!starstruck_address_space_unmap_user_page(
                        address_space, address))
                    return 0;
            }
        }
        if (!starstruck_address_space_release(address_space))
            return 0;
    }

    clear_process(process);
    return 1;
}
