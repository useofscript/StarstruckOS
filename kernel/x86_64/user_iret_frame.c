#include "user_iret_frame.h"

#include <stddef.h>

_Static_assert(STARSTRUCK_X64_USER_DATA_SELECTOR == 0x23U, "assembly user data selector changed");
_Static_assert(offsetof(struct starstruck_x64_user_iret_frame, instruction_pointer) == 0U, "IRETQ RIP offset changed");
_Static_assert(offsetof(struct starstruck_x64_user_iret_frame, code_segment) == 8U, "IRETQ CS offset changed");
_Static_assert(offsetof(struct starstruck_x64_user_iret_frame, rflags) == 16U, "IRETQ RFLAGS offset changed");
_Static_assert(offsetof(struct starstruck_x64_user_iret_frame, stack_pointer) == 24U, "IRETQ RSP offset changed");
_Static_assert(offsetof(struct starstruck_x64_user_iret_frame, stack_segment) == 32U, "IRETQ SS offset changed");
_Static_assert(sizeof(struct starstruck_x64_user_iret_frame) == 40U, "IRETQ frame size changed");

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
