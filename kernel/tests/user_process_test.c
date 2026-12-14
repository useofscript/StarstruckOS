#include <assert.h>
#include <stdint.h>

#include "user_process.h"
#include "user_process_state.h"

#define TEST_ENTRY 0x0000700000001000ULL
#define TEST_STACK 0x0000700000004000ULL

static struct starstruck_address_space fake_space;
static int entry_executable = 1;
static int stack_writable = 1;

int starstruck_address_space_validate(
    const struct starstruck_address_space *space)
{
    return space == &fake_space && space->initialized == 1U &&
        space->reference_count != 0U &&
        space->execution_bindings <= space->reference_count;
}

int starstruck_address_space_user_range_accessible(
    struct starstruck_address_space *space,
    uint64_t address,
    size_t length,
    uint32_t access)
{
    if (space != &fake_space || length != 1U)
        return 0;
    if (address == TEST_ENTRY)
        return entry_executable &&
            access == (STARSTRUCK_VMM_USER_ACCESS_READ |
                       STARSTRUCK_VMM_USER_ACCESS_EXECUTE);
    if (address == TEST_STACK - 1U)
        return stack_writable &&
            access == (STARSTRUCK_VMM_USER_ACCESS_READ |
                       STARSTRUCK_VMM_USER_ACCESS_WRITE);
    return 0;
}

int starstruck_address_space_retain(struct starstruck_address_space *space)
{
    if (!starstruck_address_space_validate(space) ||
        space->reference_count == UINT32_MAX)
        return 0;
    ++space->reference_count;
    return 1;
}

int starstruck_address_space_release(struct starstruck_address_space *space)
{
    if (!starstruck_address_space_validate(space) ||
        space->reference_count <= 1U ||
        space->reference_count <= space->execution_bindings)
        return 0;
    --space->reference_count;
    return 1;
}

int starstruck_pmm_frame_metadata_get(
    const struct starstruck_pmm *pmm,
    uint64_t physical_address,
    uint32_t *references_out,
    uint32_t *pins_out)
{
    (void)pmm;
    (void)physical_address;
    (void)references_out;
    (void)pins_out;
    return 0;
}

int starstruck_address_space_unmap_user_page(
    struct starstruck_address_space *space,
    uint64_t virtual_address)
{
    (void)space;
    (void)virtual_address;
    return 0;
}

int starstruck_address_space_destroy(struct starstruck_address_space *space)
{
    if (!starstruck_address_space_validate(space) ||
        space->reference_count != 1U || space->execution_bindings != 0U)
        return 0;
    space->reference_count = 0U;
    space->initialized = 0U;
    return 1;
}

int starstruck_address_space_bind_execution(struct starstruck_address_space *space)
{
    if (!starstruck_address_space_validate(space) ||
        space->execution_bindings >= space->reference_count)
        return 0;
    ++space->execution_bindings;
    return 1;
}

int starstruck_address_space_unbind_execution(struct starstruck_address_space *space)
{
    if (!starstruck_address_space_validate(space) ||
        space->execution_bindings == 0U)
        return 0;
    --space->execution_bindings;
    return 1;
}

static void reset_space(void)
{
    fake_space.initialized = 1U;
    fake_space.reference_count = 1U;
    fake_space.execution_bindings = 0U;
    entry_executable = 1;
    stack_writable = 1;
}

