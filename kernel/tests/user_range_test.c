#include <assert.h>
#include <stdint.h>
#include <stdio.h>

#include "user_range.h"

int main(void)
{
    assert(starstruck_x64_user_range_valid(0x1000ULL, 1U, 1U));
    assert(starstruck_x64_user_range_valid(0x2000ULL, 4096U, 4096U));
    assert(starstruck_x64_user_range_valid(
        STARSTRUCK_X64_USER_ADDRESS_LIMIT - 1U, 1U, 1U));
    assert(starstruck_x64_user_range_valid(
        STARSTRUCK_X64_USER_ADDRESS_LIMIT - 4096U, 4096U, 4096U));

    assert(!starstruck_x64_user_range_valid(0U, 1U, 1U));
    assert(!starstruck_x64_user_range_valid(0xFFFULL, 1U, 1U));
    assert(!starstruck_x64_user_range_valid(
        STARSTRUCK_X64_USER_ADDRESS_LIMIT, 1U, 1U));
    assert(!starstruck_x64_user_range_valid(
        STARSTRUCK_X64_USER_ADDRESS_LIMIT - 1U, 2U, 1U));
    assert(!starstruck_x64_user_range_valid(
        UINT64_MAX - 7U, 32U, 1U));
    assert(!starstruck_x64_user_range_valid(0x1000ULL, 0U, 1U));
    assert(!starstruck_x64_user_range_valid(0x1000ULL, 1U, 0U));
    assert(!starstruck_x64_user_range_valid(0x1000ULL, 1U, 3U));
    assert(!starstruck_x64_user_range_valid(0x1001ULL, 8U, 8U));
    assert(!starstruck_x64_user_range_valid(0x1000ULL, 8U, 8U) == 0);

    puts("x86-64 user range validation tests passed");
    return 0;
}
