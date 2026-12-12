#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "exception_policy.h"

int main(void)
{
    struct starstruck_x64_interrupt_frame frame;

    assert(starstruck_x64_exception_classify(0) ==
           STARSTRUCK_X64_EXCEPTION_KERNEL_FATAL);

    memset(&frame, 0, sizeof(frame));
    frame.code_segment = 0x08U;
    frame.vector = 3U;
    assert(starstruck_x64_exception_classify(&frame) ==
           STARSTRUCK_X64_EXCEPTION_RESUME_KERNEL_BREAKPOINT);

    frame.vector = 14U;
    assert(starstruck_x64_exception_classify(&frame) ==
           STARSTRUCK_X64_EXCEPTION_KERNEL_FATAL);

    frame.code_segment = 0x1BU;
    frame.vector = 3U;
    assert(starstruck_x64_exception_classify(&frame) ==
           STARSTRUCK_X64_EXCEPTION_USER_FAULT);

    frame.vector = 14U;
    assert(starstruck_x64_exception_classify(&frame) ==
           STARSTRUCK_X64_EXCEPTION_USER_FAULT);

    puts("x86-64 exception policy tests passed");
    return 0;
}