static void test_prepare_and_destroy(void)
{
    struct starstruck_x64_user_process process = {0};

    reset_space();
    assert(starstruck_x64_user_process_prepare(
        &process, &fake_space, TEST_ENTRY, TEST_STACK, 0x202U));
    assert(fake_space.reference_count == 2U);
    assert(starstruck_x64_user_process_state(&process)->initialized == 1U);
    assert(starstruck_x64_user_process_is_prepared(&process));
    assert(starstruck_x64_user_process_bound_scheduler(&process) == NULL);
    assert(starstruck_x64_user_process_address_space(&process) == &fake_space);
    assert(starstruck_x64_user_process_is_unbound(&process));
    assert(!starstruck_x64_user_process_is_bound_to(
        &process, (struct starstruck_x64_scheduler *)(uintptr_t)0x1000U, 42U));
    assert(starstruck_x64_user_process_state(&process)->task_bound == 0U);
    assert(starstruck_x64_user_process_state(&process)->scheduler == NULL);
    assert(starstruck_x64_user_process_state(&process)->scheduler_task_id == STARSTRUCK_X64_USER_PROCESS_INVALID_TASK_ID);
    assert(starstruck_x64_user_process_state(&process)->initial_frame.instruction_pointer == TEST_ENTRY);
    assert(starstruck_x64_user_process_state(&process)->initial_frame.code_segment ==
        STARSTRUCK_X64_USER_CODE_SELECTOR);
    assert(starstruck_x64_user_process_state(&process)->initial_frame.stack_pointer == TEST_STACK);
    assert(starstruck_x64_user_process_state(&process)->initial_frame.stack_segment ==
        STARSTRUCK_X64_USER_DATA_SELECTOR);
    assert((starstruck_x64_user_process_state(&process)->initial_frame.rflags & 0x200U) != 0U);
    assert(starstruck_x64_user_process_validate(&process));
    {
        struct starstruck_x64_user_process snapshot = process;
        assert(starstruck_x64_user_process_matches_snapshot(&process, &snapshot));
        starstruck_x64_user_process_state(&snapshot)->entry++;
        assert(!starstruck_x64_user_process_matches_snapshot(&process, &snapshot));
        snapshot = process;
        starstruck_x64_user_process_state(&snapshot)->initial_frame.rflags ^= 0x100U;
        assert(!starstruck_x64_user_process_matches_snapshot(&process, &snapshot));
    }
    {
        struct starstruck_x64_scheduler *fake_scheduler =
            (struct starstruck_x64_scheduler *)(uintptr_t)0x1000U;
        assert(starstruck_x64_user_process_bind_task(&process, fake_scheduler, 42U));
        assert(starstruck_x64_user_process_state(&process)->task_bound == 1U);
        assert(starstruck_x64_user_process_bound_scheduler(&process) ==
               fake_scheduler);
        assert(!starstruck_x64_user_process_adopt_owned_stack(&process));
        assert(starstruck_x64_user_process_state(&process)->owns_stack == 0U);
        assert(fake_space.execution_bindings == 1U);
        {
            struct starstruck_x64_user_process snapshot = process;
            assert(starstruck_x64_user_process_matches_snapshot(&process, &snapshot));
            starstruck_x64_user_process_state(&snapshot)->scheduler_task_id++;
            assert(!starstruck_x64_user_process_matches_snapshot(&process, &snapshot));
        }
        assert(starstruck_x64_user_process_validate(&process));
        assert(!starstruck_x64_user_process_destroy(&process));
        assert(!starstruck_x64_user_process_unbind_task(
            &process, fake_scheduler, 43U));
        assert(starstruck_x64_user_process_unbind_task(
            &process, fake_scheduler, 42U));
        assert(fake_space.execution_bindings == 0U);
        assert(starstruck_x64_user_process_bound_scheduler(&process) == NULL);
        assert(starstruck_x64_user_process_validate(&process));
    }
    assert(!starstruck_x64_user_process_prepare(
        &process, &fake_space, TEST_ENTRY, TEST_STACK, 0x202U));
    assert(starstruck_x64_user_process_destroy(&process));
    assert(fake_space.reference_count == 1U);
    assert(starstruck_x64_user_process_state(&process)->initialized == 0U);
    assert(starstruck_x64_user_process_state(&process)->address_space == NULL);
    assert(!starstruck_x64_user_process_is_prepared(&process));
    assert(!starstruck_x64_user_process_adopt_owned_stack(&process));
    assert(!starstruck_x64_user_process_is_prepared(NULL));
    assert(starstruck_x64_user_process_bound_scheduler(NULL) == NULL);
    assert(!starstruck_x64_user_process_adopt_owned_stack(NULL));
    assert(!starstruck_x64_user_process_destroy(&process));
}

static void test_reject_invalid_entry_and_stack(void)
{
    struct starstruck_x64_user_process process = {0};

    reset_space();
    entry_executable = 0;
    assert(!starstruck_x64_user_process_prepare(
        &process, &fake_space, TEST_ENTRY, TEST_STACK, 0x202U));
    assert(fake_space.reference_count == 1U);

    entry_executable = 1;
    stack_writable = 0;
    assert(!starstruck_x64_user_process_prepare(
        &process, &fake_space, TEST_ENTRY, TEST_STACK, 0x202U));
    assert(fake_space.reference_count == 1U);

    stack_writable = 1;
    assert(!starstruck_x64_user_process_prepare(
        &process, &fake_space, STARSTRUCK_ADDRESS_SPACE_USER_LIMIT,
        TEST_STACK, 0x202U));
    assert(!starstruck_x64_user_process_prepare(
        &process, &fake_space, TEST_ENTRY, TEST_STACK + 1U, 0x202U));
    assert(fake_space.reference_count == 1U);
}

static void test_revalidation_detects_mapping_loss(void)
{
    struct starstruck_x64_user_process process = {0};

    reset_space();
    assert(starstruck_x64_user_process_prepare(
        &process, &fake_space, TEST_ENTRY, TEST_STACK, 0x202U));
    entry_executable = 0;
    assert(!starstruck_x64_user_process_validate(&process));
    entry_executable = 1;
    assert(starstruck_x64_user_process_validate(&process));
    assert(starstruck_x64_user_process_destroy(&process));
}

static void test_destroy_releases_final_reference(void)
{
    struct starstruck_x64_user_process process = {0};

    reset_space();
    assert(starstruck_x64_user_process_prepare(
        &process, &fake_space, TEST_ENTRY, TEST_STACK, 0x202U));
    assert(fake_space.reference_count == 2U);
    assert(starstruck_address_space_release(&fake_space));
    assert(fake_space.reference_count == 1U);
    assert(starstruck_x64_user_process_destroy(&process));
    assert(fake_space.initialized == 0U);
    assert(starstruck_x64_user_process_state(&process)->initialized == 0U);
}

int main(void)
{
    test_prepare_and_destroy();
    test_reject_invalid_entry_and_stack();
    test_revalidation_detects_mapping_loss();
    test_destroy_releases_final_reference();
    return 0;
}
