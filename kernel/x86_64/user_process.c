#include "user_process.h"
#include "user_process_state.h"
#include "handle_table.h"

#include <stddef.h>
#include <stdint.h>

/* Private views of the opaque descriptor (see user_process_state.h). */
#define STATE(process) starstruck_x64_user_process_state(process)
#define CSTATE(process) starstruck_x64_user_process_state_const(process)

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

    if (process == NULL || STATE(process)->initialized != 0U ||
        !launch_mappings_valid(address_space, entry, stack_pointer))
        return 0;

    if (!starstruck_x64_build_user_iret_frame(
            &frame, entry, stack_pointer, requested_rflags))
        return 0;

    if (!starstruck_address_space_retain(address_space))
        return 0;

    STATE(process)->address_space = address_space;
    STATE(process)->handles = NULL;
    STATE(process)->initial_frame = frame;
    STATE(process)->entry = entry;
    STATE(process)->stack_pointer = stack_pointer;
    STATE(process)->owned_stack_base = 0U;
    STATE(process)->owned_stack_top = 0U;
    STATE(process)->owned_stack_page_count = 0U;
    STATE(process)->owns_stack = 0U;
    STATE(process)->scheduler = NULL;
    STATE(process)->scheduler_task_id = STARSTRUCK_X64_USER_PROCESS_INVALID_TASK_ID;
    STATE(process)->task_bound = 0U;
    STATE(process)->initialized = 1U;
    return 1;
}

int starstruck_x64_user_process_matches_snapshot(
    const struct starstruck_x64_user_process *process,
    const struct starstruck_x64_user_process *snapshot)
{
    if (process == NULL || snapshot == NULL ||
        CSTATE(process)->address_space != CSTATE(snapshot)->address_space ||
        CSTATE(process)->handles != CSTATE(snapshot)->handles ||
        CSTATE(process)->entry != CSTATE(snapshot)->entry ||
        CSTATE(process)->stack_pointer != CSTATE(snapshot)->stack_pointer ||
        CSTATE(process)->owned_stack_base != CSTATE(snapshot)->owned_stack_base ||
        CSTATE(process)->owned_stack_top != CSTATE(snapshot)->owned_stack_top ||
        CSTATE(process)->owned_stack_page_count != CSTATE(snapshot)->owned_stack_page_count ||
        CSTATE(process)->owns_stack != CSTATE(snapshot)->owns_stack ||
        CSTATE(process)->scheduler != CSTATE(snapshot)->scheduler ||
        CSTATE(process)->scheduler_task_id != CSTATE(snapshot)->scheduler_task_id ||
        CSTATE(process)->task_bound != CSTATE(snapshot)->task_bound ||
        CSTATE(process)->initialized != CSTATE(snapshot)->initialized ||
        CSTATE(process)->initial_frame.instruction_pointer !=
            CSTATE(snapshot)->initial_frame.instruction_pointer ||
        CSTATE(process)->initial_frame.code_segment !=
            CSTATE(snapshot)->initial_frame.code_segment ||
        CSTATE(process)->initial_frame.rflags != CSTATE(snapshot)->initial_frame.rflags ||
        CSTATE(process)->initial_frame.stack_pointer !=
            CSTATE(snapshot)->initial_frame.stack_pointer ||
        CSTATE(process)->initial_frame.stack_segment !=
            CSTATE(snapshot)->initial_frame.stack_segment)
        return 0;
    return 1;
}

