#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "user_fault.h"

static void make_valid_frame(struct starstruck_x64_interrupt_frame *frame)
{
    memset(frame, 0, sizeof(*frame));
    frame->code_segment = STARSTRUCK_X64_USER_CODE_SELECTOR;
    frame->stack_segment = STARSTRUCK_X64_USER_DATA_SELECTOR;
    frame->vector = STARSTRUCK_X64_PAGE_FAULT_VECTOR;
    frame->error_code = 7U;
    frame->instruction_pointer = 0x700000001234ULL;
    frame->rflags = 0x202U;
    frame->stack_pointer = 0x70000000FFF0ULL;
}

int main(void)
{
    struct starstruck_x64_interrupt_frame frame;
    struct starstruck_x64_user_fault_record record;

    memset(&record, 0, sizeof(record));
    make_valid_frame(&frame);
    assert(starstruck_x64_user_fault_frame_valid(&frame));
    assert(starstruck_x64_user_fault_capture(
        &record, &frame, 42U, 0xFFFF800000001000ULL));
    assert(record.valid == 1U && record.task_id == 42U);
    assert(record.vector == STARSTRUCK_X64_PAGE_FAULT_VECTOR);
    assert(record.error_code == 7U);
    assert(record.instruction_pointer == frame.instruction_pointer);
    assert(record.rflags == frame.rflags);
    assert(record.user_stack_pointer == frame.stack_pointer);
    assert(record.user_stack_segment == frame.stack_segment);
    assert(record.fault_address == 0xFFFF800000001000ULL);

    frame.vector = 3U;
    assert(!starstruck_x64_user_fault_capture(&record, &frame, 42U, 0x1234U));
    assert(starstruck_x64_user_fault_capture(&record, &frame, 42U, 0U));

    make_valid_frame(&frame);
    frame.rflags |= (1ULL << 8) | (1ULL << 10) |
        (1ULL << 16) | (1ULL << 18) | (1ULL << 21);
    assert(starstruck_x64_user_fault_frame_valid(&frame));

    make_valid_frame(&frame);
    frame.code_segment = 0x08U;
    assert(!starstruck_x64_user_fault_frame_valid(&frame));
    make_valid_frame(&frame);
    frame.code_segment = 0x1FU;
    assert(!starstruck_x64_user_fault_frame_valid(&frame));
    make_valid_frame(&frame);
    frame.stack_segment = 0x10U;
    assert(!starstruck_x64_user_fault_frame_valid(&frame));
    make_valid_frame(&frame);
    frame.instruction_pointer = STARSTRUCK_X64_USER_ADDRESS_LIMIT;
    assert(!starstruck_x64_user_fault_frame_valid(&frame));
    make_valid_frame(&frame);
    frame.instruction_pointer = STARSTRUCK_X64_USER_MIN_ADDRESS - 1U;
    assert(!starstruck_x64_user_fault_frame_valid(&frame));
    make_valid_frame(&frame);
    frame.stack_pointer = STARSTRUCK_X64_USER_ADDRESS_LIMIT + 1U;
    assert(!starstruck_x64_user_fault_frame_valid(&frame));
    make_valid_frame(&frame);
    frame.rflags &= ~0x2ULL;
    assert(!starstruck_x64_user_fault_frame_valid(&frame));
    make_valid_frame(&frame);
    frame.rflags |= 3ULL << 12;
    assert(!starstruck_x64_user_fault_frame_valid(&frame));
    make_valid_frame(&frame);
    frame.rflags |= 1ULL << 3;
    assert(!starstruck_x64_user_fault_frame_valid(&frame));
    make_valid_frame(&frame);
    frame.rflags |= 1ULL << 5;
    assert(!starstruck_x64_user_fault_frame_valid(&frame));
    make_valid_frame(&frame);
    frame.rflags |= 1ULL << 15;
    assert(!starstruck_x64_user_fault_frame_valid(&frame));
    make_valid_frame(&frame);
    frame.rflags |= 1ULL << 22;
    assert(!starstruck_x64_user_fault_frame_valid(&frame));
    make_valid_frame(&frame);
    assert(!starstruck_x64_user_fault_capture(&record, &frame, 0U, 0U));
    assert(!starstruck_x64_user_fault_capture(&record, 0, 42U, 0U));
    assert(!starstruck_x64_user_fault_capture(0, &frame, 42U, 0U));
    frame.vector = 32U;
    assert(!starstruck_x64_user_fault_capture(&record, &frame, 42U, 0U));

    puts("x86-64 user fault record tests passed");
    return 0;
}
