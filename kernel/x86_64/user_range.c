#include "user_range.h"

int starstruck_x64_user_range_valid(
    uint64_t address,
    size_t length,
    size_t alignment)
{
    uint64_t byte_count = (uint64_t)length;

    if (length == 0U || alignment == 0U ||
        (alignment & (alignment - 1U)) != 0U)
        return 0;

    if (address < STARSTRUCK_X64_USER_MIN_ADDRESS ||
        address >= STARSTRUCK_X64_USER_ADDRESS_LIMIT ||
        (address & ((uint64_t)alignment - 1U)) != 0U)
        return 0;

    /* Subtraction form avoids overflow in address + byte_count. */
    if (byte_count > STARSTRUCK_X64_USER_ADDRESS_LIMIT - address)
        return 0;

    return 1;
}
