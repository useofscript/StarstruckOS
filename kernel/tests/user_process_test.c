#include <assert.h>
#include <stdint.h>
#include <string.h>

#include "handle_table.h"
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

/* Fake page pins: a tiny table of (page, pin count) pairs. */
#define FAKE_PIN_SLOTS 4U
static uint64_t fake_pin_page[FAKE_PIN_SLOTS];
static uint32_t fake_pin_count[FAKE_PIN_SLOTS];
static uint64_t fake_pin_fail_page;
static uint32_t fake_pin_calls;

static void reset_fake_pins(void)
{
    memset(fake_pin_page, 0, sizeof(fake_pin_page));
    memset(fake_pin_count, 0, sizeof(fake_pin_count));
    fake_pin_fail_page = 0U;
    fake_pin_calls = 0U;
}

static uint32_t fake_pins_on(uint64_t page)
{
    uint32_t i;
    for (i = 0U; i < FAKE_PIN_SLOTS; ++i) {
        if (fake_pin_count[i] != 0U && fake_pin_page[i] == page)
            return fake_pin_count[i];
    }
    return 0U;
}

static uint32_t fake_pins_total(void)
{
    uint32_t i, total = 0U;
    for (i = 0U; i < FAKE_PIN_SLOTS; ++i)
        total += fake_pin_count[i];
    return total;
}

int starstruck_address_space_pin_user_page(
    struct starstruck_address_space *space,
    uint64_t virtual_address,
    uint32_t access)
{
    uint32_t i, free_slot = FAKE_PIN_SLOTS;
    ++fake_pin_calls;
    if (!starstruck_address_space_validate(space) || access == 0U ||
        (virtual_address & (STARSTRUCK_VMM_PAGE_SIZE - 1U)) != 0U ||
        virtual_address == fake_pin_fail_page)
        return 0;
    for (i = 0U; i < FAKE_PIN_SLOTS; ++i) {
        if (fake_pin_count[i] != 0U && fake_pin_page[i] == virtual_address) {
            ++fake_pin_count[i];
            return 1;
        }
        if (fake_pin_count[i] == 0U && free_slot == FAKE_PIN_SLOTS)
            free_slot = i;
    }
    if (free_slot == FAKE_PIN_SLOTS)
        return 0;
    fake_pin_page[free_slot] = virtual_address;
    fake_pin_count[free_slot] = 1U;
    return 1;
}

int starstruck_address_space_unpin_user_page(
    struct starstruck_address_space *space,
    uint64_t virtual_address)
{
    uint32_t i;
    if (!starstruck_address_space_validate(space))
        return 0;
    for (i = 0U; i < FAKE_PIN_SLOTS; ++i) {
        if (fake_pin_count[i] != 0U && fake_pin_page[i] == virtual_address) {
            --fake_pin_count[i];
            return 1;
        }
    }
    return 0;
}

int starstruck_address_space_user_page_pins(
    const struct starstruck_address_space *space,
    uint64_t virtual_address,
    uint32_t *pins_out)
{
    if (pins_out == NULL || !starstruck_address_space_validate(space))
        return 0;
    *pins_out = fake_pins_on(virtual_address);
    return 1;
}

static void reset_space(void)
{
    fake_space.initialized = 1U;
    fake_space.reference_count = 1U;
    fake_space.execution_bindings = 0U;
    entry_executable = 1;
    stack_writable = 1;
    reset_fake_pins();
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
        assert(!starstruck_x64_user_process_adopt_owned_stack(&process));
        assert(starstruck_x64_user_process_state(&process)->owns_stack == 0U);
        assert(fake_space.execution_bindings == 1U);
        /* The initial frame's code and stack pages are pinned while bound. */
        assert(fake_pins_on(TEST_ENTRY & ~(STARSTRUCK_VMM_PAGE_SIZE - 1U)) == 1U);
        assert(fake_pins_on((TEST_STACK - 1U) & ~(STARSTRUCK_VMM_PAGE_SIZE - 1U)) == 1U);
        assert(fake_pins_total() == 2U);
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
        assert(fake_pins_total() == 2U);
        assert(starstruck_x64_user_process_unbind_task(
            &process, fake_scheduler, 42U));
        assert(fake_space.execution_bindings == 0U);
        assert(fake_pins_total() == 0U);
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
    assert(!starstruck_x64_user_process_adopt_owned_stack(NULL));
    assert(!starstruck_x64_user_process_destroy(&process));
}

