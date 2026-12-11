#include "kernel_stack.h"

static void clear_stack(struct starstruck_kernel_stack *stack)
{
    volatile uint8_t *bytes = (volatile uint8_t *)stack;
    uint64_t i;
    for (i = 0U; i < sizeof(*stack); ++i)
        bytes[i] = 0U;
}

static int layout_valid(const struct starstruck_kernel_stack *stack)
{
    uint64_t reservation_bytes;
    uint64_t stack_bytes;
    uint64_t reservation_end;

    if (stack == 0 || stack->reservation_base < STARSTRUCK_KERNEL_STACK_PAGE_SIZE ||
        (stack->reservation_base & (STARSTRUCK_KERNEL_STACK_PAGE_SIZE - 1U)) != 0U ||
        stack->reservation_pages < STARSTRUCK_KERNEL_STACK_MIN_PAGES +
            STARSTRUCK_KERNEL_STACK_GUARD_PAGES ||
        stack->reservation_pages > STARSTRUCK_KERNEL_STACK_MAX_PAGES +
            STARSTRUCK_KERNEL_STACK_GUARD_PAGES ||
        stack->reservation_pages > UINT64_MAX / STARSTRUCK_KERNEL_STACK_PAGE_SIZE)
        return 0;

    reservation_bytes = stack->reservation_pages * STARSTRUCK_KERNEL_STACK_PAGE_SIZE;
    if (reservation_bytes > UINT64_MAX - stack->reservation_base)
        return 0;
    reservation_end = stack->reservation_base + reservation_bytes;
    if (reservation_end > STARSTRUCK_KERNEL_STACK_LOWER_LIMIT)
        return 0;

    stack_bytes = (stack->reservation_pages -
        STARSTRUCK_KERNEL_STACK_GUARD_PAGES) * STARSTRUCK_KERNEL_STACK_PAGE_SIZE;
    if (stack->stack_base != stack->reservation_base +
            STARSTRUCK_KERNEL_STACK_PAGE_SIZE ||
        stack->stack_size != stack_bytes ||
        stack->stack_size < STARSTRUCK_KERNEL_STACK_MIN_PAGES *
            STARSTRUCK_KERNEL_STACK_PAGE_SIZE ||
        (stack->stack_size & (STARSTRUCK_KERNEL_STACK_PAGE_SIZE - 1U)) != 0U)
        return 0;

    return stack->stack_base + stack->stack_size + STARSTRUCK_KERNEL_STACK_PAGE_SIZE
        == reservation_end;
}

int starstruck_kernel_stack_validate(
    const struct starstruck_kernel_stack *stack,
    const struct starstruck_vrange_allocator *ranges)
{
    uint64_t i;

    if (!layout_valid(stack) || ranges == 0 ||
        !starstruck_vrange_validate(ranges))
        return 0;

    for (i = 0U; i < ranges->allocated_range_count; ++i) {
        if (ranges->allocated_ranges[i].virtual_base == stack->reservation_base &&
            ranges->allocated_ranges[i].page_count == stack->reservation_pages)
            return 1;
    }
    return 0;
}

int starstruck_kernel_stack_reserve(
    struct starstruck_kernel_stack *stack,
    struct starstruck_vrange_allocator *ranges,
    uint64_t usable_stack_pages)
{
    uint64_t reservation_pages;

    if (stack == 0 || ranges == 0 ||
        !starstruck_vrange_validate(ranges) ||
        usable_stack_pages < STARSTRUCK_KERNEL_STACK_MIN_PAGES ||
        usable_stack_pages > STARSTRUCK_KERNEL_STACK_MAX_PAGES ||
        usable_stack_pages > UINT64_MAX - STARSTRUCK_KERNEL_STACK_GUARD_PAGES)
        return 0;

    reservation_pages = usable_stack_pages + STARSTRUCK_KERNEL_STACK_GUARD_PAGES;
    clear_stack(stack);
    if (!starstruck_vrange_alloc(ranges, reservation_pages,
            &stack->reservation_base))
        return 0;

    stack->reservation_pages = reservation_pages;
    stack->stack_base = stack->reservation_base +
        STARSTRUCK_KERNEL_STACK_PAGE_SIZE;
    stack->stack_size = usable_stack_pages * STARSTRUCK_KERNEL_STACK_PAGE_SIZE;

    if (!starstruck_kernel_stack_validate(stack, ranges)) {
        (void)starstruck_vrange_free(ranges, stack->reservation_base,
            stack->reservation_pages);
        clear_stack(stack);
        return 0;
    }
    return 1;
}

int starstruck_kernel_stack_release(
    struct starstruck_kernel_stack *stack,
    struct starstruck_vrange_allocator *ranges)
{
    if (!starstruck_kernel_stack_validate(stack, ranges))
        return 0;
    if (!starstruck_vrange_free(ranges, stack->reservation_base,
            stack->reservation_pages))
        return 0;
    clear_stack(stack);
    return 1;
}
