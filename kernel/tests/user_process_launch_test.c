#include <assert.h>
#include <stdint.h>
#include <string.h>

#include "user_process.h"

#define TEST_ENTRY 0x0000700000001000ULL
#define TEST_STACK_BASE 0x0000700000002000ULL
#define TEST_STACK_TOP 0x0000700000004000ULL
#define TEST_STACK_BYTES (TEST_STACK_TOP - TEST_STACK_BASE)

static struct starstruck_address_space fake_space;
static uint8_t user_memory[TEST_STACK_BYTES];
static int entry_executable = 1;
static int stack_writable = 1;
static int copy_should_fail;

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
    if (space != &fake_space)
        return 0;
    if (address == TEST_ENTRY && length == 1U)
        return entry_executable &&
            access == (STARSTRUCK_VMM_USER_ACCESS_READ |
                       STARSTRUCK_VMM_USER_ACCESS_EXECUTE);
    if (address < TEST_STACK_BASE || address >= TEST_STACK_TOP ||
        length > TEST_STACK_TOP - address)
        return 0;
    if (access == (STARSTRUCK_VMM_USER_ACCESS_READ |
                   STARSTRUCK_VMM_USER_ACCESS_WRITE) ||
        access == STARSTRUCK_VMM_USER_ACCESS_WRITE)
        return stack_writable;
    return 0;
}

int starstruck_address_space_copy_to_user(
    struct starstruck_address_space *space,
    uint64_t destination,
    const void *source,
    size_t length)
{
    if (copy_should_fail || source == NULL ||
        !starstruck_address_space_user_range_accessible(
            space, destination, length, STARSTRUCK_VMM_USER_ACCESS_WRITE))
        return 0;
    memcpy(user_memory + (size_t)(destination - TEST_STACK_BASE),
        source, length);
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

static void reset_fixture(void)
{
    memset(&fake_space, 0, sizeof(fake_space));
    memset(user_memory, 0, sizeof(user_memory));
    fake_space.initialized = 1U;
    fake_space.reference_count = 1U;
    entry_executable = 1;
    stack_writable = 1;
    copy_should_fail = 0;
}

static uint64_t read_word(uint64_t address)
{
    uint64_t value;
    assert(address >= TEST_STACK_BASE);
    assert(address <= TEST_STACK_TOP - sizeof(value));
    memcpy(&value, user_memory + (size_t)(address - TEST_STACK_BASE),
        sizeof(value));
    return value;
}

static const char *read_string(uint64_t address)
{
    assert(address >= TEST_STACK_BASE && address < TEST_STACK_TOP);
    return (const char *)(user_memory +
        (size_t)(address - TEST_STACK_BASE));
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
    assert(process.initialized == 1U);
    assert(process.entry == TEST_ENTRY);
    assert(process.stack_pointer != 0U);
    assert((process.stack_pointer & 0xFULL) == 0U);
    assert(process.initial_frame.stack_pointer == process.stack_pointer);
    assert(fake_space.reference_count == 2U);
    assert(starstruck_x64_user_process_is_unbound(&process));

    cursor = process.stack_pointer;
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
    assert(read_word(process.stack_pointer) == 0U);
    assert(read_word(process.stack_pointer + 8U) == 0U);
    assert(read_word(process.stack_pointer + 16U) == 0U);
    assert(read_word(process.stack_pointer + 24U) == 0U);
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
    assert(process.initialized == 0U);
    assert(fake_space.reference_count == 1U);

    entry_executable = 1;
    stack_writable = 0;
    assert(!starstruck_x64_user_process_prepare_with_args(
        &process, &fake_space, TEST_ENTRY, TEST_STACK_TOP,
        argv, 1U, NULL, 0U, 0x202U));
    assert(process.initialized == 0U);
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
    assert(process.initialized == 0U);
    assert(process.address_space == NULL);
    assert(fake_space.reference_count == 1U);
}

int main(void)
{
    test_prepares_process_with_arguments_and_environment();
    test_empty_arguments_and_environment();
    test_rejects_invalid_entry_or_stack_without_preparing();
    test_rejects_copy_failure_without_binding_process();
    return 0;
}
