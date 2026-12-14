#include <assert.h>
#include <stdint.h>
#include <stdio.h>

#include "kernel_stack.h"

/* The virtual-stack tests use the Rust archive but do not exercise task
 * contexts, physical stack backing, or task-runtime lifecycle operations. */
uint32_t starstruck_x64_xstate_mode = 0U;
uint32_t starstruck_x64_xstate_area_size = 512U;
uint64_t starstruck_x64_xstate_mask = 3U;

void rust_eh_personality(void)
{
}

void starstruck_x64_task_start(void)
{
}

void starstruck_x64_task_context_switch_asm(void *current, const void *next)
{
    (void)current;
    (void)next;
}

int starstruck_x64_task_context_initialize(
    void *context, uint64_t stack_base, uint64_t stack_size,
    void (*entry)(void), void *argument, void (*on_exit)(void))
{
    (void)context;
    (void)stack_base;
    (void)stack_size;
    (void)entry;
    (void)argument;
    (void)on_exit;
    return 1;
}

int starstruck_x64_task_context_valid(const void *context)
{
    (void)context;
    return 1;
}

void starstruck_kernel_stack_backing_init(void *backing)
{
    (void)backing;
}

int starstruck_kernel_stack_backing_validate(const void *backing, const void *ranges)
{
    (void)backing;
    (void)ranges;
    return 1;
}

int starstruck_kernel_stack_backing_reserve(
    void *backing, void *ranges, void *pmm, void *vmm, uint64_t pages)
{
    (void)backing;
    (void)ranges;
    (void)pmm;
    (void)vmm;
    (void)pages;
    return 1;
}

int starstruck_kernel_stack_backing_release(void *backing, void *ranges, void *pmm, void *vmm)
{
    (void)backing;
    (void)ranges;
    (void)pmm;
    (void)vmm;
    return 1;
}

int starstruck_pmm_validate(const void *pmm)
{
    (void)pmm;
    return 1;
}

int starstruck_pmm_alloc_page(void *pmm, uint64_t *physical_address_out)
{
    (void)pmm;
    (void)physical_address_out;
    return 1;
}

int starstruck_pmm_free_page(void *pmm, uint64_t physical_address)
{
    (void)pmm;
    (void)physical_address;
    return 1;
}

int starstruck_vmm_map_page(void *vmm, void *pmm, uint64_t physical_address, uint64_t virtual_address)
{
    (void)vmm;
    (void)pmm;
    (void)physical_address;
    (void)virtual_address;
    return 1;
}

int starstruck_vmm_unmap_page(void *vmm, void *pmm, uint64_t physical_address, uint64_t virtual_address)
{
    (void)vmm;
    (void)pmm;
    (void)physical_address;
    (void)virtual_address;
    return 1;
}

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
