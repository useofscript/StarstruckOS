#include <assert.h>
#include <stdint.h>
#include <string.h>

#include "user_process.h"
#include "user_process_state.h"

#define TEST_ENTRY 0x0000700000001000ULL
#define TEST_STACK_BASE 0x0000700000002000ULL
#define TEST_STACK_TOP 0x0000700000004000ULL
#define TEST_STACK_BYTES (TEST_STACK_TOP - TEST_STACK_BASE)
#define OWNED_STACK_BASE STARSTRUCK_X64_USER_STACK_BASE
#define OWNED_STACK_TOP STARSTRUCK_X64_USER_STACK_TOP
#define OWNED_STACK_PAGES STARSTRUCK_X64_USER_STACK_PAGE_COUNT

static struct starstruck_address_space fake_space;
static uint8_t user_memory[TEST_STACK_BYTES];
static int entry_executable = 1;
static int stack_writable = 1;
static int copy_should_fail;
static uint32_t owned_page_mask;
static uint32_t allocation_calls;
static uint32_t fail_allocation_call;

int starstruck_address_space_validate(
    const struct starstruck_address_space *space)
{
    return space == &fake_space && space->initialized == 1U &&
        space->reference_count != 0U &&
        space->execution_bindings <= space->reference_count;
}

static int user_memory_offset(uint64_t address, size_t length, size_t *offset_out)
{
    if (address >= TEST_STACK_BASE && address <= TEST_STACK_TOP &&
        length <= TEST_STACK_TOP - address) {
        *offset_out = (size_t)(address - TEST_STACK_BASE);
        return 1;
    }
    if (address >= OWNED_STACK_BASE && address <= OWNED_STACK_TOP &&
        length <= OWNED_STACK_TOP - address) {
        *offset_out = (size_t)(address - OWNED_STACK_BASE);
        return 1;
    }
    return 0;
}

int starstruck_address_space_user_range_accessible(
    struct starstruck_address_space *space,
    uint64_t address,
    size_t length,
    uint32_t access)
{
    size_t offset;
    size_t first_page, last_page;
    uint32_t page_mask = 0U;
    if (space != &fake_space)
        return 0;
    if (address == TEST_ENTRY && length == 1U)
        return entry_executable &&
            access == (STARSTRUCK_VMM_USER_ACCESS_READ |
                       STARSTRUCK_VMM_USER_ACCESS_EXECUTE);
    if (!user_memory_offset(address, length, &offset))
        return 0;
    (void)offset;
    if (address >= TEST_STACK_BASE && address < TEST_STACK_TOP)
        return stack_writable &&
            (access == (STARSTRUCK_VMM_USER_ACCESS_READ |
                        STARSTRUCK_VMM_USER_ACCESS_WRITE) ||
             access == STARSTRUCK_VMM_USER_ACCESS_WRITE);
    if (address < OWNED_STACK_BASE || address >= OWNED_STACK_TOP ||
        (access != (STARSTRUCK_VMM_USER_ACCESS_READ |
                    STARSTRUCK_VMM_USER_ACCESS_WRITE) &&
         access != STARSTRUCK_VMM_USER_ACCESS_WRITE &&
         access != STARSTRUCK_VMM_USER_ACCESS_READ))
        return 0;
    if (length == 0U)
        return 1;
    first_page = (size_t)(address - OWNED_STACK_BASE) /
        (size_t)STARSTRUCK_VMM_PAGE_SIZE;
    last_page = (size_t)(address + length - 1U - OWNED_STACK_BASE) /
        (size_t)STARSTRUCK_VMM_PAGE_SIZE;
    for (; first_page <= last_page; ++first_page)
        page_mask |= 1U << first_page;
    return (owned_page_mask & page_mask) == page_mask &&
        (access == STARSTRUCK_VMM_USER_ACCESS_READ || stack_writable);
}

int starstruck_address_space_copy_to_user(
    struct starstruck_address_space *space,
    uint64_t destination,
    const void *source,
    size_t length)
{
    size_t offset;
    if (copy_should_fail || source == NULL ||
        !user_memory_offset(destination, length, &offset) ||
        !starstruck_address_space_user_range_accessible(
            space, destination, length, STARSTRUCK_VMM_USER_ACCESS_WRITE))
        return 0;
    memcpy(user_memory + offset, source, length);
    return 1;
}

