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
    starstruck_syscall_context.retain_object = context->retain_object;
    starstruck_syscall_context.release_object = context->release_object;
    starstruck_syscall_context.object_context = context->object_context;
    starstruck_syscall_context.channels = context->channels;
    starstruck_syscall_context.spawner = context->spawner;
    starstruck_syscall_context_configured = 1U;
    return 1;
}

int starstruck_x64_syscall_entry_set_object_ops(
    starstruck_x64_syscall_retain_fn retain,
    starstruck_x64_syscall_release_fn release,
    void *object_context)
{
    if (starstruck_syscall_context_configured == 0U)
        return 0;
    if ((retain == 0) != (release == 0) ||
        (retain == 0 && object_context != 0))
        return 0;

    starstruck_syscall_context.retain_object = retain;
    starstruck_syscall_context.release_object = release;
    starstruck_syscall_context.object_context = object_context;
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
