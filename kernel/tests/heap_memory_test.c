#include <stdint.h>
#include <stdio.h>
#include <stdint.h>

#include "heap_memory.h"

/* Heap-memory tests exercise the range allocator and PMM/VMM primitives only.
 * Stub task/context symbols referenced by the monolithic Rust host archive. */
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

int starstruck_kernel_stack_validate(const void *stack, const void *ranges)
{
    (void)stack;
    (void)ranges;
    return 1;
}

int starstruck_kernel_stack_reserve(void *stack, void *ranges, uint64_t pages)
{
    (void)stack;
    (void)ranges;
    (void)pages;
    return 1;
}

int starstruck_kernel_stack_release(void *stack, void *ranges)
{
    (void)stack;
    (void)ranges;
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
static int expect(int condition, const char *message)
{
    if (!condition) {
        fprintf(stderr, "FAIL: %s\n", message);
        return 0;
    }
    return 1;
}

int main(void)
{
    uint64_t pages = 0U;
    int ok = 1;

    ok &= expect(starstruck_heap_memory_page_count(64U * 1024U, &pages) &&
                 pages == 16U, "64 KiB arena requires sixteen pages");
    ok &= expect(starstruck_heap_memory_page_count(4097U, &pages) &&
                 pages == 2U, "non-page-sized arena rounds upward");
    ok &= expect(starstruck_heap_memory_page_count(64U, &pages) &&
                 pages == 1U, "minimum heap arena is accepted");
    ok &= expect(!starstruck_heap_memory_page_count(63U, &pages),
                 "undersized heap arena is rejected");
    ok &= expect(!starstruck_heap_memory_page_count(
                     (size_t)STARSTRUCK_HEAP_MEMORY_MAX_PAGES *
                         (size_t)STARSTRUCK_HEAP_MEMORY_PAGE_SIZE + 1U,
                     &pages),
                 "arena larger than fixed backing capacity is rejected");
    ok &= expect(!starstruck_heap_memory_page_count(4096U, NULL),
                 "null page-count output is rejected");

    if (!ok)
        return 1;
    puts("x86-64 heap backing tests passed");
    return 0;
}
