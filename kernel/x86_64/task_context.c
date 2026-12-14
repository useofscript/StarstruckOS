#include "task_context.h"

#include <stddef.h>

/* The Rust kernel is built with panic=abort; no unwinder is provided. */
void rust_eh_personality(void)
{
}


_Static_assert(offsetof(struct starstruck_x64_task_context, rsp) == 0U, "context RSP offset changed");
_Static_assert(offsetof(struct starstruck_x64_task_context, rip) == 8U, "context RIP offset changed");
_Static_assert(offsetof(struct starstruck_x64_task_context, rbx) == 16U, "context RBX offset changed");
_Static_assert(offsetof(struct starstruck_x64_task_context, rbp) == 24U, "context RBP offset changed");
_Static_assert(offsetof(struct starstruck_x64_task_context, r12) == 32U, "context R12 offset changed");
_Static_assert(offsetof(struct starstruck_x64_task_context, r13) == 40U, "context R13 offset changed");
_Static_assert(offsetof(struct starstruck_x64_task_context, r14) == 48U, "context R14 offset changed");
_Static_assert(offsetof(struct starstruck_x64_task_context, r15) == 56U, "context R15 offset changed");
_Static_assert(offsetof(struct starstruck_x64_task_context, stack_base) == 64U, "context stack base offset changed");
_Static_assert(offsetof(struct starstruck_x64_task_context, stack_size) == 72U, "context stack size offset changed");
_Static_assert(offsetof(struct starstruck_x64_task_context, flags) == 80U, "context flags offset changed");
_Static_assert(offsetof(struct starstruck_x64_task_context, xstate_area) == 128U, "XSAVE area offset changed");
_Static_assert(sizeof(struct starstruck_x64_task_context) == 4224U, "context size changed");
_Static_assert(_Alignof(struct starstruck_x64_task_context) >= 64U, "context alignment is insufficient");

extern uint32_t starstruck_rust_task_context_prepare_current(
    struct starstruck_x64_task_context *context,
    uint64_t stack_base,
    uint64_t stack_size);
extern uint32_t starstruck_rust_task_context_valid(
    const struct starstruck_x64_task_context *context);
extern uint32_t starstruck_rust_task_context_initialize(
    struct starstruck_x64_task_context *context,
    uint64_t stack_base,
    uint64_t stack_size,
    starstruck_x64_task_entry entry,
    void *argument,
    starstruck_x64_task_exit on_exit);
extern uint32_t starstruck_rust_task_context_switch(
    struct starstruck_x64_task_context *current,
    struct starstruck_x64_task_context *next);

int starstruck_x64_task_context_prepare_current(
    struct starstruck_x64_task_context *context,
    uint64_t stack_base,
    uint64_t stack_size)
{
    return starstruck_rust_task_context_prepare_current(
        context, stack_base, stack_size) != 0U;
}

int starstruck_x64_task_context_initialize(
    struct starstruck_x64_task_context *context,
    uint64_t stack_base,
    uint64_t stack_size,
    starstruck_x64_task_entry entry,
    void *argument,
    starstruck_x64_task_exit on_exit)
{
    return starstruck_rust_task_context_initialize(
        context, stack_base, stack_size, entry, argument, on_exit) != 0U;
}

int starstruck_x64_task_context_valid(
    const struct starstruck_x64_task_context *context)
{
    return starstruck_rust_task_context_valid(context) != 0U;
}

int starstruck_x64_task_context_switch(
    struct starstruck_x64_task_context *current,
    struct starstruck_x64_task_context *next)
{
    return starstruck_rust_task_context_switch(current, next) != 0U;
}
