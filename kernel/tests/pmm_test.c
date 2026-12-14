#include <assert.h>
#include <stdint.h>
#include <string.h>

#include "pmm.h"

static struct starstruck_pmm_frame_metadata test_metadata[8]
    __attribute__((aligned(4096)));

static void test_frame_metadata_lifetime(void)
{
    struct starstruck_memory_map_entry map[] = {
        {0x01000000ULL, 2U, STARSTRUCK_MEMORY_USABLE, 0U},
        {0x02000000ULL, 3U, STARSTRUCK_MEMORY_USABLE, 0U}
    };
    struct starstruck_pmm pmm;
    uint64_t page, index;
    uint32_t references, pins;

    memset(test_metadata, 0xA5, sizeof(test_metadata));
    assert(starstruck_pmm_init_with_metadata(&pmm, map, 2U, NULL, 0U,
        test_metadata, 8U));
    assert(starstruck_pmm_validate(&pmm));
    assert(pmm.managed_pages == 5U);
    assert(test_metadata[0].mapping_references == 0U);
    assert(test_metadata[4].transient_pins == 0U);

    assert(starstruck_pmm_frame_metadata_index(&pmm, 0x01000000ULL, &index) && index == 0U);
    assert(starstruck_pmm_frame_metadata_index(&pmm, 0x01001000ULL, &index) && index == 1U);
    assert(starstruck_pmm_frame_metadata_index(&pmm, 0x02000000ULL, &index) && index == 2U);
    assert(starstruck_pmm_frame_metadata_index(&pmm, 0x02002000ULL, &index) && index == 4U);
    assert(!starstruck_pmm_frame_metadata_index(&pmm, 0x02000001ULL, &index));
    assert(!starstruck_pmm_frame_metadata_index(&pmm, 0x03000000ULL, &index));

    assert(starstruck_pmm_alloc_page(&pmm, &page) && page == 0x01000000ULL);
    assert(starstruck_pmm_mapping_reference_acquire(&pmm, page));
    assert(starstruck_pmm_frame_metadata_get(&pmm, page, &references, &pins));
    assert(references == 1U && pins == 0U);
    assert(!starstruck_pmm_free_page(&pmm, page));
    assert(starstruck_pmm_mapping_reference_release(&pmm, page));
    assert(!starstruck_pmm_mapping_reference_release(&pmm, page));

    assert(starstruck_pmm_frame_pin(&pmm, page));
    assert(starstruck_pmm_frame_metadata_get(&pmm, page, &references, &pins));
    assert(references == 0U && pins == 1U);
    assert(!starstruck_pmm_free_page(&pmm, page));
    assert(starstruck_pmm_frame_unpin(&pmm, page));
    assert(!starstruck_pmm_frame_unpin(&pmm, page));
    assert(starstruck_pmm_free_page(&pmm, page));
    assert(starstruck_pmm_frame_metadata_get(&pmm, page, &references, &pins));
    assert(references == 0U && pins == 0U);

    assert(starstruck_pmm_alloc_page(&pmm, &page) && page == 0x01000000ULL);
    assert(starstruck_pmm_frame_metadata_index(&pmm, page, &index) && index == 0U);
    test_metadata[index].mapping_references = STARSTRUCK_PMM_FRAME_COUNTER_MAX;
    assert(!starstruck_pmm_mapping_reference_acquire(&pmm, page));
    assert(test_metadata[index].mapping_references == STARSTRUCK_PMM_FRAME_COUNTER_MAX);
    test_metadata[index].mapping_references = 0U;
    assert(!starstruck_pmm_mapping_reference_release(&pmm, page));
    test_metadata[index].transient_pins = STARSTRUCK_PMM_FRAME_COUNTER_MAX;
    assert(!starstruck_pmm_frame_pin(&pmm, page));
    assert(test_metadata[index].transient_pins == STARSTRUCK_PMM_FRAME_COUNTER_MAX);
    test_metadata[index].transient_pins = 0U;
    assert(!starstruck_pmm_frame_unpin(&pmm, page));
    assert(starstruck_pmm_free_page(&pmm, page));

    assert(starstruck_pmm_alloc_contiguous(&pmm, 2U, &page));
    assert(page == 0x01000000ULL);
    assert(starstruck_pmm_mapping_reference_acquire(&pmm, page));
    assert(!starstruck_pmm_free_contiguous(&pmm, page, 2U));
    assert(!starstruck_pmm_free_page(&pmm, page));
    assert(starstruck_pmm_mapping_reference_release(&pmm, page));
    assert(starstruck_pmm_free_contiguous(&pmm, page, 2U));

    assert(!starstruck_pmm_init_with_metadata(&pmm, map, 2U, NULL, 0U,
        test_metadata, 4U));
    assert(!starstruck_pmm_init_with_metadata(&pmm, map, 2U, NULL, 0U,
        NULL, 8U));
}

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