int starstruck_address_space_allocate_user_page(
    struct starstruck_address_space *space,
    uint64_t virtual_address,
    uint64_t *physical_address_out)
{
    uint32_t index;
    if (space != &fake_space || physical_address_out == NULL)
        return 0;
    *physical_address_out = 0U;
    if (fail_allocation_call != 0U &&
        allocation_calls + 1U == fail_allocation_call) {
        ++allocation_calls;
        return 0;
    }
    ++allocation_calls;
    if (virtual_address < OWNED_STACK_BASE ||
        virtual_address >= OWNED_STACK_TOP ||
        ((virtual_address - OWNED_STACK_BASE) % STARSTRUCK_VMM_PAGE_SIZE) != 0U)
        return 0;
    index = (uint32_t)((virtual_address - OWNED_STACK_BASE) /
        STARSTRUCK_VMM_PAGE_SIZE);
    if (index >= OWNED_STACK_PAGES || (owned_page_mask & (1U << index)) != 0U)
        return 0;
    owned_page_mask |= 1U << index;
    *physical_address_out = 0x100000U + (uint64_t)index * STARSTRUCK_VMM_PAGE_SIZE;
    space->mappings[index].virtual_page =
        starstruck_address_space_user_page_index(virtual_address);
    space->mappings[index].physical_address = *physical_address_out;
    space->mappings[index].kernel_mapped = 1U;
    space->mappings[index].user_mapped = 1U;
    space->mapping_count = OWNED_STACK_PAGES;
    return 1;
}

int starstruck_pmm_frame_metadata_get(
    const struct starstruck_pmm *pmm,
    uint64_t physical_address,
    uint32_t *references_out,
    uint32_t *pins_out)
{
    (void)pmm;
    if (references_out == NULL || pins_out == NULL ||
        physical_address < 0x100000U ||
        physical_address >= 0x100000U +
            (uint64_t)OWNED_STACK_PAGES * STARSTRUCK_VMM_PAGE_SIZE)
        return 0;
    *references_out = 2U;
    *pins_out = 0U;
    return 1;
}

