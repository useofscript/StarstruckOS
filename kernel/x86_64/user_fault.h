#ifndef STARSTRUCK_X86_64_USER_FAULT_H
#define STARSTRUCK_X86_64_USER_FAULT_H
#include <stdint.h>
#include "interrupt_frame.h"
#include "user_iret_frame.h"
#define STARSTRUCK_X64_NO_TASK_ID 0ULL
#define STARSTRUCK_X64_PAGE_FAULT_VECTOR 14ULL

/* Diagnostic snapshot only; it does not authorize resuming or terminating a task. */
struct starstruck_x64_user_fault_record {
    uint64_t task_id, vector, error_code, instruction_pointer, rflags;
    uint64_t user_stack_pointer, user_stack_segment, fault_address;
    uint8_t valid;
};

/*
 * Reject malformed privilege-transition frames before recording them.
 * The selectors must be the kernel's configured user descriptors, RIP/RSP
 * must remain in the lower user virtual window, and privileged/reserved
 * RFLAGS fields must not be set. CR2 is retained verbatim for #PF because
 * the attempted access may have targeted a non-user canonical address.
 */
static inline int starstruck_x64_user_fault_frame_valid(
    const struct starstruck_x64_interrupt_frame *frame)
{
    const uint64_t forbidden_rflags =
        (3ULL << 12) | (1ULL << 14) | (1ULL << 17) | (3ULL << 19);

    if (frame == 0 || !starstruck_x64_frame_from_user(frame) ||
        frame->code_segment != STARSTRUCK_X64_USER_CODE_SELECTOR ||
        frame->stack_segment != STARSTRUCK_X64_USER_DATA_SELECTOR ||
        frame->instruction_pointer < STARSTRUCK_X64_USER_MIN_ADDRESS ||
        frame->instruction_pointer >= STARSTRUCK_X64_USER_ADDRESS_LIMIT ||
        frame->stack_pointer < STARSTRUCK_X64_USER_MIN_ADDRESS ||
        frame->stack_pointer > STARSTRUCK_X64_USER_ADDRESS_LIMIT ||
        (frame->rflags & 0x2ULL) == 0U ||
        (frame->rflags & forbidden_rflags) != 0U ||
        (frame->rflags >> 22) != 0U)
        return 0;

    return 1;
}

static inline int starstruck_x64_user_fault_capture(
    struct starstruck_x64_user_fault_record *record,
    const struct starstruck_x64_interrupt_frame *frame,
    uint64_t task_id, uint64_t fault_address)
{
    if (record == 0 || task_id == STARSTRUCK_X64_NO_TASK_ID ||
        !starstruck_x64_user_fault_frame_valid(frame) ||
        frame->vector > 31U ||
        (frame->vector != STARSTRUCK_X64_PAGE_FAULT_VECTOR && fault_address != 0U))
        return 0;
    record->task_id = task_id;
    record->vector = frame->vector;
    record->error_code = frame->error_code;
    record->instruction_pointer = frame->instruction_pointer;
    record->rflags = frame->rflags;
    record->user_stack_pointer = frame->stack_pointer;
    record->user_stack_segment = frame->stack_segment;
    record->fault_address = fault_address;
    record->valid = 1U;
    return 1;
}
#endif