static void test_contiguous_allocation(void)
{
    struct starstruck_memory_map_entry map[] = {
        {0x00900000U, 8U, STARSTRUCK_MEMORY_USABLE, 0U}
    };
    struct starstruck_memory_map_entry fragmented[] = {
        {0x00A00000U, 2U, STARSTRUCK_MEMORY_USABLE, 0U},
        {0x00A03000U, 2U, STARSTRUCK_MEMORY_USABLE, 0U}
    };
    struct starstruck_pmm pmm;
    uint64_t first, run, rejected, unchanged_free;

    assert(starstruck_pmm_init(&pmm, map, 1U, NULL, 0U));
    assert(starstruck_pmm_alloc_page(&pmm, &first));
    assert(first == 0x00900000U);
    assert(starstruck_pmm_alloc_contiguous(&pmm, 3U, &run));
    assert(run == 0x00901000U);
    assert(pmm.allocated_pages == 4U && pmm.free_pages == 4U);
    assert(starstruck_pmm_validate(&pmm));

    assert(!starstruck_pmm_alloc_contiguous(&pmm, 5U, &rejected));
    assert(rejected == 0U && pmm.allocated_pages == 4U && pmm.free_pages == 4U);

    assert(starstruck_pmm_free_page(&pmm, first));
    assert(starstruck_pmm_free_page(&pmm, run));
    assert(starstruck_pmm_free_page(&pmm, run + STARSTRUCK_PMM_PAGE_SIZE));
    assert(starstruck_pmm_free_page(&pmm, run + 2U * STARSTRUCK_PMM_PAGE_SIZE));
    assert(pmm.allocated_pages == 0U && pmm.free_pages == 8U);
    assert(pmm.free_range_count == 1U);
    assert(pmm.free_ranges[0].physical_base == 0x00900000U);
    assert(pmm.free_ranges[0].page_count == 8U);
    assert(starstruck_pmm_validate(&pmm));

    assert(starstruck_pmm_init(&pmm, fragmented, 2U, NULL, 0U));
    unchanged_free = pmm.free_pages;
    run = UINT64_MAX;
    assert(!starstruck_pmm_alloc_contiguous(&pmm, 3U, &run));
    assert(run == 0U && pmm.free_pages == unchanged_free &&
        pmm.allocated_pages == 0U);
    assert(!starstruck_pmm_alloc_contiguous(&pmm, 0U, &run));
    assert(!starstruck_pmm_alloc_contiguous(&pmm, UINT64_MAX, &run));
    assert(starstruck_pmm_validate(&pmm));
}


