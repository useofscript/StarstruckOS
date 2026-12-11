#include <assert.h>
#include <stdint.h>
#include <string.h>

#include "pmm.h"

static void test_reservations_and_allocation(void)
{
    struct starstruck_memory_map_entry map[] = {
        {0x00100000U, 16U, STARSTRUCK_MEMORY_USABLE, 0U},
        {0x00200000U, 4U, STARSTRUCK_MEMORY_RESERVED, 0U},
        {0x00300000U, 1U, STARSTRUCK_MEMORY_USABLE, 0U}
    };
    struct starstruck_pmm_reservation reservations[] = {
        {0x00104100U, 0x100U},
        {0x00106000U, 0x1000U},
        {0x00105000U, 0x2000U}
    };
    struct starstruck_pmm pmm;
    uint64_t page;

    memset(&pmm, 0xA5, sizeof(pmm));
    assert(starstruck_pmm_init(&pmm, map, 3U, reservations, 3U));
    assert(pmm.managed_pages == 14U);
    assert(starstruck_pmm_validate(&pmm));
    assert(pmm.free_pages == 14U);
    assert(starstruck_pmm_alloc_page(&pmm, &page) && page == 0x00100000U);
    assert(starstruck_pmm_alloc_page(&pmm, &page) && page == 0x00101000U);
    assert(starstruck_pmm_alloc_page(&pmm, &page) && page == 0x00102000U);
    assert(starstruck_pmm_alloc_page(&pmm, &page) && page == 0x00103000U);
    assert(starstruck_pmm_alloc_page(&pmm, &page) && page == 0x00107000U);
    assert(starstruck_pmm_alloc_page(&pmm, &page) && page == 0x00108000U);
    assert(starstruck_pmm_alloc_page(&pmm, &page) && page == 0x00109000U);
    assert(starstruck_pmm_alloc_page(&pmm, &page) && page == 0x0010A000U);
    assert(starstruck_pmm_alloc_page(&pmm, &page) && page == 0x0010B000U);
    assert(starstruck_pmm_alloc_page(&pmm, &page) && page == 0x0010C000U);
    assert(starstruck_pmm_alloc_page(&pmm, &page) && page == 0x0010D000U);
    assert(starstruck_pmm_alloc_page(&pmm, &page) && page == 0x0010E000U);
    assert(starstruck_pmm_alloc_page(&pmm, &page) && page == 0x0010F000U);
    assert(starstruck_pmm_alloc_page(&pmm, &page) && page == 0x00300000U);
    assert(!starstruck_pmm_alloc_page(&pmm, &page));
    assert(pmm.free_pages == 0U);
}

static void test_free_and_coalesce(void)
{
    struct starstruck_memory_map_entry map[] = {
        {0x00400000U, 4U, STARSTRUCK_MEMORY_USABLE, 0U}
    };
    struct starstruck_pmm pmm;
    uint64_t a, b, c;

    assert(starstruck_pmm_init(&pmm, map, 1U, NULL, 0U));
    assert(starstruck_pmm_alloc_page(&pmm, &a) && a == 0x00400000U);
    assert(starstruck_pmm_alloc_page(&pmm, &b) && b == 0x00401000U);
    assert(starstruck_pmm_alloc_page(&pmm, &c) && c == 0x00402000U);
    assert(starstruck_pmm_free_page(&pmm, b));
    assert(starstruck_pmm_free_page(&pmm, a));
    assert(!starstruck_pmm_free_page(&pmm, a));
    assert(starstruck_pmm_free_page(&pmm, c));
    assert(pmm.free_pages == 4U);
    assert(starstruck_pmm_validate(&pmm));
    assert(pmm.free_range_count == 1U);
    assert(pmm.free_ranges[0].physical_base == 0x00400000U);
    assert(pmm.free_ranges[0].page_count == 4U);
}

static void test_allocator_invariants(void)
{
    struct starstruck_memory_map_entry map[] = {
        {0x00800000U, 4U, STARSTRUCK_MEMORY_USABLE, 0U}
    };
    struct starstruck_pmm pmm;
    uint64_t page;
    uint64_t saved_base;
    uint64_t saved_free;

    assert(starstruck_pmm_init(&pmm, map, 1U, NULL, 0U));
    assert(starstruck_pmm_validate(&pmm));
    assert(starstruck_pmm_alloc_page(&pmm, &page));
    assert(starstruck_pmm_validate(&pmm));

    saved_base = pmm.allocated_ranges[0].physical_base;
    pmm.allocated_ranges[0].physical_base += STARSTRUCK_PMM_PAGE_SIZE;
    assert(!starstruck_pmm_validate(&pmm));
    pmm.allocated_ranges[0].physical_base = saved_base;
    assert(starstruck_pmm_validate(&pmm));

    saved_free = pmm.free_pages;
    --pmm.free_pages;
    assert(!starstruck_pmm_validate(&pmm));
    pmm.free_pages = saved_free;
    assert(starstruck_pmm_validate(&pmm));

    assert(starstruck_pmm_free_page(&pmm, page));
    assert(starstruck_pmm_validate(&pmm));
}

static void test_reject_invalid_inputs(void)
{
    struct starstruck_memory_map_entry bad_alignment[] = {
        {0x00500001U, 2U, STARSTRUCK_MEMORY_USABLE, 0U}
    };
    struct starstruck_memory_map_entry overflow[] = {
        {0xFFFFFFFFFFFFF000ULL, 2U, STARSTRUCK_MEMORY_USABLE, 0U}
    };
    struct starstruck_memory_map_entry overlap[] = {
        {0x00600000U, 4U, STARSTRUCK_MEMORY_USABLE, 0U},
        {0x00602000U, 2U, STARSTRUCK_MEMORY_USABLE, 0U}
    };
    struct starstruck_memory_map_entry usable[] = {
        {0x00700000U, 2U, STARSTRUCK_MEMORY_USABLE, 0U}
    };
    struct starstruck_pmm_reservation bad_reservation[] = {
        {UINT64_MAX - 0x100U, 0x200U}
    };
    struct starstruck_pmm pmm;
    uint64_t page;

    assert(!starstruck_pmm_init(&pmm, bad_alignment, 1U, NULL, 0U));
    assert(!starstruck_pmm_init(&pmm, overflow, 1U, NULL, 0U));
    assert(!starstruck_pmm_init(&pmm, overlap, 2U, NULL, 0U));
    assert(!starstruck_pmm_init(&pmm, usable, 1U, bad_reservation, 1U));
    assert(starstruck_pmm_init(&pmm, usable, 1U, NULL, 0U));
    assert(!starstruck_pmm_free_page(&pmm, 0x00701000U));
    assert(!starstruck_pmm_free_page(&pmm, 0x00800000U));
    assert(!starstruck_pmm_free_page(&pmm, 0x00700001U));
    assert(starstruck_pmm_alloc_page(&pmm, &page));
    assert(!starstruck_pmm_free_page(&pmm, 0x00701000U));
}

int main(void)
{
    test_reservations_and_allocation();
    test_free_and_coalesce();
    test_reject_invalid_inputs();
    test_allocator_invariants();
    return 0;
}
