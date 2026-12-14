#include <assert.h>
#include <stdint.h>
#include <stdlib.h>

#include "pmm.h"
#include "vmm.h"

static uint64_t *leaf_for(uint64_t *root, uint64_t address)
{
    uint64_t *pdpt = (uint64_t *)(uintptr_t)
        (root[(address >> 39) & 0x1ffU] & 0x000ffffffffff000ULL);
    uint64_t *pd = (uint64_t *)(uintptr_t)
        (pdpt[(address >> 30) & 0x1ffU] & 0x000ffffffffff000ULL);
    uint64_t *pt = (uint64_t *)(uintptr_t)
        (pd[(address >> 21) & 0x1ffU] & 0x000ffffffffff000ULL);
    return &pt[(address >> 12) & 0x1ffU];
}

static void test_alloc_zero_unmap_and_free(void)
{
    uint8_t *physical = aligned_alloc(4096U, 8U * 4096U);
    uint64_t *root = aligned_alloc(4096U, 4096U);
    uint8_t *tables = aligned_alloc(4096U, STARSTRUCK_VMM_MAX_TABLE_PAGES * 4096U);
    struct starstruck_memory_map_entry map;
    struct starstruck_pmm pmm;
    struct starstruck_vmm vmm;
    uint64_t page;
    uint64_t initial_free;
    size_t i;

    assert(physical != NULL && root != NULL && tables != NULL);
    for (i = 0U; i < 8U * 4096U; ++i) physical[i] = 0xA5U;
    for (i = 0U; i < 4096U; ++i) ((uint8_t *)root)[i] = 0U;
    for (i = 0U; i < STARSTRUCK_VMM_MAX_TABLE_PAGES * 4096U; ++i)
        tables[i] = 0xCCU;

    map.physical_base = (uint64_t)(uintptr_t)physical;
    map.page_count = 8U;
    map.type = STARSTRUCK_MEMORY_USABLE;
    map.attributes = 0U;
    assert(starstruck_pmm_init(&pmm, &map, 1U, NULL, 0U));
    initial_free = pmm.free_pages;
    assert(starstruck_vmm_init(&vmm, (uint64_t)(uintptr_t)root, root,
        (uint64_t)(uintptr_t)tables, tables, STARSTRUCK_VMM_MAX_TABLE_PAGES));
    assert(starstruck_vmm_validate(&vmm));

    assert(starstruck_vmm_alloc_zeroed_page(&vmm, &pmm, &page));
    assert(page == (uint64_t)(uintptr_t)physical);
    assert(starstruck_pmm_page_is_allocated(&pmm, page));
    for (i = 0U; i < 4096U; ++i)
        assert(((volatile uint8_t *)(uintptr_t)page)[i] == 0U);
    assert(*leaf_for(root, page) ==
        (page | 0x001ULL | 0x002ULL | (1ULL << 63)));

    ((volatile uint8_t *)(uintptr_t)page)[17] = 0x5AU;
    /* Hardware may set accessed/dirty bits after the mapping is used. */
    *leaf_for(root, page) |= 0x020ULL | 0x040ULL;
    assert(starstruck_vmm_free_page(&vmm, &pmm, page));
    assert(*leaf_for(root, page) == 0U);
    assert(!starstruck_pmm_page_is_allocated(&pmm, page));
    assert(pmm.free_pages == initial_free);
    assert(starstruck_pmm_validate(&pmm));

    free(tables);
    free(root);
    free(physical);
}