int starstruck_address_space_unmap_user_page(
    struct starstruck_address_space *space,
    uint64_t virtual_address)
{
    uint32_t index;
    if (space != &fake_space || virtual_address < OWNED_STACK_BASE ||
        virtual_address >= OWNED_STACK_TOP)
        return 0;
    index = (uint32_t)((virtual_address - OWNED_STACK_BASE) /
        STARSTRUCK_VMM_PAGE_SIZE);
    if (index >= OWNED_STACK_PAGES || (owned_page_mask & (1U << index)) == 0U)
        return 0;
    owned_page_mask &= ~(1U << index);
    memset(&space->mappings[index], 0, sizeof(space->mappings[index]));
    if (owned_page_mask == 0U)
        space->mapping_count = 0U;
    return 1;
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

static void reset_fixture(void)
{
    memset(&fake_space, 0, sizeof(fake_space));
    memset(user_memory, 0, sizeof(user_memory));
    reset_fake_pins();
    fake_space.initialized = 1U;
    fake_space.reference_count = 1U;
    entry_executable = 1;
    stack_writable = 1;
    copy_should_fail = 0;
    owned_page_mask = 0U;
    allocation_calls = 0U;
    fail_allocation_call = 0U;
    fake_space.pmm = (struct starstruck_pmm *)(uintptr_t)0x1000U;
}

static uint64_t read_word(uint64_t address)
{
    uint64_t value;
    size_t offset;
    assert(user_memory_offset(address, sizeof(value), &offset));
    memcpy(&value, user_memory + offset, sizeof(value));
    return value;
}

static const char *read_string(uint64_t address)
{
    size_t offset;
    assert(user_memory_offset(address, 1U, &offset));
    return (const char *)(user_memory + offset);
}

static void test_prepares_process_with_arguments_and_environment(void)
{
    const char *const argv[] = {"starstruck", "--safe"};
    const char *const envp[] = {"HOME=/", "PATH=/bin"};
    struct starstruck_x64_user_process process = {0};
    uint64_t cursor;

    reset_fixture();
    assert(starstruck_x64_user_process_prepare_with_args(
        &process, &fake_space, TEST_ENTRY, TEST_STACK_TOP,
        argv, 2U, envp, 2U, 0x202U));
    assert(starstruck_x64_user_process_state(&process)->initialized == 1U);
    assert(starstruck_x64_user_process_state(&process)->entry == TEST_ENTRY);
    assert(starstruck_x64_user_process_state(&process)->stack_pointer != 0U);
    assert((starstruck_x64_user_process_state(&process)->stack_pointer & 0xFULL) == 0U);
    assert(starstruck_x64_user_process_state(&process)->initial_frame.stack_pointer == starstruck_x64_user_process_state(&process)->stack_pointer);
    assert(fake_space.reference_count == 2U);
    assert(starstruck_x64_user_process_is_unbound(&process));

    cursor = starstruck_x64_user_process_state(&process)->stack_pointer;
    assert(read_word(cursor) == 2U);
    cursor += 8U;
    assert(strcmp(read_string(read_word(cursor)), "starstruck") == 0);
    cursor += 8U;
    assert(strcmp(read_string(read_word(cursor)), "--safe") == 0);
    cursor += 8U;
    assert(read_word(cursor) == 0U);
    cursor += 8U;
    assert(strcmp(read_string(read_word(cursor)), "HOME=/") == 0);
    cursor += 8U;
    assert(strcmp(read_string(read_word(cursor)), "PATH=/bin") == 0);
    cursor += 8U;
    assert(read_word(cursor) == 0U);
    cursor += 8U;
    assert(read_word(cursor) == 0U); /* AT_NULL */
    cursor += 8U;
    assert(read_word(cursor) == 0U);
    assert(starstruck_x64_user_process_destroy(&process));
    assert(fake_space.reference_count == 1U);
}

static void test_empty_arguments_and_environment(void)
{
    struct starstruck_x64_user_process process = {0};

    reset_fixture();
    assert(starstruck_x64_user_process_prepare_with_args(
        &process, &fake_space, TEST_ENTRY, TEST_STACK_TOP,
        NULL, 0U, NULL, 0U, 0x202U));
    assert(read_word(starstruck_x64_user_process_state(&process)->stack_pointer) == 0U);
    assert(read_word(starstruck_x64_user_process_state(&process)->stack_pointer + 8U) == 0U);
    assert(read_word(starstruck_x64_user_process_state(&process)->stack_pointer + 16U) == 0U);
    assert(read_word(starstruck_x64_user_process_state(&process)->stack_pointer + 24U) == 0U);
    assert(starstruck_x64_user_process_destroy(&process));
}

static void test_rejects_invalid_entry_or_stack_without_preparing(void)
{
    struct starstruck_x64_user_process process = {0};
    const char *const argv[] = {"app"};

    reset_fixture();
    entry_executable = 0;
    assert(!starstruck_x64_user_process_prepare_with_args(
        &process, &fake_space, TEST_ENTRY, TEST_STACK_TOP,
        argv, 1U, NULL, 0U, 0x202U));
    assert(starstruck_x64_user_process_state(&process)->initialized == 0U);
    assert(fake_space.reference_count == 1U);

    entry_executable = 1;
    stack_writable = 0;
    assert(!starstruck_x64_user_process_prepare_with_args(
        &process, &fake_space, TEST_ENTRY, TEST_STACK_TOP,
        argv, 1U, NULL, 0U, 0x202U));
    assert(starstruck_x64_user_process_state(&process)->initialized == 0U);
    assert(fake_space.reference_count == 1U);
}

static void test_rejects_copy_failure_without_binding_process(void)
{
    struct starstruck_x64_user_process process = {0};
    const char *const argv[] = {"app"};

    reset_fixture();
    copy_should_fail = 1;
    assert(!starstruck_x64_user_process_prepare_with_args(
        &process, &fake_space, TEST_ENTRY, TEST_STACK_TOP,
        argv, 1U, NULL, 0U, 0x202U));
    assert(starstruck_x64_user_process_state(&process)->initialized == 0U);
    assert(starstruck_x64_user_process_state(&process)->address_space == NULL);
    assert(fake_space.reference_count == 1U);
}

static void test_allocates_guarded_stack_and_releases_it(void)
{
    const char *const argv[] = {"owned-stack", "--guarded"};
    struct starstruck_x64_user_process process = {0};

    reset_fixture();
    assert(starstruck_x64_user_process_prepare_with_allocated_stack(
        &process, &fake_space, TEST_ENTRY, argv, 2U, NULL, 0U, 0x202U));
    assert(starstruck_x64_user_process_state(&process)->owns_stack == 1U);
    assert(starstruck_x64_user_process_state(&process)->owned_stack_base == OWNED_STACK_BASE);
    assert(starstruck_x64_user_process_state(&process)->owned_stack_top == OWNED_STACK_TOP);
    assert(starstruck_x64_user_process_state(&process)->owned_stack_page_count == OWNED_STACK_PAGES);
    assert(starstruck_x64_user_process_state(&process)->stack_pointer >= OWNED_STACK_BASE);
    assert(starstruck_x64_user_process_state(&process)->stack_pointer < OWNED_STACK_TOP);
    assert(owned_page_mask == 3U);
    assert(!starstruck_address_space_user_range_accessible(
        &fake_space, STARSTRUCK_X64_USER_STACK_GUARD, 1U,
        STARSTRUCK_VMM_USER_ACCESS_READ));
    assert(starstruck_x64_user_process_validate(&process));
    {
        struct starstruck_x64_user_process snapshot = process;
        starstruck_x64_user_process_state(&snapshot)->owned_stack_base += STARSTRUCK_VMM_PAGE_SIZE;
        assert(!starstruck_x64_user_process_matches_snapshot(&process, &snapshot));
    }
    {
        struct starstruck_x64_scheduler *scheduler =
            (struct starstruck_x64_scheduler *)(uintptr_t)0x2000U;
        assert(starstruck_x64_user_process_bind_task(&process, scheduler, 7U));
        assert(!starstruck_x64_user_process_destroy(&process));
        assert(owned_page_mask == 3U);
        /* The code page and the top owned stack page are pinned while bound. */
        assert(fake_pins_total() == 2U);
        assert(fake_pins_on(TEST_ENTRY & ~(STARSTRUCK_VMM_PAGE_SIZE - 1U)) == 1U);
        assert(starstruck_x64_user_process_unbind_task(&process, scheduler, 7U));
        assert(fake_pins_total() == 0U);
    }
    assert(read_word(starstruck_x64_user_process_state(&process)->stack_pointer) == 2U);
    assert(strcmp(read_string(read_word(starstruck_x64_user_process_state(&process)->stack_pointer + 8U)),
        "owned-stack") == 0);
    assert(starstruck_x64_user_process_destroy(&process));
    assert(owned_page_mask == 0U);
    assert(fake_space.mapping_count == 0U);
    assert(fake_space.reference_count == 1U);
}

static void test_rolls_back_partial_stack_allocation(void)
{
    const char *const argv[] = {"app"};
    struct starstruck_x64_user_process process = {0};

    reset_fixture();
    fail_allocation_call = 2U;
    assert(!starstruck_x64_user_process_prepare_with_allocated_stack(
        &process, &fake_space, TEST_ENTRY, argv, 1U, NULL, 0U, 0x202U));
    assert(starstruck_x64_user_process_state(&process)->initialized == 0U);
    assert(owned_page_mask == 0U);
    assert(fake_space.mapping_count == 0U);
    assert(fake_space.reference_count == 1U);
}

static void test_rolls_back_stack_when_argument_copy_fails(void)
{
    const char *const argv[] = {"app"};
    struct starstruck_x64_user_process process = {0};

    reset_fixture();
    copy_should_fail = 1;
    assert(!starstruck_x64_user_process_prepare_with_allocated_stack(
        &process, &fake_space, TEST_ENTRY, argv, 1U, NULL, 0U, 0x202U));
    assert(starstruck_x64_user_process_state(&process)->initialized == 0U);
    assert(owned_page_mask == 0U);
    assert(fake_space.mapping_count == 0U);
    assert(fake_space.reference_count == 1U);
}

int main(void)
{
    test_prepares_process_with_arguments_and_environment();
    test_empty_arguments_and_environment();
    test_rejects_invalid_entry_or_stack_without_preparing();
    test_rejects_copy_failure_without_binding_process();
    test_allocates_guarded_stack_and_releases_it();
    test_rolls_back_partial_stack_allocation();
    test_rolls_back_stack_when_argument_copy_fails();
    return 0;
}
