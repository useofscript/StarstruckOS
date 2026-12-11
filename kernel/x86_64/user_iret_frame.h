#ifndef STARSTRUCK_X86_64_USER_IRET_FRAME_H
#define STARSTRUCK_X86_64_USER_IRET_FRAME_H

#include <stddef.h>
#include <stdint.h>

#define STARSTRUCK_X64_USER_CODE_SELECTOR 0x1BU
#define STARSTRUCK_X64_USER_DATA_SELECTOR 0x23U
#define STARSTRUCK_X64_USER_MIN_ADDRESS 0x0000000000001000ULL
#define STARSTRUCK_X64_USER_ADDRESS_LIMIT 0x0000800000000000ULL

/* Only arithmetic status flags are inherited; IF and reserved bit 1 are set. */
#define STARSTRUCK_X64_RFLAGS_USER_STATUS_MASK 0x00000000000008D5ULL
#define STARSTRUCK_X64_RFLAGS_USER_FIXED_MASK  0x0000000000000202ULL

/*
 * Memory layout consumed by IRETQ when returning from CPL0 to CPL3.
 * This is a data structure only: it does not execute the transition.
 */
struct starstruck_x64_user_iret_frame {
    uint64_t instruction_pointer;
    uint64_t code_segment;
    uint64_t rflags;
    uint64_t stack_pointer;
    uint64_t stack_segment;
};

/*
 * Build a sanitized five-word IRETQ frame.
 *
 * The caller remains responsible for proving that entry is mapped user-
 * executable memory, stack_pointer is the top of a writable user stack, and
 * both mappings belong to the target address space. This helper validates
 * address shape and ABI alignment only; it does not inspect page tables.
 *
 * On failure, frame is left unchanged.
 */
int starstruck_x64_build_user_iret_frame(
    struct starstruck_x64_user_iret_frame *frame,
    uint64_t entry,
    uint64_t stack_pointer,
    uint64_t requested_rflags);

_Static_assert(sizeof(struct starstruck_x64_user_iret_frame) == 40U,
               "user IRETQ frame must contain five qwords");
_Static_assert(offsetof(struct starstruck_x64_user_iret_frame, code_segment) == 8U,
               "IRETQ CS offset mismatch");
_Static_assert(offsetof(struct starstruck_x64_user_iret_frame, rflags) == 16U,
               "IRETQ RFLAGS offset mismatch");
_Static_assert(offsetof(struct starstruck_x64_user_iret_frame, stack_pointer) == 24U,
               "IRETQ RSP offset mismatch");
_Static_assert(offsetof(struct starstruck_x64_user_iret_frame, stack_segment) == 32U,
               "IRETQ SS offset mismatch");

#endif