static void test_reject_unowned_and_invalid_pages(void)
{
    uint8_t *physical = aligned_alloc(4096U, 2U * 4096U);
    uint64_t *root = aligned_alloc(4096U, 4096U);
    uint8_t *tables = aligned_alloc(4096U, 4U * 4096U);
    struct starstruck_memory_map_entry map;
    struct starstruck_pmm pmm;
    struct starstruck_vmm vmm;

    assert(physical != NULL && root != NULL && tables != NULL);
    for (size_t i = 0U; i < 4096U; ++i) ((uint8_t *)root)[i] = 0U;
    map.physical_base = (uint64_t)(uintptr_t)physical;
    map.page_count = 2U;
    map.type = STARSTRUCK_MEMORY_USABLE;
    map.attributes = 0U;
    assert(starstruck_pmm_init(&pmm, &map, 1U, NULL, 0U));
    assert(starstruck_vmm_init(&vmm, (uint64_t)(uintptr_t)root, root,
        (uint64_t)(uintptr_t)tables, tables, 4U));
    assert(!starstruck_vmm_map_allocated_page(&vmm, &pmm,
        (uint64_t)(uintptr_t)physical));
    {
        uint64_t page;
        struct starstruck_vmm uninitialized = {0};
        assert(starstruck_pmm_alloc_page(&pmm, &page));
        assert(!starstruck_vmm_map_allocated_page(&uninitialized, &pmm, page));
        assert(starstruck_pmm_free_page(&pmm, page));
    }
    assert(!starstruck_vmm_map_allocated_page(&vmm, &pmm, 0U));
    assert(!starstruck_vmm_init(&vmm, 0U, root,
        (uint64_t)(uintptr_t)tables, tables, 4U));
    free(tables);
    free(root);
    free(physical);
}

static void test_non_identity_mapping(void)
{
    uint8_t *physical = aligned_alloc(4096U, 4U * 4096U);
    uint64_t *root = aligned_alloc(4096U, 4096U);
    uint8_t *tables = aligned_alloc(4096U, 8U * 4096U);
    struct starstruck_memory_map_entry map;
    struct starstruck_pmm pmm;
    struct starstruck_vmm vmm;
    uint64_t page;
    uint64_t initial_free;
    const uint64_t virtual_address = 0x0000400000000000ULL;

    assert(physical != NULL && root != NULL && tables != NULL);
    for (size_t i = 0U; i < 4096U; ++i) ((uint8_t *)root)[i] = 0U;
    map.physical_base = (uint64_t)(uintptr_t)physical;
    map.page_count = 4U;
    map.type = STARSTRUCK_MEMORY_USABLE;
    map.attributes = 0U;
    assert(starstruck_pmm_init(&pmm, &map, 1U, NULL, 0U));
    initial_free = pmm.free_pages;
    assert(starstruck_vmm_init(&vmm, (uint64_t)(uintptr_t)root, root,
        (uint64_t)(uintptr_t)tables, tables, 8U));
    assert(starstruck_pmm_alloc_page(&pmm, &page));
    assert(starstruck_vmm_map_page(&vmm, &pmm, page, virtual_address));
    assert(*leaf_for(root, virtual_address) ==
        (page | 0x001ULL | 0x002ULL | (1ULL << 63)));
    *leaf_for(root, virtual_address) |= 0x020ULL | 0x040ULL;
    assert(starstruck_vmm_unmap_page(&vmm, &pmm, page, virtual_address));
    assert(*leaf_for(root, virtual_address) == 0U);
    assert(starstruck_pmm_free_page(&pmm, page));
    assert(pmm.free_pages == initial_free);
    assert(starstruck_pmm_validate(&pmm));

    free(tables);
    free(root);
    free(physical);
}

