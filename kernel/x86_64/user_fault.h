#ifndef STARSTRUCK_X86_64_USER_FAULT_H
#define STARSTRUCK_X86_64_USER_FAULT_H
#include <stdint.h>
#include "interrupt_frame.h"
#define STARSTRUCK_X64_NO_TASK_ID 0ULL
#define STARSTRUCK_X64_PAGE_FAULT_VECTOR 14ULL
/* Diagnostic snapshot only; it does not authorize resuming or terminating a task. */
struct starstruck_x64_user_fault_record {
    uint64_t task_id, vector, error_code, instruction_pointer, rflags;
    uint64_t user_stack_pointer, user_stack_segment, fault_address;
    uint8_t valid;
};
static inline int starstruck_x64_user_fault_capture(
    struct starstruck_x64_user_fault_record *record,
    const struct starstruck_x64_interrupt_frame *frame,
    uint64_t task_id, uint64_t fault_address)
{
    if (record == 0 || frame == 0 ||
        !starstruck_x64_frame_from_user(frame) || frame->vector > 31U ||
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
