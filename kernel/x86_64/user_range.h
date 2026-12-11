#ifndef STARSTRUCK_X86_64_USER_RANGE_H
#define STARSTRUCK_X86_64_USER_RANGE_H

#include <stddef.h>
#include <stdint.h>

#include "user_iret_frame.h"

/*
 * Validate the numeric shape of a non-empty user virtual-address range.
 *
 * This is not a page-table or permission check and must never be treated as
 * proof that the range is mapped, resident, readable, or writable.
 *
 * alignment must be a non-zero power of two. The entire half-open range
 * [address, address + length) must remain in the configured lower user half.
 */
int starstruck_x64_user_range_valid(
    uint64_t address,
    size_t length,
    size_t alignment);

#endif
