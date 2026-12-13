#include "syscall_entry.h"

static struct starstruck_x64_syscall_context *starstruck_syscall_context;

int starstruck_x64_syscall_entry_configure(
    struct starstruck_x64_syscall_context *context)
{
    if (context == 0 || context->scheduler == 0 ||
        starstruck_syscall_context != 0)
        return 0;

    starstruck_syscall_context = context;
    return 1;
}

int starstruck_x64_syscall_entry_dispatch(
    struct starstruck_x64_interrupt_frame *frame)
{
    struct starstruck_x64_syscall_context *context =
        starstruck_syscall_context;

    if (context == 0 || frame == 0)
        return 0;

    return starstruck_x64_syscall_dispatch(context, frame);
}
