#include <assert.h>
#include <stdint.h>
#include <stdio.h>

#include "kernel_stack.h"

static void test_reserve_layout_and_guard_pages(void)
{
    struct starstruck_vrange_allocator ranges;
    struct starstruck_kernel_stack stack;

    assert(starstruck_vrange_init(&ranges, 0x0000600000000000ULL,
        16ULL * 1024ULL * 1024ULL));
    assert(starstruck_kernel_stack_reserve(&stack, &ranges, 4U));
    assert(starstruck_kernel_stack_validate(&stack, &ranges));
    assert(stack.reservation_pages == 6U);
    assert(stack.stack_base == stack.reservation_base + 4096U);
    assert(stack.stack_size == 4U * 4096U);
    assert(stack.stack_base + stack.stack_size + 4096U ==
        stack.reservation_base + stack.reservation_pages * 4096U);
    assert(ranges.allocated_pages == 6U);
}

static void test_multiple_stacks_and_release(void)
{
    struct starstruck_vrange_allocator ranges;
    struct starstruck_kernel_stack first;
    struct starstruck_kernel_stack second;
    uint64_t first_base;

    assert(starstruck_vrange_init(&ranges, 0x0000600000000000ULL,
        16ULL * 1024ULL * 1024ULL));
    assert(starstruck_kernel_stack_reserve(&first, &ranges, 8U));
    assert(starstruck_kernel_stack_reserve(&second, &ranges, 16U));
    first_base = first.reservation_base;
    assert(first.reservation_base + first.reservation_pages * 4096U <=
        second.reservation_base);
    assert(starstruck_kernel_stack_release(&first, &ranges));
    assert(!starstruck_kernel_stack_validate(&first, &ranges));
    assert(starstruck_kernel_stack_reserve(&first, &ranges, 4U));
    assert(first.reservation_base == first_base);
    assert(starstruck_kernel_stack_validate(&second, &ranges));
    assert(starstruck_kernel_stack_release(&first, &ranges));
    assert(starstruck_kernel_stack_release(&second, &ranges));
    assert(ranges.allocated_pages == 0U);
    assert(starstruck_vrange_validate(&ranges));
}

static void test_reject_invalid_requests_and_corruption(void)
{
    struct starstruck_vrange_allocator ranges;
    struct starstruck_kernel_stack stack;

    assert(starstruck_vrange_init(&ranges, 0x0000600000000000ULL,
        16ULL * 1024ULL * 1024ULL));
    assert(!starstruck_kernel_stack_reserve(&stack, &ranges, 3U));
    assert(!starstruck_kernel_stack_reserve(&stack, &ranges, 65U));
    assert(!starstruck_kernel_stack_reserve(0, &ranges, 4U));
    assert(!starstruck_kernel_stack_reserve(&stack, 0, 4U));
    assert(ranges.allocated_pages == 0U);

    assert(starstruck_kernel_stack_reserve(&stack, &ranges, 4U));
    ++stack.stack_base;
    assert(!starstruck_kernel_stack_validate(&stack, &ranges));
    assert(!starstruck_kernel_stack_release(&stack, &ranges));
    assert(ranges.allocated_pages == 6U);
}

int main(void)
{
    test_reserve_layout_and_guard_pages();
    test_multiple_stacks_and_release();
    test_reject_invalid_requests_and_corruption();
    puts("x86-64 kernel stack reservation tests passed");
    return 0;
}