int starstruck_x64_user_process_validate(
    const struct starstruck_x64_user_process *process)
{
    struct starstruck_x64_user_iret_frame expected;

    if (process == NULL || CSTATE(process)->initialized != 1U ||
        CSTATE(process)->address_space == NULL || CSTATE(process)->task_bound > 1U ||
        (CSTATE(process)->task_bound == 0U &&
         (CSTATE(process)->scheduler != NULL ||
          CSTATE(process)->scheduler_task_id != STARSTRUCK_X64_USER_PROCESS_INVALID_TASK_ID)) ||
        (CSTATE(process)->task_bound == 1U &&
         (CSTATE(process)->scheduler == NULL ||
          CSTATE(process)->scheduler_task_id == STARSTRUCK_X64_USER_PROCESS_INVALID_TASK_ID)) ||
        CSTATE(process)->owns_stack > 1U ||
        (CSTATE(process)->owns_stack == 0U &&
         (CSTATE(process)->owned_stack_base != 0U ||
          CSTATE(process)->owned_stack_top != 0U ||
          CSTATE(process)->owned_stack_page_count != 0U)) ||
        (CSTATE(process)->owns_stack == 1U &&
         (CSTATE(process)->owned_stack_base != STARSTRUCK_X64_USER_STACK_BASE ||
          CSTATE(process)->owned_stack_top != STARSTRUCK_X64_USER_STACK_TOP ||
          CSTATE(process)->owned_stack_page_count != STARSTRUCK_X64_USER_STACK_PAGE_COUNT ||
          CSTATE(process)->stack_pointer < CSTATE(process)->owned_stack_base ||
          CSTATE(process)->stack_pointer >= CSTATE(process)->owned_stack_top ||
          !starstruck_address_space_user_range_accessible(
              CSTATE(process)->address_space,
              CSTATE(process)->owned_stack_base,
              (size_t)STARSTRUCK_X64_USER_STACK_BYTES,
              STARSTRUCK_VMM_USER_ACCESS_READ |
                  STARSTRUCK_VMM_USER_ACCESS_WRITE) ||
          starstruck_address_space_user_range_accessible(
              CSTATE(process)->address_space,
              STARSTRUCK_X64_USER_STACK_GUARD,
              1U,
              STARSTRUCK_VMM_USER_ACCESS_READ))) ||
        !launch_mappings_valid(
            CSTATE(process)->address_space, CSTATE(process)->entry, CSTATE(process)->stack_pointer) ||
        !starstruck_x64_build_user_iret_frame(
            &expected,
            CSTATE(process)->entry,
            CSTATE(process)->stack_pointer,
            CSTATE(process)->initial_frame.rflags) ||
        CSTATE(process)->initial_frame.instruction_pointer != expected.instruction_pointer ||
        CSTATE(process)->initial_frame.code_segment != expected.code_segment ||
        CSTATE(process)->initial_frame.rflags != expected.rflags ||
        CSTATE(process)->initial_frame.stack_pointer != expected.stack_pointer ||
        CSTATE(process)->initial_frame.stack_segment != expected.stack_segment)
        return 0;

    return 1;
}

struct starstruck_address_space *starstruck_x64_user_process_address_space(
    const struct starstruck_x64_user_process *process)
{
    if (!starstruck_x64_user_process_validate(process))
        return NULL;
    return CSTATE(process)->address_space;
}

int starstruck_x64_user_process_is_bound_to(
    const struct starstruck_x64_user_process *process,
    const struct starstruck_x64_scheduler *scheduler,
    uint64_t task_id)
{
    return scheduler != NULL &&
        task_id != STARSTRUCK_X64_USER_PROCESS_INVALID_TASK_ID &&
        starstruck_x64_user_process_validate(process) &&
        CSTATE(process)->task_bound == 1U &&
        CSTATE(process)->scheduler == scheduler &&
        CSTATE(process)->scheduler_task_id == task_id;
}

int starstruck_x64_user_process_is_unbound(
    const struct starstruck_x64_user_process *process)
{
    return starstruck_x64_user_process_validate(process) &&
        CSTATE(process)->task_bound == 0U &&
        CSTATE(process)->scheduler == NULL &&
        CSTATE(process)->scheduler_task_id ==
            STARSTRUCK_X64_USER_PROCESS_INVALID_TASK_ID;
}

int starstruck_x64_user_process_is_prepared(
    const struct starstruck_x64_user_process *process)
{
    return process != NULL && CSTATE(process)->initialized != 0U;
}

int starstruck_x64_user_process_adopt_owned_stack(
    struct starstruck_x64_user_process *process)
{
    if (!starstruck_x64_user_process_is_unbound(process) ||
        STATE(process)->owns_stack != 0U)
        return 0;

