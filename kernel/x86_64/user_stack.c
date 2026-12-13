#include "user_stack.h"

#include <stdint.h>

static int bounded_string_length(const char *string, size_t *length_out)
{
    size_t length;

    if (string == NULL || length_out == NULL)
        return 0;
    for (length = 0U;
         length < STARSTRUCK_X64_USER_STACK_MAX_STRING_LENGTH;
         ++length) {
        if (string[length] == '\0') {
            *length_out = length + 1U;
            return 1;
        }
    }
    return 0;
}

int starstruck_x64_user_stack_build(
    struct starstruck_address_space *address_space,
    uint64_t stack_top,
    const char *const argv[],
    size_t argc,
    const char *const envp[],
    size_t envc,
    uint64_t *stack_pointer_out)
{
    uint64_t argv_addresses[STARSTRUCK_X64_USER_STACK_MAX_STRINGS];
    uint64_t env_addresses[STARSTRUCK_X64_USER_STACK_MAX_STRINGS];
    uint64_t words[1U + STARSTRUCK_X64_USER_STACK_MAX_STRINGS + 1U +
        STARSTRUCK_X64_USER_STACK_MAX_STRINGS + 1U + 2U];
    size_t argv_lengths[STARSTRUCK_X64_USER_STACK_MAX_STRINGS];
    size_t env_lengths[STARSTRUCK_X64_USER_STACK_MAX_STRINGS];
    size_t string_bytes = 0U;
    size_t word_count = 0U;
    size_t word_bytes;
    uint64_t cursor;
    uint64_t stack_pointer;
    size_t i;

    if (address_space == NULL || stack_pointer_out == NULL ||
        argc > STARSTRUCK_X64_USER_STACK_MAX_STRINGS ||
        envc > STARSTRUCK_X64_USER_STACK_MAX_STRINGS ||
        (argc != 0U && argv == NULL) ||
        (envc != 0U && envp == NULL) ||
        stack_top <= STARSTRUCK_ADDRESS_SPACE_USER_BASE ||
        stack_top > STARSTRUCK_ADDRESS_SPACE_USER_LIMIT ||
        (stack_top & 0xFULL) != 0U ||
        !starstruck_address_space_validate(address_space))
        return 0;

    for (i = 0U; i < argc; ++i) {
        if (!bounded_string_length(argv[i], &argv_lengths[i]) ||
            argv_lengths[i] > STARSTRUCK_X64_USER_STACK_MAX_BYTES - string_bytes)
            return 0;
        string_bytes += argv_lengths[i];
    }
    for (i = 0U; i < envc; ++i) {
        if (!bounded_string_length(envp[i], &env_lengths[i]) ||
            env_lengths[i] > STARSTRUCK_X64_USER_STACK_MAX_BYTES - string_bytes)
            return 0;
        string_bytes += env_lengths[i];
    }

    words[word_count++] = (uint64_t)argc;
    cursor = stack_top;

    for (i = argc; i > 0U; --i) {
        size_t index = i - 1U;
        cursor -= (uint64_t)argv_lengths[index];
        argv_addresses[index] = cursor;
        if (!starstruck_address_space_copy_to_user(
                address_space, cursor, argv[index], argv_lengths[index]))
            return 0;
    }
    for (i = envc; i > 0U; --i) {
        size_t index = i - 1U;
        cursor -= (uint64_t)env_lengths[index];
        env_addresses[index] = cursor;
        if (!starstruck_address_space_copy_to_user(
                address_space, cursor, envp[index], env_lengths[index]))
            return 0;
    }

    cursor &= ~7ULL;
    for (i = 0U; i < argc; ++i)
        words[word_count++] = argv_addresses[i];
    words[word_count++] = 0U;
    for (i = 0U; i < envc; ++i)
        words[word_count++] = env_addresses[i];
    words[word_count++] = 0U;
    words[word_count++] = 0U; /* AT_NULL */
    words[word_count++] = 0U; /* Auxiliary vector value */

    word_bytes = word_count * sizeof(uint64_t);
    if (cursor < STARSTRUCK_ADDRESS_SPACE_USER_BASE + word_bytes)
        return 0;
    stack_pointer = (cursor - (uint64_t)word_bytes) & ~0xFULL;
    if (stack_pointer < STARSTRUCK_ADDRESS_SPACE_USER_BASE ||
        stack_top - stack_pointer > STARSTRUCK_X64_USER_STACK_MAX_BYTES ||
        !starstruck_address_space_user_range_accessible(
            address_space, stack_pointer,
            (size_t)(stack_top - stack_pointer),
            STARSTRUCK_VMM_USER_ACCESS_READ |
                STARSTRUCK_VMM_USER_ACCESS_WRITE) ||
        !starstruck_address_space_copy_to_user(
            address_space, stack_pointer, words, word_bytes))
        return 0;

    *stack_pointer_out = stack_pointer;
    return 1;
}