static void test_mmio_mapping(void)
{
    uint8_t *physical = aligned_alloc(4096U, 2U * 4096U);
    uint64_t *root = aligned_alloc(4096U, 4096U);
    uint8_t *tables = aligned_alloc(4096U, 8U * 4096U);
    struct starstruck_memory_map_entry map;
    struct starstruck_pmm pmm;
    struct starstruck_vmm vmm;
    const uint64_t window = STARSTRUCK_VMM_MMIO_WINDOW_BASE;
    /* A page-aligned address outside the PMM's managed RAM. */
    const uint64_t device = 0x0000000FEBD00000ULL;
    const uint64_t uncached_rw_nx =
        0x001ULL | 0x002ULL | 0x008ULL | 0x010ULL | (1ULL << 63);
    uint64_t page;

    assert(physical != NULL && root != NULL && tables != NULL);
    for (size_t i = 0U; i < 4096U; ++i) ((uint8_t *)root)[i] = 0U;
    map.physical_base = (uint64_t)(uintptr_t)physical;
    map.page_count = 2U;
    map.type = STARSTRUCK_MEMORY_USABLE;
    map.attributes = 0U;
    assert(starstruck_pmm_init(&pmm, &map, 1U, NULL, 0U));
    assert(starstruck_vmm_init(&vmm, (uint64_t)(uintptr_t)root, root,
        (uint64_t)(uintptr_t)tables, tables, 8U));

    /* Device pages map uncached, RW and NX. */
    assert(starstruck_vmm_map_mmio_page(&vmm, &pmm, device, window));
    assert(*leaf_for(root, window) == (device | uncached_rw_nx));
    /* A second mapping at the same address is refused. */
    assert(!starstruck_vmm_map_mmio_page(&vmm, &pmm, device, window));
    /* Unmap must name the same physical page. */
    assert(!starstruck_vmm_unmap_mmio_page(&vmm, device + 4096U, window));
    *leaf_for(root, window) |= 0x020ULL | 0x040ULL;
    assert(starstruck_vmm_unmap_mmio_page(&vmm, device, window));
    assert(*leaf_for(root, window) == 0U);

    /* RAM the PMM manages can never be mapped as MMIO, owned or free. */
    assert(!starstruck_vmm_map_mmio_page(&vmm, &pmm,
        (uint64_t)(uintptr_t)physical, window));
    assert(starstruck_pmm_alloc_page(&pmm, &page));
    assert(!starstruck_vmm_map_mmio_page(&vmm, &pmm, page, window));
    /* Ordinary RAM mappings cannot be removed through the MMIO call. */
    assert(starstruck_vmm_map_page(&vmm, &pmm, page, window));
    assert(!starstruck_vmm_unmap_mmio_page(&vmm, page, window));
    assert(starstruck_vmm_unmap_page(&vmm, &pmm, page, window));
    assert(starstruck_pmm_free_page(&pmm, page));

    /* Unaligned, null and non-canonical addresses are refused. */
    assert(!starstruck_vmm_map_mmio_page(&vmm, &pmm, device + 8U, window));
    assert(!starstruck_vmm_map_mmio_page(&vmm, &pmm, 0U, window));
    assert(!starstruck_vmm_map_mmio_page(&vmm, &pmm, device,
        STARSTRUCK_VMM_LOWER_CANONICAL_LIMIT));
    assert(!starstruck_vmm_map_mmio_page(&vmm, NULL, device, window));
    assert(starstruck_pmm_validate(&pmm));

    free(tables);
    free(root);
    free(physical);
}

