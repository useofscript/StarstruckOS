#include "syscall_entry.h"

static struct starstruck_x64_syscall_context starstruck_syscall_context;
static uint8_t starstruck_syscall_context_configured;

int starstruck_x64_syscall_entry_configure(
    struct starstruck_x64_syscall_context *context)
{
    if (context == 0 || context->scheduler == 0 ||
        starstruck_syscall_context_configured != 0U)
        return 0;

    starstruck_syscall_context.scheduler = context->scheduler;
    starstruck_syscall_context.write = context->write;
    starstruck_syscall_context.write_context = context->write_context;
    starstruck_syscall_context_configured = 1U;
    return 1;
}

int starstruck_x64_syscall_entry_dispatch(
    struct starstruck_x64_interrupt_frame *frame)
{
    if (starstruck_syscall_context_configured == 0U || frame == 0)
        return 0;

    return starstruck_x64_syscall_dispatch(
        &starstruck_syscall_context, frame);
}
