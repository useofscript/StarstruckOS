#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "user_iret_frame.h"

int main(void)
{
    struct starstruck_x64_user_iret_frame frame;
    struct starstruck_x64_user_iret_frame original;

    memset(&frame, 0xA5, sizeof(frame));
    assert(starstruck_x64_build_user_iret_frame(
        &frame, 0x0000000000401000ULL, 0x00007FFFFFFFE000ULL,
        UINT64_MAX));
    assert(frame.instruction_pointer == 0x0000000000401000ULL);
    assert(frame.code_segment == STARSTRUCK_X64_USER_CODE_SELECTOR);
    assert(frame.rflags ==
        (STARSTRUCK_X64_RFLAGS_USER_STATUS_MASK |
         STARSTRUCK_X64_RFLAGS_USER_FIXED_MASK));
    assert((frame.rflags & ((3ULL << 12) | (1ULL << 14) |
                            (1ULL << 17) | (1ULL << 10) |
                            (1ULL << 8) | (1ULL << 16))) == 0U);
    assert(frame.stack_pointer == 0x00007FFFFFFFE000ULL);
    assert(frame.stack_segment == STARSTRUCK_X64_USER_DATA_SELECTOR);

    original = frame;
    assert(!starstruck_x64_build_user_iret_frame(
        &frame, 0U, 0x00007FFFFFFFE000ULL, 0U));
    assert(memcmp(&frame, &original, sizeof(frame)) == 0);
    assert(!starstruck_x64_build_user_iret_frame(
        &frame, STARSTRUCK_X64_USER_ADDRESS_LIMIT,
        0x00007FFFFFFFE000ULL, 0U));
    assert(memcmp(&frame, &original, sizeof(frame)) == 0);
    assert(!starstruck_x64_build_user_iret_frame(
        &frame, 0x400000U, 0x00007FFFFFFFE008ULL, 0U));
    assert(memcmp(&frame, &original, sizeof(frame)) == 0);
    assert(!starstruck_x64_build_user_iret_frame(
        &frame, 0x400000U, STARSTRUCK_X64_USER_ADDRESS_LIMIT, 0U));
    assert(memcmp(&frame, &original, sizeof(frame)) == 0);
    assert(!starstruck_x64_build_user_iret_frame(NULL, 0x400000U,
                                                 0x70000000ULL, 0U));

    puts("x86-64 user IRETQ frame builder tests passed");
    return 0;
}
