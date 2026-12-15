#include <assert.h>
#include <stdint.h>

#include "syscall_entry.h"

static int dispatch_calls;
static struct starstruck_x64_scheduler *expected_scheduler;
static starstruck_x64_syscall_write_fn expected_write;
static void *expected_write_context;
static struct starstruck_x64_syscall_context *original_context;

static int test_write(void *context, const char *bytes, size_t length)
{
    (void)context;
    (void)bytes;
    (void)length;
    return 1;
}

int starstruck_x64_syscall_dispatch(
    struct starstruck_x64_syscall_context *context,
    struct starstruck_x64_interrupt_frame *frame)
{
    assert(context != 0);
    assert(frame != 0);
    assert(context != original_context);
    assert(context->scheduler == expected_scheduler);
    assert(context->write == expected_write);
    assert(context->write_context == expected_write_context);
    ++dispatch_calls;
    return 1;
}

int main(void)
{
    struct starstruck_x64_scheduler scheduler = {0};
    uint8_t output_state = 0U;
    struct starstruck_x64_syscall_context context = {
        &scheduler, test_write, &output_state, NULL, NULL, NULL
    };
    struct starstruck_x64_interrupt_frame frame = {0};

    expected_scheduler = &scheduler;
    expected_write = test_write;
    expected_write_context = &output_state;
    original_context = &context;

    assert(!starstruck_x64_syscall_entry_configure(0));
    assert(!starstruck_x64_syscall_entry_dispatch(&frame));
    assert(!starstruck_x64_syscall_entry_configure(
        &(struct starstruck_x64_syscall_context){0}));
    assert(starstruck_x64_syscall_entry_configure(&context));

    /* Mutating the caller-owned object must not redirect configured dispatch. */
    context.scheduler = 0;
    context.write = 0;
    context.write_context = 0;

    assert(!starstruck_x64_syscall_entry_configure(&context));
    assert(starstruck_x64_syscall_entry_dispatch(&frame));
    assert(dispatch_calls == 1);
    assert(!starstruck_x64_syscall_entry_dispatch(0));
    assert(dispatch_calls == 1);

    return 0;
}
