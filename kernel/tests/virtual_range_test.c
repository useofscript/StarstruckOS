#include <assert.h>
#include <stdint.h>

#include "virtual_range.h"

_Static_assert(sizeof(struct starstruck_vrange) == 16U, "virtual range ABI size changed");
_Static_assert(sizeof(struct starstruck_vrange_allocator) == 6192U,
               "virtual range allocator ABI size changed");
_Static_assert(offsetof(struct starstruck_vrange_allocator, allocated_ranges) == 2048U,
               "virtual range allocation offset changed");

/* This test covers only the virtual range allocator. Stub unrelated symbols
 * referenced by other modules in the monolithic Rust host archive. */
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
#define BASE 0x0000001000000000ULL
#define PAGE STARSTRUCK_VRANGE_PAGE_SIZE

static void test_split_exhaust_and_reuse(void)
{
    struct starstruck_vrange_allocator a;
    uint64_t x, y, z;
    assert(starstruck_vrange_init(&a, BASE, 8U * PAGE));
    assert(starstruck_vrange_validate(&a));
    assert(starstruck_vrange_alloc(&a, 3U, &x) && x == BASE);
    assert(starstruck_vrange_alloc(&a, 2U, &y) && y == BASE + 3U * PAGE);
    assert(starstruck_vrange_alloc(&a, 3U, &z) && z == BASE + 5U * PAGE);
    assert(!starstruck_vrange_alloc(&a, 1U, &z));
    assert(starstruck_vrange_validate(&a));
    assert(starstruck_vrange_free(&a, y, 2U));
    assert(starstruck_vrange_free(&a, x, 3U));
    assert(starstruck_vrange_free(&a, z, 3U));
    assert(a.free_range_count == 1U && a.free_pages == 8U);
    assert(starstruck_vrange_validate(&a));
}

static void test_reject_invalid_and_double_free(void)
{
    struct starstruck_vrange_allocator a;
    uint64_t x;
    assert(!starstruck_vrange_init(&a, 0U, PAGE));
    assert(!starstruck_vrange_init(&a, BASE, 0U));
    assert(!starstruck_vrange_init(&a, STARSTRUCK_VRANGE_LOWER_LIMIT - PAGE, 2U * PAGE));
    assert(!starstruck_vrange_init(&a, UINT64_MAX - PAGE, 4U * PAGE));
    assert(starstruck_vrange_init(&a, BASE + 1U, 5U * PAGE + 1U));
    assert(a.managed_base == BASE + PAGE);
    assert(a.managed_pages == 4U);
    assert(starstruck_vrange_alloc(&a, 2U, &x));
    assert(!starstruck_vrange_free(&a, x + PAGE, 1U));
    assert(!starstruck_vrange_free(&a, x, 3U));
    assert(starstruck_vrange_free(&a, x, 2U));
    assert(!starstruck_vrange_free(&a, x, 2U));
    assert(!starstruck_vrange_free(&a, x + 1U, 1U));
    assert(!starstruck_vrange_alloc(&a, UINT64_MAX, &x));
    assert(starstruck_vrange_validate(&a));
}

static void test_fragmentation_and_coalescing(void)
{
    struct starstruck_vrange_allocator a;
    uint64_t p[8], q;
    assert(starstruck_vrange_init(&a, BASE, 16U * PAGE));
    for (size_t i = 0U; i < 8U; ++i)
        assert(starstruck_vrange_alloc(&a, 2U, &p[i]));
    assert(starstruck_vrange_free(&a, p[1], 2U));
    assert(starstruck_vrange_free(&a, p[3], 2U));
    assert(starstruck_vrange_alloc(&a, 4U, &q) == 0);
    assert(starstruck_vrange_free(&a, p[2], 2U));
    assert(starstruck_vrange_free(&a, p[0], 2U));
    assert(starstruck_vrange_alloc(&a, 8U, &q));
    assert(q == BASE);
    assert(starstruck_vrange_validate(&a));
}


static void test_full_metadata_coalescing(void)
{
    struct starstruck_vrange_allocator a;
    uint64_t pages[256];
    assert(starstruck_vrange_init(&a, BASE, 256U * PAGE));
    for (size_t i = 0U; i < 256U; ++i)
        assert(starstruck_vrange_alloc(&a, 1U, &pages[i]));
    for (size_t i = 1U; i < 256U; i += 2U)
        assert(starstruck_vrange_free(&a, pages[i], 1U));
    assert(a.free_range_count == STARSTRUCK_VRANGE_MAX_RANGES);
    assert(starstruck_vrange_free(&a, pages[0], 1U));
    assert(a.free_range_count == STARSTRUCK_VRANGE_MAX_RANGES);
    assert(starstruck_vrange_free(&a, pages[2], 1U));
    assert(a.free_range_count == STARSTRUCK_VRANGE_MAX_RANGES - 1U);
    assert(a.free_ranges[0].virtual_base == BASE);
    assert(a.free_ranges[0].page_count == 4U);
    assert(starstruck_vrange_validate(&a));
}

int main(void)
{
    test_split_exhaust_and_reuse();
    test_reject_invalid_and_double_free();
    test_fragmentation_and_coalescing();
    test_full_metadata_coalescing();
    return 0;
}
