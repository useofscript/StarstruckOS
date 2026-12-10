#include <assert.h>
#include <stdint.h>

#include "virtual_range.h"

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
