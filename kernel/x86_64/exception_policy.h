#ifndef STARSTRUCK_X86_64_EXCEPTION_POLICY_H
#define STARSTRUCK_X86_64_EXCEPTION_POLICY_H

#include "interrupt_frame.h"

enum starstruck_x64_exception_disposition {
    STARSTRUCK_X64_EXCEPTION_KERNEL_FATAL = 0,
    STARSTRUCK_X64_EXCEPTION_RESUME_KERNEL_BREAKPOINT = 1,
    STARSTRUCK_X64_EXCEPTION_USER_FAULT = 2
};

/*
 * Classify exceptions without attempting recovery.
 *
 * A user-origin exception is always a process fault, including #BP. Until
 * process termination and fault containment are implemented, the live
 * dispatcher must fail closed rather than return to that user context.
 * Only the intentional kernel #BP probe is resumable.
 */
static inline enum starstruck_x64_exception_disposition
starstruck_x64_exception_classify(
    const struct starstruck_x64_interrupt_frame *frame)
{
    if (frame == 0)
        return STARSTRUCK_X64_EXCEPTION_KERNEL_FATAL;

    if (starstruck_x64_frame_from_user(frame))
        return STARSTRUCK_X64_EXCEPTION_USER_FAULT;

    if (frame->vector == 3U)
        return STARSTRUCK_X64_EXCEPTION_RESUME_KERNEL_BREAKPOINT;

    return STARSTRUCK_X64_EXCEPTION_KERNEL_FATAL;
}

#endif
