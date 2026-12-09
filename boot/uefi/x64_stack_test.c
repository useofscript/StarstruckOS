#include "x64_stack.h"

#include <assert.h>
#include <stdio.h>

static void test_valid_layout(void)
{
    struct starstruck_x64_stack_layout layout;
    assert(starstruck_x64_stack_layout_build(0x800000ULL, 17U, &layout) ==
           STARSTRUCK_X64_STACK_OK);
    assert(layout.allocation_base == 0x800000ULL);
    assert(layout.allocation_size == 17U * 4096U);
    assert(layout.guard_base == 0x800000ULL);
    assert(layout.usable_base == 0x801000ULL);
    assert(layout.usable_size == 16U * 4096U);
    assert(layout.stack_top == 0x811000ULL);
    assert((layout.stack_top & 0xFULL) == 0U);
    assert(layout.usable_page_count == 16U);
}

static void test_bounds_and_alignment(void)
{
    struct starstruck_x64_stack_layout layout;
    assert(starstruck_x64_stack_layout_build(0x800000ULL, 4U, &layout) ==
           STARSTRUCK_X64_STACK_LIMIT);
    assert(starstruck_x64_stack_layout_build(0x800000ULL, 2U, &layout) ==
           STARSTRUCK_X64_STACK_ARGUMENT);
    assert(starstruck_x64_stack_layout_build(0x800000ULL, 66U, &layout) ==
           STARSTRUCK_X64_STACK_LIMIT);
    assert(starstruck_x64_stack_layout_build(0x800001ULL, 17U, &layout) ==
           STARSTRUCK_X64_STACK_ALIGNMENT);
    assert(starstruck_x64_stack_layout_build(
        STARSTRUCK_X64_CANONICAL_LOWER_LIMIT - 4096U, 2U, &layout) ==
           STARSTRUCK_X64_STACK_RANGE);
    assert(starstruck_x64_stack_layout_build(UINT64_MAX - 4095U, 17U, &layout) ==
           STARSTRUCK_X64_STACK_RANGE);
    assert(starstruck_x64_stack_layout_build(
        STARSTRUCK_X64_CANONICAL_LOWER_LIMIT - 2U * 4096U, 2U, &layout) ==
           STARSTRUCK_X64_STACK_RANGE);
    assert(starstruck_x64_stack_layout_build(0x800000ULL, 17U, 0) ==
           STARSTRUCK_X64_STACK_ARGUMENT);
}

int main(void)
{
    test_valid_layout();
    test_bounds_and_alignment();
    puts("x86-64 kernel stack layout tests passed.");
    return 0;
}
