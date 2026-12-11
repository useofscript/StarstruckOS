#include "user_iret_frame.h"

int starstruck_x64_build_user_iret_frame(
    struct starstruck_x64_user_iret_frame *frame,
    uint64_t entry,
    uint64_t stack_pointer,
    uint64_t requested_rflags)
{
    struct starstruck_x64_user_iret_frame candidate;

    if (frame == 0 || ((uintptr_t)frame & 7U) != 0U)
        return 0;

    if (entry < STARSTRUCK_X64_USER_MIN_ADDRESS ||
        entry >= STARSTRUCK_X64_USER_ADDRESS_LIMIT ||
        stack_pointer < STARSTRUCK_X64_USER_MIN_ADDRESS ||
        stack_pointer >= STARSTRUCK_X64_USER_ADDRESS_LIMIT ||
        (stack_pointer & 0xFULL) != 0U)
        return 0;

    candidate.instruction_pointer = entry;
    candidate.code_segment = STARSTRUCK_X64_USER_CODE_SELECTOR;
    candidate.rflags = (requested_rflags &
        STARSTRUCK_X64_RFLAGS_USER_STATUS_MASK) |
        STARSTRUCK_X64_RFLAGS_USER_FIXED_MASK;
    candidate.stack_pointer = stack_pointer;
    candidate.stack_segment = STARSTRUCK_X64_USER_DATA_SELECTOR;

    *frame = candidate;
    return 1;
}
