#ifndef STARSTRUCK_X64_USER_STACK_H
#define STARSTRUCK_X64_USER_STACK_H

#include <stddef.h>
#include <stdint.h>

#include "address_space.h"

#define STARSTRUCK_X64_USER_STACK_MAX_STRINGS 32U
#define STARSTRUCK_X64_USER_STACK_MAX_STRING_LENGTH 256U
#define STARSTRUCK_X64_USER_STACK_MAX_BYTES 8192U

/*
 * Construct the initial x86-64 process stack:
 * argc, argv[], NULL, envp[], NULL, and an empty AT_NULL auxiliary vector.
 * Strings and pointer tables are copied through the address-space API.
 *
 * The caller supplies bounded kernel string arrays and a 16-byte-aligned
 * writable user stack top. On success, *stack_pointer_out is 16-byte aligned.
 * This helper does not bind a process or enter ring 3.
 */
int starstruck_x64_user_stack_build(
    struct starstruck_address_space *address_space,
    uint64_t stack_top,
    const char *const argv[],
    size_t argc,
    const char *const envp[],
    size_t envc,
    uint64_t *stack_pointer_out);

#endif