    STATE(process)->owned_stack_base = STARSTRUCK_X64_USER_STACK_BASE;
    STATE(process)->owned_stack_top = STARSTRUCK_X64_USER_STACK_TOP;
    STATE(process)->owned_stack_page_count =
        STARSTRUCK_X64_USER_STACK_PAGE_COUNT;
    STATE(process)->owns_stack = 1U;
    if (!starstruck_x64_user_process_validate(process)) {
        STATE(process)->owned_stack_base = 0U;
        STATE(process)->owned_stack_top = 0U;
        STATE(process)->owned_stack_page_count = 0U;
        STATE(process)->owns_stack = 0U;
        return 0;
    }
    return 1;
}

/*
 * The pages the initial IRETQ frame points at: the page holding the first
 * instruction and the page holding the first stack slot below RSP. W^X keeps
 * them distinct (one is executable, the other writable).
 */
static uint64_t initial_code_page(
    const struct starstruck_x64_user_process_state *state)
{
    return state->entry & ~(STARSTRUCK_VMM_PAGE_SIZE - 1U);
}

static uint64_t initial_stack_page(
    const struct starstruck_x64_user_process_state *state)
{
    return (state->stack_pointer - 1U) & ~(STARSTRUCK_VMM_PAGE_SIZE - 1U);
}

int starstruck_x64_user_process_bind_task(
    struct starstruck_x64_user_process *process,
    struct starstruck_x64_scheduler *scheduler,
    uint64_t task_id)
{
    struct starstruck_address_space *space;
    uint64_t code_page, stack_page;

    if (process == NULL || scheduler == NULL ||
        task_id == 0U ||
        task_id == STARSTRUCK_X64_USER_PROCESS_INVALID_TASK_ID ||
        !starstruck_x64_user_process_validate(process) ||
        STATE(process)->task_bound != 0U)
        return 0;

    space = STATE(process)->address_space;
    code_page = initial_code_page(STATE(process));
    stack_page = initial_stack_page(STATE(process));
    if (code_page == stack_page ||
        !starstruck_address_space_bind_execution(space))
        return 0;

    /*
     * Pin the frames behind the initial frame's code and stack pages for as
     * long as a scheduler task owns this process. The binding above already
     * freezes the mapping layout; the pins also stop the physical allocator
     * from freeing or reusing these frames through any other path.
     */
    if (!starstruck_address_space_pin_user_page(
            space, code_page,
            STARSTRUCK_VMM_USER_ACCESS_READ |
                STARSTRUCK_VMM_USER_ACCESS_EXECUTE)) {
        (void)starstruck_address_space_unbind_execution(space);
        return 0;
    }
    if (!starstruck_address_space_pin_user_page(
            space, stack_page,
            STARSTRUCK_VMM_USER_ACCESS_READ |
                STARSTRUCK_VMM_USER_ACCESS_WRITE)) {
        (void)starstruck_address_space_unpin_user_page(space, code_page);
        (void)starstruck_address_space_unbind_execution(space);
        return 0;
    }

    STATE(process)->scheduler = scheduler;
    STATE(process)->scheduler_task_id = task_id;
    STATE(process)->task_bound = 1U;
    return 1;
}

int starstruck_x64_user_process_unbind_task(
    struct starstruck_x64_user_process *process,
    struct starstruck_x64_scheduler *scheduler,
    uint64_t task_id)
{
    struct starstruck_address_space *space;
    uint64_t code_page, stack_page;
    uint32_t code_pins = 0U, stack_pins = 0U;

    if (process == NULL || scheduler == NULL ||
        STATE(process)->initialized != 1U || STATE(process)->task_bound != 1U ||
        STATE(process)->scheduler != scheduler ||
        STATE(process)->scheduler_task_id != task_id ||
        STATE(process)->address_space == NULL ||
        STATE(process)->address_space->execution_bindings == 0U)
        return 0;

    space = STATE(process)->address_space;
    code_page = initial_code_page(STATE(process));
    stack_page = initial_stack_page(STATE(process));

    /* Check both pins first so a failure leaves the binding untouched. */
    if (!starstruck_address_space_user_page_pins(space, code_page, &code_pins) ||
        !starstruck_address_space_user_page_pins(space, stack_page, &stack_pins) ||
        code_pins == 0U || stack_pins == 0U)
        return 0;
    if (!starstruck_address_space_unpin_user_page(space, stack_page))
        return 0;
    if (!starstruck_address_space_unpin_user_page(space, code_page)) {
        (void)starstruck_address_space_pin_user_page(
            space, stack_page,
            STARSTRUCK_VMM_USER_ACCESS_READ | STARSTRUCK_VMM_USER_ACCESS_WRITE);
        return 0;
    }
    if (!starstruck_address_space_unbind_execution(space))
        return 0;

    STATE(process)->scheduler = NULL;
    STATE(process)->scheduler_task_id = STARSTRUCK_X64_USER_PROCESS_INVALID_TASK_ID;
    STATE(process)->task_bound = 0U;
    return 1;
}