static void test_user_mapping_permissions(void)
{
    uint8_t *physical = aligned_alloc(4096U, 4U * 4096U);
    uint64_t *root = aligned_alloc(4096U, 4096U);
    uint8_t *tables = aligned_alloc(4096U, 8U * 4096U);
    struct starstruck_memory_map_entry map;
    struct starstruck_pmm pmm;
    struct starstruck_vmm vmm;
    uint64_t user_page;
    uint64_t supervisor_page;
    const uint64_t user_address = 0x0000400000000000ULL;
    const uint64_t supervisor_address = user_address + 4096U;
    const uint64_t user_flag = 0x004ULL;

    assert(physical != NULL && root != NULL && tables != NULL);
    for (size_t i = 0U; i < 4096U; ++i) ((uint8_t *)root)[i] = 0U;
    map.physical_base = (uint64_t)(uintptr_t)physical;
    map.page_count = 4U;
    map.type = STARSTRUCK_MEMORY_USABLE;
    map.attributes = 0U;
    assert(starstruck_pmm_init(&pmm, &map, 1U, NULL, 0U));
    assert(starstruck_vmm_init(&vmm, (uint64_t)(uintptr_t)root, root,
        (uint64_t)(uintptr_t)tables, tables, 8U));
    assert(starstruck_pmm_alloc_page(&pmm, &user_page));
    assert(starstruck_pmm_alloc_page(&pmm, &supervisor_page));

    assert(starstruck_vmm_map_user_page(&vmm, &pmm, user_page, user_address));
    assert((*leaf_for(root, user_address) &
        ~(0x020ULL | 0x040ULL)) ==
        (user_page | 0x001ULL | 0x002ULL | user_flag | (1ULL << 63)));
    assert((root[(user_address >> 39) & 0x1ffU] & user_flag) != 0U);
    {
        uint64_t *pdpt = (uint64_t *)(uintptr_t)
            (root[(user_address >> 39) & 0x1ffU] & 0x000ffffffffff000ULL);
        uint64_t *pd = (uint64_t *)(uintptr_t)
            (pdpt[(user_address >> 30) & 0x1ffU] & 0x000ffffffffff000ULL);
        uint64_t *pt = (uint64_t *)(uintptr_t)
            (pd[(user_address >> 21) & 0x1ffU] & 0x000ffffffffff000ULL);
        assert((pdpt[(user_address >> 30) & 0x1ffU] & user_flag) != 0U);
        assert((pd[(user_address >> 21) & 0x1ffU] & user_flag) != 0U);
        assert((pt[(user_address >> 12) & 0x1ffU] & user_flag) != 0U);
    }

    /* A user mapping must not be removable through the supervisor-only API. */
    assert(!starstruck_vmm_unmap_page(&vmm, &pmm, user_page, user_address));
    assert(starstruck_vmm_map_page(&vmm, &pmm, supervisor_page,
        supervisor_address));
    assert((*leaf_for(root, supervisor_address) & user_flag) == 0U);
    assert((*leaf_for(root, user_address) & user_flag) != 0U);

    assert(!starstruck_vmm_map_user_page(&vmm, &pmm, supervisor_page,
        supervisor_address));
    assert(starstruck_vmm_unmap_user_page(&vmm, &pmm, user_page, user_address));
    assert(starstruck_vmm_unmap_page(&vmm, &pmm, supervisor_page,
        supervisor_address));

    /* A failed user-map collision must not upgrade a separate supervisor branch. */
    {
        const uint64_t isolated_address = 0x0000200000000000ULL;
        uint64_t *isolated_root_entry;
        assert(starstruck_vmm_map_page(&vmm, &pmm, supervisor_page,
            isolated_address));
        isolated_root_entry = &root[(isolated_address >> 39) & 0x1ffU];
        assert((*isolated_root_entry & user_flag) == 0U);
        assert(!starstruck_vmm_map_user_page(&vmm, &pmm, user_page,
            isolated_address));
        assert((*isolated_root_entry & user_flag) == 0U);
        assert(starstruck_vmm_unmap_page(&vmm, &pmm, supervisor_page,
            isolated_address));
    }
    assert(*leaf_for(root, user_address) == 0U);
    assert(*leaf_for(root, supervisor_address) == 0U);
    assert(starstruck_pmm_free_page(&pmm, user_page));
    assert(starstruck_pmm_free_page(&pmm, supervisor_page));
    assert(starstruck_pmm_validate(&pmm));

    free(tables);
    free(root);
    free(physical);
}


