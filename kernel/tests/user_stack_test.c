#include <assert.h>
#include <stdint.h>
#include <string.h>

#include "user_stack.h"

#define TEST_STACK_BASE (STARSTRUCK_ADDRESS_SPACE_USER_BASE + 0x1000ULL)
#define TEST_STACK_TOP  (STARSTRUCK_ADDRESS_SPACE_USER_BASE + 0x5000ULL)

static struct starstruck_address_space fake_space;
static uint8_t user_memory[0x5000U];
static int mapping_writable = 1;
static int copy_should_fail;

int starstruck_address_space_validate(const struct starstruck_address_space *space)
{
    return space == &fake_space && space->initialized == 1U;
}

int starstruck_address_space_user_range_accessible(
    struct starstruck_address_space *space,
    uint64_t address,
    size_t length,
    uint32_t access)
{
    return space == &fake_space && mapping_writable &&
        access == (STARSTRUCK_VMM_USER_ACCESS_READ |
                   STARSTRUCK_VMM_USER_ACCESS_WRITE) &&
        address >= TEST_STACK_BASE && address <= TEST_STACK_TOP &&
        length <= TEST_STACK_TOP - address;
}

int starstruck_address_space_copy_to_user(
    struct starstruck_address_space *space,
    uint64_t destination,
    const void *source,
    size_t length)
{
    if (copy_should_fail || source == NULL ||
        !starstruck_address_space_user_range_accessible(
            space, destination, length,
            STARSTRUCK_VMM_USER_ACCESS_READ |
                STARSTRUCK_VMM_USER_ACCESS_WRITE))
        return 0;
    memcpy(user_memory + (size_t)(destination - STARSTRUCK_ADDRESS_SPACE_USER_BASE),
        source, length);
    return 1;
}

static uint64_t read_word(uint64_t address)
{
    uint64_t value;
    memcpy(&value, user_memory +
        (size_t)(address - STARSTRUCK_ADDRESS_SPACE_USER_BASE), sizeof(value));
    return value;
}

static const char *read_string(uint64_t address)
{
    return (const char *)(user_memory +
        (size_t)(address - STARSTRUCK_ADDRESS_SPACE_USER_BASE));
}

static void reset_fixture(void)
{
    memset(&fake_space, 0, sizeof(fake_space));
    memset(user_memory, 0, sizeof(user_memory));
    fake_space.initialized = 1U;
    mapping_writable = 1;
    copy_should_fail = 0;
}

static void test_builds_sysv_argument_and_environment_layout(void)
{
    const char *const argv[] = {"starstruck", "--safe"};
    const char *const envp[] = {"HOME=/", "PATH=/bin"};
    uint64_t stack_pointer = 0U;
    uint64_t cursor;

    reset_fixture();
    assert(starstruck_x64_user_stack_build(
        &fake_space, TEST_STACK_TOP, argv, 2U, envp, 2U, &stack_pointer));
    assert((stack_pointer & 0xFULL) == 0U);
    cursor = stack_pointer;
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
}

static void test_empty_vectors(void)
{
    uint64_t stack_pointer = 0U;

    reset_fixture();
    assert(starstruck_x64_user_stack_build(
        &fake_space, TEST_STACK_TOP, NULL, 0U, NULL, 0U, &stack_pointer));
    assert((stack_pointer & 0xFULL) == 0U);
    assert(read_word(stack_pointer) == 0U);
    assert(read_word(stack_pointer + 8U) == 0U);
    assert(read_word(stack_pointer + 16U) == 0U);
    assert(read_word(stack_pointer + 24U) == 0U);
}

static void test_rejects_invalid_inputs_without_changing_output(void)
{
    char oversized[STARSTRUCK_X64_USER_STACK_MAX_STRING_LENGTH + 1U];
    const char *unterminated[1];
    const char *const one[] = {"ok"};
    uint64_t stack_pointer = 0xABCDEFU;

    reset_fixture();
    memset(oversized, 'x', sizeof(oversized));
    unterminated[0] = oversized;
    assert(!starstruck_x64_user_stack_build(
        &fake_space, TEST_STACK_TOP, one, 1U, NULL, 1U, &stack_pointer));
    assert(stack_pointer == 0xABCDEFU);
    assert(!starstruck_x64_user_stack_build(
        &fake_space, TEST_STACK_TOP + 8U, one, 1U, NULL, 0U, &stack_pointer));
    assert(!starstruck_x64_user_stack_build(
        &fake_space, TEST_STACK_TOP, unterminated, 1U, NULL, 0U, &stack_pointer));
    assert(!starstruck_x64_user_stack_build(
        &fake_space, TEST_STACK_TOP, one,
        STARSTRUCK_X64_USER_STACK_MAX_STRINGS + 1U, NULL, 0U, &stack_pointer));
}

static void test_rejects_copy_and_mapping_failures(void)
{
    const char *const one[] = {"ok"};
    uint64_t stack_pointer = 0x1234U;

    reset_fixture();
    copy_should_fail = 1;
    assert(!starstruck_x64_user_stack_build(
        &fake_space, TEST_STACK_TOP, one, 1U, NULL, 0U, &stack_pointer));
    assert(stack_pointer == 0x1234U);

    reset_fixture();
    mapping_writable = 0;
    assert(!starstruck_x64_user_stack_build(
        &fake_space, TEST_STACK_TOP, one, 1U, NULL, 0U, &stack_pointer));
    assert(stack_pointer == 0x1234U);
}

int main(void)
{
    test_builds_sysv_argument_and_environment_layout();
    test_empty_vectors();
    test_rejects_invalid_inputs_without_changing_output();
    test_rejects_copy_and_mapping_failures();
    return 0;
}