int starstruck_x64_user_process_attach_handles(
    struct starstruck_x64_user_process *process,
    struct starstruck_handle_table *table)
{
    if (process == NULL || table == NULL ||
        !starstruck_x64_user_process_validate(process) ||
        STATE(process)->task_bound != 0U ||
        STATE(process)->handles != NULL ||
        starstruck_rust_handle_table_validate(table) != 0)
        return 0;
    STATE(process)->handles = table;
    return 1;
}

struct starstruck_handle_table *starstruck_x64_user_process_handles(
    const struct starstruck_x64_user_process *process)
{
    if (process == NULL || CSTATE(process)->initialized != 1U)
        return NULL;
    return CSTATE(process)->handles;
}

int starstruck_x64_user_process_close_handles(
    struct starstruck_x64_user_process *process,
    void (*release)(void *context, uint32_t kind, uint32_t object),
    void *context)
{
    struct starstruck_handle_table *table;

    /* Only after the process left the scheduler: nothing can use a handle. */
    if (process == NULL || release == NULL ||
        STATE(process)->initialized != 1U || STATE(process)->task_bound != 0U)
        return 0;
    table = STATE(process)->handles;
    if (table == NULL)
        return 1;
    if (starstruck_rust_handle_table_validate(table) < 0)
        return 0;
    for (;;) {
        uint32_t kind = 0U, object = 0U;
        int32_t result =
            starstruck_rust_handle_take_next(table, &kind, &object);
        if (result == 0)
            return 1;
        if (result != 1)
            return 0;
        release(context, kind, object);
    }
}

int starstruck_x64_user_process_destroy(
    struct starstruck_x64_user_process *process)
{
    struct starstruck_address_space *address_space;

    /* Open handles hold object references: they must be closed first. */
    if (process != NULL && STATE(process)->initialized == 1U &&
        STATE(process)->handles != NULL &&
        starstruck_rust_handle_table_validate(STATE(process)->handles) != 0)
        return 0;

    if (process == NULL || STATE(process)->initialized != 1U ||
        STATE(process)->task_bound != 0U || STATE(process)->scheduler != NULL ||
        STATE(process)->scheduler_task_id != STARSTRUCK_X64_USER_PROCESS_INVALID_TASK_ID ||
        STATE(process)->address_space == NULL ||
        !starstruck_x64_user_process_validate(process))
        return 0;

    address_space = STATE(process)->address_space;
    if (address_space->reference_count == 1U) {
        /* Destroying the final address-space reference reclaims every mapping. */
        if (!starstruck_address_space_destroy(address_space))
            return 0;
    } else {
        size_t i;
        if (address_space->execution_bindings != 0U)
            return 0;
        if (STATE(process)->owns_stack == 1U) {
            /* Preflight every owned frame before changing the mapping set. */
            for (i = 0U; i < STATE(process)->owned_stack_page_count; ++i) {
                uint64_t address = STATE(process)->owned_stack_base +
                    (uint64_t)i * STARSTRUCK_VMM_PAGE_SIZE;
                size_t j;
                int found = 0;
                for (j = 0U; j < address_space->mapping_count; ++j) {
                    const struct starstruck_address_space_mapping *mapping =
                        &address_space->mappings[j];
                    uint32_t references, pins;
                    if (starstruck_address_space_mapping_virtual_address(
                            mapping) != address)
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
            for (i = STATE(process)->owned_stack_page_count; i > 0U; --i) {
                uint64_t address = STATE(process)->owned_stack_base +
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