static void test_contiguous_free_and_split(void)
{
    struct starstruck_memory_map_entry map[] = {
        {0x00B00000U, 12U, STARSTRUCK_MEMORY_USABLE, 0U}
    };
    struct starstruck_pmm pmm;
    uint64_t first, run, last;

    assert(starstruck_pmm_init(&pmm, map, 1U, NULL, 0U));
    assert(starstruck_pmm_alloc_page(&pmm, &first));
    assert(starstruck_pmm_alloc_contiguous(&pmm, 4U, &run));
    assert(starstruck_pmm_alloc_page(&pmm, &last));
    assert(first == 0x00B00000U);
    assert(run == 0x00B01000U);
    assert(last == 0x00B05000U);
    assert(pmm.allocated_pages == 6U);
    assert(!starstruck_pmm_free_contiguous(&pmm, run + 1U, 4U));
    assert(pmm.allocated_pages == 6U && pmm.free_pages == 6U);

    assert(starstruck_pmm_free_contiguous(&pmm, run, 4U));
    assert(pmm.allocated_pages == 2U && pmm.free_pages == 10U);
    assert(pmm.allocated_range_count == 2U);
    assert(starstruck_pmm_validate(&pmm));

    assert(!starstruck_pmm_free_contiguous(&pmm, run, 4U));
    assert(!starstruck_pmm_free_contiguous(&pmm, run, 0U));
    assert(starstruck_pmm_free_page(&pmm, first));
    assert(starstruck_pmm_free_page(&pmm, last));
    assert(pmm.allocated_pages == 0U && pmm.free_pages == 12U);
    assert(pmm.free_range_count == 1U);
    assert(pmm.free_ranges[0].physical_base == 0x00B00000U);
    assert(pmm.free_ranges[0].page_count == 12U);
    assert(starstruck_pmm_validate(&pmm));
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

static void test_allocatable_range(void)
{
    struct starstruck_memory_map_entry entry = {
        0x00200000U, 4U, STARSTRUCK_MEMORY_USABLE, 0U
    };
    uint64_t start = 0U, end = 0U;

    assert(starstruck_pmm_entry_allocatable_range(&entry, &start, &end));
    assert(start == 0x00200000U && end == 0x00204000U);

    entry.type = STARSTRUCK_MEMORY_BOOTLOADER_RECLAIMABLE;
    assert(starstruck_pmm_entry_allocatable_range(&entry, &start, &end));
    assert(start == 0x00200000U && end == 0x00204000U);

    /* Reclaimable memory is clamped to the 1 MiB floor... */
    entry.physical_base = 0x000FE000U;
    assert(starstruck_pmm_entry_allocatable_range(&entry, &start, &end));
    assert(start == STARSTRUCK_PMM_RECLAIM_FLOOR && end == 0x00102000U);

    /* ...and adds nothing when it lies wholly below it. */
    entry.physical_base = 0x00001000U;
    assert(!starstruck_pmm_entry_allocatable_range(&entry, &start, &end));
    entry.physical_base = 0x000FC000U;
    assert(!starstruck_pmm_entry_allocatable_range(&entry, &start, &end));

    /* USABLE memory is not clamped; other types add nothing. */
    entry.physical_base = 0x00001000U;
    entry.type = STARSTRUCK_MEMORY_USABLE;
    assert(starstruck_pmm_entry_allocatable_range(&entry, &start, &end));
    assert(start == 0x00001000U);
    entry.type = STARSTRUCK_MEMORY_RESERVED;
    assert(!starstruck_pmm_entry_allocatable_range(&entry, &start, &end));
    entry.type = STARSTRUCK_MEMORY_ACPI_NVS;
    assert(!starstruck_pmm_entry_allocatable_range(&entry, &start, &end));
    entry.type = STARSTRUCK_MEMORY_ACPI_RECLAIMABLE;
    assert(!starstruck_pmm_entry_allocatable_range(&entry, &start, &end));

    entry.type = STARSTRUCK_MEMORY_BOOTLOADER_RECLAIMABLE;
    entry.page_count = 0U;
    assert(!starstruck_pmm_entry_allocatable_range(&entry, &start, &end));
    entry.physical_base = UINT64_MAX - 0xFFFU;
    entry.page_count = 2U;
    assert(!starstruck_pmm_entry_allocatable_range(&entry, &start, &end));
    assert(!starstruck_pmm_entry_allocatable_range(NULL, &start, &end));
    assert(!starstruck_pmm_entry_allocatable_range(&entry, NULL, &end));
}

static void test_reclaimable_memory_is_managed(void)
{
    struct starstruck_memory_map_entry map[] = {
        {0x00001000U, 15U, STARSTRUCK_MEMORY_BOOTLOADER_RECLAIMABLE, 0U},
        {0x000FF000U, 3U, STARSTRUCK_MEMORY_BOOTLOADER_RECLAIMABLE, 0U},
        {0x00102000U, 2U, STARSTRUCK_MEMORY_USABLE, 0U},
        {0x00104000U, 1U, STARSTRUCK_MEMORY_RESERVED, 0U},
        {0x00105000U, 3U, STARSTRUCK_MEMORY_BOOTLOADER_RECLAIMABLE, 0U},
        {0x00108000U, 1U, STARSTRUCK_MEMORY_ACPI_NVS, 0U}
    };
    struct starstruck_pmm_reservation reservations[] = {
        {0x00106000U, 0x24U}
    };
    struct starstruck_pmm pmm;
    uint64_t page;

    memset(&pmm, 0xA5, sizeof(pmm));
    assert(starstruck_pmm_init(&pmm, map, 6U, reservations, 1U));
    assert(starstruck_pmm_validate(&pmm));
    /*
     * Managed: 0x100000-0x101fff (clamped reclaimable), 0x102000-0x103fff
     * (usable, merged with it), 0x105000 and 0x107000 (reclaimable minus the
     * reserved firmware-table page). Low memory and NVS stay out.
     */
    assert(pmm.managed_pages == 6U);
    assert(pmm.free_pages == 6U);
    assert(pmm.managed_range_count == 3U);
    assert(starstruck_pmm_alloc_page(&pmm, &page) && page == 0x00100000U);
    assert(starstruck_pmm_alloc_page(&pmm, &page) && page == 0x00101000U);
    assert(starstruck_pmm_alloc_page(&pmm, &page) && page == 0x00102000U);
    assert(starstruck_pmm_alloc_page(&pmm, &page) && page == 0x00103000U);
    assert(starstruck_pmm_alloc_page(&pmm, &page) && page == 0x00105000U);
    assert(starstruck_pmm_alloc_page(&pmm, &page) && page == 0x00107000U);
    assert(!starstruck_pmm_alloc_page(&pmm, &page));
    assert(starstruck_pmm_free_page(&pmm, 0x00105000U));
    assert(starstruck_pmm_validate(&pmm));
}

int main(void)
{
    test_allocatable_range();
    test_reclaimable_memory_is_managed();
    test_frame_metadata_lifetime();
    test_reservations_and_allocation();
    test_free_and_coalesce();
    test_contiguous_allocation();
    test_contiguous_free_and_split();
    test_reject_invalid_inputs();
    test_allocator_invariants();
    return 0;
}