static void test_user_range_page_table_permissions(void)
{
    uint8_t *physical = aligned_alloc(4096U, 4U * 4096U);
    uint64_t *root = aligned_alloc(4096U, 4096U);
    uint8_t *tables = aligned_alloc(4096U, 8U * 4096U);
    struct starstruck_memory_map_entry map;
    struct starstruck_pmm pmm;
    struct starstruck_vmm vmm;
    uint64_t user_page_a;
    uint64_t user_page_b;
    uint64_t supervisor_page;
    const uint64_t user_address = 0x0000400000000000ULL;

    assert(physical != NULL && root != NULL && tables != NULL);
    for (size_t i = 0U; i < 4096U; ++i) ((uint8_t *)root)[i] = 0U;
    map.physical_base = (uint64_t)(uintptr_t)physical;
    map.page_count = 4U;
    map.type = STARSTRUCK_MEMORY_USABLE;
    map.attributes = 0U;
    assert(starstruck_pmm_init(&pmm, &map, 1U, NULL, 0U));
    assert(starstruck_vmm_init(&vmm, (uint64_t)(uintptr_t)root, root,
        (uint64_t)(uintptr_t)tables, tables, 8U));
    assert(starstruck_pmm_alloc_page(&pmm, &user_page_a));
    assert(starstruck_pmm_alloc_page(&pmm, &user_page_b));
    assert(starstruck_pmm_alloc_page(&pmm, &supervisor_page));

    assert(starstruck_vmm_map_user_page(&vmm, &pmm, user_page_a, user_address));
    assert(starstruck_vmm_map_page(&vmm, &pmm, supervisor_page,
        user_address + STARSTRUCK_VMM_PAGE_SIZE));

    assert(starstruck_vmm_user_range_accessible(&vmm, user_address, 1U,
        STARSTRUCK_VMM_USER_ACCESS_READ));
    assert(starstruck_vmm_user_range_accessible(&vmm, user_address + 17U, 64U,
        STARSTRUCK_VMM_USER_ACCESS_WRITE));
    assert(starstruck_vmm_user_range_accessible(&vmm, user_address,
        STARSTRUCK_VMM_PAGE_SIZE,
        STARSTRUCK_VMM_USER_ACCESS_READ | STARSTRUCK_VMM_USER_ACCESS_WRITE));
    assert(!starstruck_vmm_user_range_accessible(&vmm, user_address, 1U,
        STARSTRUCK_VMM_USER_ACCESS_EXECUTE));
    assert(!starstruck_vmm_user_range_accessible(&vmm, user_address +
        STARSTRUCK_VMM_PAGE_SIZE, 1U, STARSTRUCK_VMM_USER_ACCESS_READ));
    assert(!starstruck_vmm_user_range_accessible(&vmm, user_address +
        STARSTRUCK_VMM_PAGE_SIZE - 8U, 16U, STARSTRUCK_VMM_USER_ACCESS_READ));
    assert(starstruck_vmm_unmap_page(&vmm, &pmm, supervisor_page,
        user_address + STARSTRUCK_VMM_PAGE_SIZE));

    assert(starstruck_vmm_map_user_page(&vmm, &pmm, user_page_b,
        user_address + STARSTRUCK_VMM_PAGE_SIZE));
    assert(starstruck_vmm_user_range_accessible(&vmm, user_address +
        STARSTRUCK_VMM_PAGE_SIZE - 8U, 16U, STARSTRUCK_VMM_USER_ACCESS_READ));
    assert(!starstruck_vmm_user_range_accessible(&vmm, user_address,
        STARSTRUCK_VMM_PAGE_SIZE * 2U, STARSTRUCK_VMM_USER_ACCESS_EXECUTE));

    assert(!starstruck_vmm_user_range_accessible(&vmm, 0U, 1U,
        STARSTRUCK_VMM_USER_ACCESS_READ));
    assert(!starstruck_vmm_user_range_accessible(&vmm, user_address, 0U,
        STARSTRUCK_VMM_USER_ACCESS_READ));
    assert(!starstruck_vmm_user_range_accessible(&vmm, user_address, 1U, 0U));
    assert(!starstruck_vmm_user_range_accessible(&vmm, user_address, 1U, 8U));
    assert(!starstruck_vmm_user_range_accessible(&vmm,
        STARSTRUCK_VMM_LOWER_CANONICAL_LIMIT - 1U, 2U,
        STARSTRUCK_VMM_USER_ACCESS_READ));

    assert(starstruck_vmm_unmap_user_page(&vmm, &pmm, user_page_a, user_address));
    assert(starstruck_vmm_unmap_user_page(&vmm, &pmm, user_page_b,
        user_address + STARSTRUCK_VMM_PAGE_SIZE));
    assert(starstruck_pmm_free_page(&pmm, user_page_a));
    assert(starstruck_pmm_free_page(&pmm, user_page_b));
    assert(starstruck_pmm_free_page(&pmm, supervisor_page));
    assert(starstruck_pmm_validate(&pmm));

    free(tables);
    free(root);
    free(physical);
}

