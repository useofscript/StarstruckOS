#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "interrupt_frame.h"

int main(void)
{
    struct starstruck_x64_interrupt_frame frame;

    memset(&frame, 0, sizeof(frame));
    frame.code_segment = 0x08U;
    frame.stack_pointer = 0x12345000U;
    frame.stack_segment = 0x10U;
    assert(!starstruck_x64_frame_from_user(&frame));
    assert(starstruck_x64_frame_user_stack_pointer(&frame) == 0U);
    assert(starstruck_x64_frame_user_stack_segment(&frame) == 0U);

    frame.code_segment = 0x1BU;
    frame.stack_pointer = 0x00007FFFFFFFE000ULL;
    frame.stack_segment = 0x23U;
    assert(starstruck_x64_frame_from_user(&frame));
    assert(starstruck_x64_frame_user_stack_pointer(&frame) ==
           0x00007FFFFFFFE000ULL);
    assert(starstruck_x64_frame_user_stack_segment(&frame) == 0x23U);

    frame.code_segment = 0x1AU;
    assert(!starstruck_x64_frame_from_user(&frame));
    assert(starstruck_x64_frame_user_stack_pointer(&frame) == 0U);
    assert(!starstruck_x64_frame_from_user(NULL));

    puts("x86-64 interrupt frame origin tests passed");
    return 0;
}
