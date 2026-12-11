#ifndef STARSTRUCK_X86_64_INTERRUPT_FRAME_H
#define STARSTRUCK_X86_64_INTERRUPT_FRAME_H

#include <stddef.h>
#include <stdint.h>

/*
 * Stack layout produced by isr.S after saving all 15 general-purpose
 * registers. rsp/ss are present in the hardware frame only when the
 * interrupted context was running at a numerically higher privilege level.
 */
struct starstruck_x64_interrupt_frame {
    uint64_t r15, r14, r13, r12, r11, r10, r9, r8;
    uint64_t rdi, rsi, rbp, rbx, rdx, rcx, rax;
    uint64_t vector;
    uint64_t error_code;
    uint64_t instruction_pointer;
    uint64_t code_segment;
    uint64_t rflags;
    uint64_t stack_pointer;
    uint64_t stack_segment;
};

static inline int starstruck_x64_frame_from_user(
    const struct starstruck_x64_interrupt_frame *frame)
{
    return frame != NULL && (frame->code_segment & 0x3U) == 0x3U;
}

static inline uint64_t starstruck_x64_frame_user_stack_pointer(
    const struct starstruck_x64_interrupt_frame *frame)
{
    return starstruck_x64_frame_from_user(frame) ? frame->stack_pointer : 0U;
}

static inline uint16_t starstruck_x64_frame_user_stack_segment(
    const struct starstruck_x64_interrupt_frame *frame)
{
    return starstruck_x64_frame_from_user(frame)
        ? (uint16_t)frame->stack_segment : 0U;
}

_Static_assert(offsetof(struct starstruck_x64_interrupt_frame, vector) == 120U,
               "ISR vector offset must match isr.S");
_Static_assert(offsetof(struct starstruck_x64_interrupt_frame, error_code) == 128U,
               "ISR error-code offset must match isr.S");
_Static_assert(offsetof(struct starstruck_x64_interrupt_frame, instruction_pointer) == 136U,
               "ISR RIP offset must match isr.S");
_Static_assert(offsetof(struct starstruck_x64_interrupt_frame, code_segment) == 144U,
               "ISR CS offset must match isr.S");
_Static_assert(offsetof(struct starstruck_x64_interrupt_frame, rflags) == 152U,
               "ISR RFLAGS offset must match isr.S");
_Static_assert(offsetof(struct starstruck_x64_interrupt_frame, stack_pointer) == 160U,
               "ISR user RSP offset must match isr.S");
_Static_assert(offsetof(struct starstruck_x64_interrupt_frame, stack_segment) == 168U,
               "ISR user SS offset must match isr.S");

#endif