static void test_vmm_mapping_reference_lifecycle(void)
{
    uint8_t *physical = aligned_alloc(4096U, 4U * 4096U);
    uint64_t *root = aligned_alloc(4096U, 4096U);
    uint8_t *tables = aligned_alloc(4096U, 8U * 4096U);
    struct starstruck_pmm_frame_metadata metadata[4]
        __attribute__((aligned(4096)));
    struct starstruck_memory_map_entry map;
    struct starstruck_pmm pmm;
    struct starstruck_vmm vmm;
    uint64_t page, index;
    uint32_t references, pins;
    const uint64_t first_virtual = 0x0000400000000000ULL;
    const uint64_t second_virtual = first_virtual + STARSTRUCK_VMM_PAGE_SIZE;

    assert(physical != NULL && root != NULL && tables != NULL);
    for (size_t i = 0U; i < 4096U; ++i) ((uint8_t *)root)[i] = 0U;
    map.physical_base = (uint64_t)(uintptr_t)physical;
    map.page_count = 4U;
    map.type = STARSTRUCK_MEMORY_USABLE;
    map.attributes = 0U;
    assert(starstruck_pmm_init_with_metadata(&pmm, &map, 1U, NULL, 0U,
        metadata, 4U));
    assert(starstruck_vmm_init(&vmm, (uint64_t)(uintptr_t)root, root,
        (uint64_t)(uintptr_t)tables, tables, 8U));

    assert(starstruck_pmm_alloc_page(&pmm, &page));
    assert(starstruck_pmm_frame_metadata_index(&pmm, page, &index));
    assert(starstruck_vmm_map_page(&vmm, &pmm, page, first_virtual));
    assert(starstruck_pmm_frame_metadata_get(&pmm, page, &references, &pins));
    assert(references == 1U && pins == 0U);
    assert(!starstruck_pmm_free_page(&pmm, page));

    assert(starstruck_vmm_map_user_page(&vmm, &pmm, page, second_virtual));
    assert(starstruck_pmm_frame_metadata_get(&pmm, page, &references, &pins));
    assert(references == 2U && pins == 0U);
    assert(starstruck_vmm_unmap_page(&vmm, &pmm, page, first_virtual));
    assert(starstruck_pmm_frame_metadata_get(&pmm, page, &references, &pins));
    assert(references == 1U && pins == 0U);
    assert(!starstruck_pmm_free_page(&pmm, page));
    assert(starstruck_vmm_unmap_user_page(&vmm, &pmm, page, second_virtual));
    assert(starstruck_pmm_frame_metadata_get(&pmm, page, &references, &pins));
    assert(references == 0U && pins == 0U);

    assert(starstruck_pmm_frame_pin(&pmm, page));
    assert(!starstruck_pmm_free_page(&pmm, page));
    assert(starstruck_pmm_frame_unpin(&pmm, page));
    assert(starstruck_pmm_free_page(&pmm, page));

    assert(starstruck_pmm_alloc_page(&pmm, &page));
    assert(starstruck_pmm_frame_metadata_index(&pmm, page, &index));
    metadata[index].mapping_references = STARSTRUCK_PMM_FRAME_COUNTER_MAX;
    assert(!starstruck_vmm_map_page(&vmm, &pmm, page, first_virtual));
    assert(vmm.mapping_lock == 0U);
    assert(*leaf_for(root, first_virtual) == 0U);
    {
        const uint64_t isolated_user_address = 0x0000200000000000ULL;
        const uint64_t root_index = (isolated_user_address >> 39) & 0x1FFU;
        assert(root[root_index] == 0U);
        assert(!starstruck_vmm_map_user_page(
            &vmm, &pmm, page, isolated_user_address));
        assert(root[root_index] == 0U);
    }
    metadata[index].mapping_references = 0U;
    assert(starstruck_pmm_free_page(&pmm, page));

    assert(starstruck_pmm_validate(&pmm));
    assert(vmm.mapping_lock == 0U);
    free(tables);
    free(root);
    free(physical);
}

