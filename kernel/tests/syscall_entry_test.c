#include <assert.h>
#include <stdint.h>

#include "syscall_entry.h"

static int dispatch_calls;

int starstruck_x64_syscall_dispatch(
    struct starstruck_x64_syscall_context *context,
    struct starstruck_x64_interrupt_frame *frame)
{
    assert(context != 0);
    assert(frame != 0);
    ++dispatch_calls;
    return 1;
}

int main(void)
{
    struct starstruck_x64_scheduler scheduler = {0};
    struct starstruck_x64_syscall_context context = {
        &scheduler, 0, 0
    };
    struct starstruck_x64_interrupt_frame frame = {0};

    assert(!starstruck_x64_syscall_entry_configure(0));
    assert(!starstruck_x64_syscall_entry_dispatch(&frame));
    assert(!starstruck_x64_syscall_entry_configure(
        &(struct starstruck_x64_syscall_context){0}));
    assert(starstruck_x64_syscall_entry_configure(&context));
    assert(!starstruck_x64_syscall_entry_configure(&context));
    assert(starstruck_x64_syscall_entry_dispatch(&frame));
    assert(dispatch_calls == 1);
    assert(!starstruck_x64_syscall_entry_dispatch(0));
    assert(dispatch_calls == 1);

    return 0;
}