static void test_bind_pin_failures_roll_back(void)
{
    struct starstruck_x64_user_process process = {0};
    struct starstruck_x64_scheduler *fake_scheduler =
        (struct starstruck_x64_scheduler *)(uintptr_t)0x1000U;
    const uint64_t code_page = TEST_ENTRY & ~(STARSTRUCK_VMM_PAGE_SIZE - 1U);
    const uint64_t stack_page =
        (TEST_STACK - 1U) & ~(STARSTRUCK_VMM_PAGE_SIZE - 1U);

    reset_space();
    assert(starstruck_x64_user_process_prepare(
        &process, &fake_space, TEST_ENTRY, TEST_STACK, 0x202U));

    /* Code page cannot be pinned: nothing stays bound or pinned. */
    fake_pin_fail_page = code_page;
    assert(!starstruck_x64_user_process_bind_task(&process, fake_scheduler, 42U));
    assert(fake_space.execution_bindings == 0U);
    assert(fake_pins_total() == 0U);
    assert(starstruck_x64_user_process_is_unbound(&process));

    /* Stack page cannot be pinned: the code pin is dropped again. */
    fake_pin_fail_page = stack_page;
    assert(!starstruck_x64_user_process_bind_task(&process, fake_scheduler, 42U));
    assert(fake_space.execution_bindings == 0U);
    assert(fake_pins_total() == 0U);
    assert(starstruck_x64_user_process_is_unbound(&process));

    /* A missing pin at unbind time is refused and leaves the binding alone. */
    fake_pin_fail_page = 0U;
    assert(starstruck_x64_user_process_bind_task(&process, fake_scheduler, 42U));
    assert(starstruck_address_space_unpin_user_page(&fake_space, stack_page));
    assert(!starstruck_x64_user_process_unbind_task(&process, fake_scheduler, 42U));
    assert(fake_space.execution_bindings == 1U);
    assert(fake_pins_on(code_page) == 1U);
    assert(starstruck_address_space_pin_user_page(
        &fake_space, stack_page,
        STARSTRUCK_VMM_USER_ACCESS_READ | STARSTRUCK_VMM_USER_ACCESS_WRITE));
    assert(starstruck_x64_user_process_unbind_task(&process, fake_scheduler, 42U));
    assert(fake_space.execution_bindings == 0U);
    assert(fake_pins_total() == 0U);
    assert(starstruck_x64_user_process_destroy(&process));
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

struct release_log {
    uint32_t calls;
    uint32_t kinds[STARSTRUCK_HANDLE_TABLE_SLOTS];
    uint32_t objects[STARSTRUCK_HANDLE_TABLE_SLOTS];
};

static void record_release(void *context, uint32_t kind, uint32_t object)
{
    struct release_log *log = context;
    assert(log->calls < STARSTRUCK_HANDLE_TABLE_SLOTS);
    log->kinds[log->calls] = kind;
    log->objects[log->calls] = object;
    ++log->calls;
}

static void test_handles_attach_close_and_destroy(void)
{
    struct starstruck_x64_user_process process = {0};
    struct starstruck_handle_table table;
    struct starstruck_handle_table other;
    struct release_log log = {0};
    struct starstruck_x64_scheduler *fake_scheduler =
        (struct starstruck_x64_scheduler *)(uintptr_t)0x1000U;
    uint32_t first = 0U, second = 0U;

    /* A not-yet-prepared process cannot take a table. */
    assert(starstruck_rust_handle_table_init(&table) == STARSTRUCK_HANDLE_OK);
    assert(!starstruck_x64_user_process_attach_handles(&process, &table));
    assert(starstruck_x64_user_process_handles(&process) == NULL);

    reset_space();
    assert(starstruck_x64_user_process_prepare(
        &process, &fake_space, TEST_ENTRY, TEST_STACK, 0x202U));
    assert(starstruck_x64_user_process_handles(&process) == NULL);
    /* No table: teardown has nothing to close and still succeeds. */
    assert(starstruck_x64_user_process_close_handles(&process, record_release, &log));
    assert(log.calls == 0U);

    /* Only an empty, valid table is accepted. */
    assert(!starstruck_x64_user_process_attach_handles(&process, NULL));
    assert(starstruck_rust_handle_table_init(&other) == STARSTRUCK_HANDLE_OK);
    assert(starstruck_rust_handle_insert(&other, 1U, 1U, 7U, &first) == STARSTRUCK_HANDLE_OK);
    assert(!starstruck_x64_user_process_attach_handles(&process, &other));
    other.live = 5U; /* corrupt */
    assert(!starstruck_x64_user_process_attach_handles(&process, &other));

    /* A bound process cannot get a table: attach before scheduling. */
    assert(starstruck_x64_user_process_bind_task(&process, fake_scheduler, 42U));
    assert(!starstruck_x64_user_process_attach_handles(&process, &table));
    assert(starstruck_x64_user_process_unbind_task(&process, fake_scheduler, 42U));

    assert(starstruck_x64_user_process_attach_handles(&process, &table));
    assert(starstruck_x64_user_process_handles(&process) == &table);
    /* At most one table, and it cannot be swapped. */
    assert(starstruck_rust_handle_table_init(&other) == STARSTRUCK_HANDLE_OK);
    assert(!starstruck_x64_user_process_attach_handles(&process, &other));
    assert(starstruck_x64_user_process_handles(&process) == &table);

    /* The table pointer is part of the scheduler's snapshot check. */
    {
        struct starstruck_x64_user_process snapshot = process;
        assert(starstruck_x64_user_process_matches_snapshot(&process, &snapshot));
        starstruck_x64_user_process_state(&snapshot)->handles = &other;
        assert(!starstruck_x64_user_process_matches_snapshot(&process, &snapshot));
    }

    assert(starstruck_rust_handle_insert(&table, 2U, 3U, 11U, &first) == STARSTRUCK_HANDLE_OK);
    assert(starstruck_rust_handle_insert(&table, 4U, 1U, 22U, &second) == STARSTRUCK_HANDLE_OK);

    /* Open handles hold object references: destroy refuses until closed. */
    assert(!starstruck_x64_user_process_destroy(&process));
    assert(starstruck_x64_user_process_is_prepared(&process));
    assert(fake_space.reference_count == 2U);

    /* Teardown waits until the process has left the scheduler. */
    assert(starstruck_x64_user_process_bind_task(&process, fake_scheduler, 42U));
    assert(!starstruck_x64_user_process_close_handles(&process, record_release, &log));
    assert(log.calls == 0U);
    assert(starstruck_x64_user_process_unbind_task(&process, fake_scheduler, 42U));

    /* Teardown needs a release callback. */
    assert(!starstruck_x64_user_process_close_handles(&process, NULL, NULL));
    assert(starstruck_rust_handle_table_validate(&table) == 2);

    /* A corrupted table is not walked and still blocks destroy. */
    table.live = 9U;
    assert(!starstruck_x64_user_process_close_handles(&process, record_release, &log));
    assert(log.calls == 0U);
    assert(!starstruck_x64_user_process_destroy(&process));
    table.live = 2U;

    assert(starstruck_x64_user_process_close_handles(&process, record_release, &log));
    assert(log.calls == 2U);
    assert((log.kinds[0] == 2U && log.objects[0] == 11U &&
            log.kinds[1] == 4U && log.objects[1] == 22U) ||
        (log.kinds[0] == 4U && log.objects[0] == 22U &&
            log.kinds[1] == 2U && log.objects[1] == 11U));
    assert(starstruck_rust_handle_table_validate(&table) == 0);
    /* Old numbers stay dead after teardown. */
    {
        uint32_t object = 0U;
        assert(starstruck_rust_handle_lookup(&table, first, 2U, 0U, &object) ==
            STARSTRUCK_HANDLE_EBADF);
    }
    /* Closing again is a no-op. */
    assert(starstruck_x64_user_process_close_handles(&process, record_release, &log));
    assert(log.calls == 2U);

    assert(starstruck_x64_user_process_destroy(&process));
    assert(starstruck_x64_user_process_handles(&process) == NULL);
    assert(fake_space.reference_count == 1U);
}

int main(void)
{
    test_prepare_and_destroy();
    test_bind_pin_failures_roll_back();
    test_reject_invalid_entry_and_stack();
    test_revalidation_detects_mapping_loss();
    test_destroy_releases_final_reference();
    test_handles_attach_close_and_destroy();
    return 0;
}