static struct starstruck_pmm_frame_metadata user_copy_metadata[2]
    __attribute__((aligned(4096)));

static void test_user_buffer_pin_and_copy(void)
{
    uint8_t *physical = aligned_alloc(4096U, 2U * 4096U);
    uint64_t *root = aligned_alloc(4096U, 4096U);
    uint8_t *tables = aligned_alloc(4096U, 8U * 4096U);
    struct starstruck_memory_map_entry map;
    struct starstruck_pmm pmm;
    struct starstruck_vmm vmm;
    uint64_t first_page, second_page;
    uint64_t pinned_pages[2];
    uint64_t first_index, second_index;
    size_t pinned_count = 0U;
    uint32_t references, pins;
    uint8_t copied[20], replacement[20];
    size_t i;

    assert(physical != NULL && root != NULL && tables != NULL);
    for (i = 0U; i < 4096U; ++i) ((uint8_t *)root)[i] = 0U;
    map.physical_base = (uint64_t)(uintptr_t)physical;
    map.page_count = 2U;
    map.type = STARSTRUCK_MEMORY_USABLE;
    map.attributes = 0U;
    assert(starstruck_pmm_init_with_metadata(&pmm, &map, 1U, NULL, 0U,
        user_copy_metadata, 2U));
    assert(starstruck_vmm_init(&vmm, (uint64_t)(uintptr_t)root, root,
        (uint64_t)(uintptr_t)tables, tables, 8U));
    assert(starstruck_pmm_alloc_page(&pmm, &first_page));
    assert(starstruck_pmm_alloc_page(&pmm, &second_page));
    assert(first_page == (uint64_t)(uintptr_t)physical);
    assert(second_page == first_page + STARSTRUCK_VMM_PAGE_SIZE);
    assert(starstruck_vmm_map_user_page(&vmm, &pmm, first_page, first_page));
    assert(starstruck_vmm_map_user_page(&vmm, &pmm, second_page, second_page));
    assert(starstruck_pmm_frame_metadata_index(&pmm, first_page, &first_index));
    assert(starstruck_pmm_frame_metadata_index(&pmm, second_page, &second_index));

    for (i = 0U; i < sizeof(copied); ++i)
        physical[4090U + i] = (uint8_t)(i + 1U);

    assert(starstruck_vmm_pin_user_range(&vmm, &pmm, first_page + 4090U,
        sizeof(copied), STARSTRUCK_VMM_USER_ACCESS_READ,
        pinned_pages, 2U, &pinned_count));
    assert(pinned_count == 2U);
    assert(pinned_pages[0] == first_page && pinned_pages[1] == second_page);
    assert(starstruck_pmm_frame_metadata_get(
        &pmm, first_page, &references, &pins));
    assert(references == 1U && pins == 1U);
    assert(starstruck_pmm_frame_metadata_get(
        &pmm, second_page, &references, &pins));
    assert(references == 1U && pins == 1U);

    /* A pin still protects the frame after its user mapping is removed. */
    assert(starstruck_vmm_unmap_user_page(&vmm, &pmm, first_page, first_page));
    assert(starstruck_vmm_unmap_user_page(&vmm, &pmm, second_page, second_page));
    assert(!starstruck_pmm_free_page(&pmm, first_page));
    assert(!starstruck_pmm_free_page(&pmm, second_page));
    assert(starstruck_vmm_unpin_user_range(&pmm, pinned_pages, pinned_count));
    assert(starstruck_pmm_frame_metadata_get(
        &pmm, first_page, &references, &pins));
    assert(references == 0U && pins == 0U);
    assert(starstruck_pmm_frame_metadata_get(
        &pmm, second_page, &references, &pins));
    assert(references == 0U && pins == 0U);

    assert(starstruck_vmm_map_user_page(&vmm, &pmm, first_page, first_page));
    assert(starstruck_vmm_map_user_page(&vmm, &pmm, second_page, second_page));
    assert(!starstruck_vmm_pin_user_range(&vmm, &pmm, first_page + 4090U,
        sizeof(copied), STARSTRUCK_VMM_USER_ACCESS_READ,
        pinned_pages, 1U, &pinned_count));
    assert(pinned_count == 0U);

    /* Failure on the second frame must roll back the first pin. */
    user_copy_metadata[second_index].transient_pins = STARSTRUCK_PMM_FRAME_COUNTER_MAX;
    assert(!starstruck_vmm_pin_user_range(&vmm, &pmm, first_page + 4090U,
        sizeof(copied), STARSTRUCK_VMM_USER_ACCESS_READ,
        pinned_pages, 2U, &pinned_count));
    assert(pinned_count == 0U);
    assert(user_copy_metadata[first_index].transient_pins == 0U);
    assert(user_copy_metadata[second_index].transient_pins == STARSTRUCK_PMM_FRAME_COUNTER_MAX);
    user_copy_metadata[second_index].transient_pins = 0U;

    assert(starstruck_vmm_copy_from_user(&vmm, &pmm, copied,
        first_page + 4090U, sizeof(copied), pinned_pages, 2U));
    for (i = 0U; i < sizeof(copied); ++i)
        assert(copied[i] == (uint8_t)(i + 1U));

    for (i = 0U; i < sizeof(replacement); ++i)
        replacement[i] = (uint8_t)(0xE0U + i);
    assert(starstruck_vmm_copy_to_user(&vmm, &pmm, first_page + 4090U,
        replacement, sizeof(replacement), pinned_pages, 2U));
    for (i = 0U; i < sizeof(replacement); ++i)
        assert(physical[4090U + i] == replacement[i]);
    assert(vmm.mapping_lock == 0U);

    assert(!starstruck_vmm_copy_from_user(&vmm, &pmm, NULL,
        first_page, 1U, pinned_pages, 2U));
    assert(!starstruck_vmm_copy_to_user(&vmm, &pmm, first_page,
        NULL, 1U, pinned_pages, 2U));
    assert(starstruck_vmm_copy_from_user(&vmm, &pmm, NULL,
        0U, 0U, NULL, 0U));
    assert(starstruck_vmm_pin_user_range(&vmm, &pmm, 0U, 0U,
        STARSTRUCK_VMM_USER_ACCESS_READ, NULL, 0U, &pinned_count));
    assert(pinned_count == 0U);

    assert(starstruck_vmm_unmap_user_page(&vmm, &pmm, first_page, first_page));
    assert(starstruck_vmm_unmap_user_page(&vmm, &pmm, second_page, second_page));
    assert(starstruck_pmm_free_page(&pmm, second_page));
    assert(starstruck_pmm_free_page(&pmm, first_page));
    assert(starstruck_pmm_validate(&pmm));

    free(tables);
    free(root);
    free(physical);
}

int main(void)
{
    test_alloc_zero_unmap_and_free();
    test_reject_unowned_and_invalid_pages();
    test_non_identity_mapping();
    test_mmio_mapping();
    test_user_mapping_permissions();
    test_user_range_page_table_permissions();
    test_vmm_mapping_reference_lifecycle();
    test_user_buffer_pin_and_copy();
    return 0;
}
