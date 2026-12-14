#include "kernel_stack.h"

extern uint32_t starstruck_rust_kernel_stack_validate(
    const struct starstruck_kernel_stack *stack,
    const struct starstruck_vrange_allocator *ranges);
extern uint32_t starstruck_rust_kernel_stack_reserve(
    struct starstruck_kernel_stack *stack,
    struct starstruck_vrange_allocator *ranges,
    uint64_t usable_stack_pages);
extern uint32_t starstruck_rust_kernel_stack_release(
    struct starstruck_kernel_stack *stack,
    struct starstruck_vrange_allocator *ranges);

int starstruck_kernel_stack_validate(
    const struct starstruck_kernel_stack *stack,
    const struct starstruck_vrange_allocator *ranges)
{
    return starstruck_rust_kernel_stack_validate(stack, ranges) != 0U;
}

int starstruck_kernel_stack_reserve(
    struct starstruck_kernel_stack *stack,
    struct starstruck_vrange_allocator *ranges,
    uint64_t usable_stack_pages)
{
    return starstruck_rust_kernel_stack_reserve(
        stack, ranges, usable_stack_pages) != 0U;
}

int starstruck_kernel_stack_release(
    struct starstruck_kernel_stack *stack,
    struct starstruck_vrange_allocator *ranges)
{
    return starstruck_rust_kernel_stack_release(stack, ranges) != 0U;
}
