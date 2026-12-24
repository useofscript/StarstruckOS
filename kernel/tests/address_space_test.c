#include <assert.h>
#include <string.h>
#include <stdint.h>

#include "address_space.h"
#include "boot_page_tables.h"

#define TEST_PHYSICAL_PAGES 128U
#define TEST_PML4_USER_FIRST 224U
#define TEST_PML4_USER_END 256U
#define PTE_USER 0x004ULL

static uint8_t test_physical_memory[
    TEST_PHYSICAL_PAGES * STARSTRUCK_VMM_PAGE_SIZE]
    __attribute__((aligned(4096)));
static struct starstruck_pmm_frame_metadata test_metadata[
    TEST_PHYSICAL_PAGES] __attribute__((aligned(4096)));
static uint64_t kernel_root[512] __attribute__((aligned(4096)));
static uint8_t kernel_table_pool[
    STARSTRUCK_VMM_MAX_TABLE_PAGES * STARSTRUCK_VMM_PAGE_SIZE]
    __attribute__((aligned(4096)));

static struct starstruck_pmm pmm;
static struct starstruck_vmm kernel_vmm;

static void initialize_memory(void)
{
    struct starstruck_memory_map_entry map;

    map.physical_base = (uint64_t)(uintptr_t)test_physical_memory;
    map.page_count = TEST_PHYSICAL_PAGES;
    map.type = STARSTRUCK_MEMORY_USABLE;
    map.attributes = 0U;

    assert(map.physical_base < STARSTRUCK_ADDRESS_SPACE_USER_BASE);
    assert(starstruck_pmm_init_with_metadata(
        &pmm, &map, 1U, NULL, 0U,
        test_metadata, TEST_PHYSICAL_PAGES));
    assert(starstruck_vmm_init(
        &kernel_vmm,
        (uint64_t)(uintptr_t)kernel_root,
        kernel_root,
        (uint64_t)(uintptr_t)kernel_table_pool,
        kernel_table_pool,
        STARSTRUCK_VMM_MAX_TABLE_PAGES));
}

static void test_create_map_and_destroy(void)
{
    struct starstruck_address_space space = {0};
    uint64_t first_page, second_page, last_page, duplicate;
    uint32_t references, pins;
    uint8_t copied[8];
    const uint8_t replacement[8] = {9U, 10U, 11U, 12U, 13U, 14U, 15U, 16U};
    uint64_t original_free = pmm.free_pages;
    uint32_t i;

    assert(starstruck_address_space_create(&space, &kernel_vmm, &pmm, 16U));
    assert(starstruck_address_space_validate(&space));
    assert(space.reference_count == 1U);
    assert(space.vmm.root_physical_address == space.allocation_base);
    assert(space.vmm.table_pool_page_count == 16U);

    for (i = 0U; i < 512U; ++i) {
        if (i >= TEST_PML4_USER_FIRST && i < TEST_PML4_USER_END)
            assert(space.vmm.root_table[i] == 0U);
        else
            assert(space.vmm.root_table[i] == kernel_root[i]);
    }
    {
        uint64_t shared_index =
            ((uint64_t)(uintptr_t)test_physical_memory >> 39) & 0x1FFU;
        space.vmm.root_table[shared_index] |= 0x020U;
        assert(starstruck_address_space_validate(&space));
    }

    assert(!starstruck_vmm_user_range_accessible(
        &space.vmm, space.allocation_base, STARSTRUCK_VMM_PAGE_SIZE,
        STARSTRUCK_VMM_USER_ACCESS_READ));

    assert(starstruck_address_space_allocate_user_page(
        &space, STARSTRUCK_ADDRESS_SPACE_USER_BASE, &first_page));
    assert(first_page != 0U);
    assert(((volatile uint8_t *)(uintptr_t)first_page)[0] == 0U);
    ((volatile uint8_t *)(uintptr_t)first_page)[0] = 0xA5U;
    assert(((volatile uint8_t *)(uintptr_t)first_page)[0] == 0xA5U);
    assert(starstruck_pmm_frame_metadata_get(
        &pmm, first_page, &references, &pins));
    assert(references == 2U && pins == 0U);
    assert(!starstruck_vmm_user_range_accessible(
        &kernel_vmm, first_page, STARSTRUCK_VMM_PAGE_SIZE,
        STARSTRUCK_VMM_USER_ACCESS_READ));
    {
        uint64_t pinned_pages[1] = {0U};
        size_t pinned_count = 0U;
        assert(starstruck_vmm_pin_user_range(
            &space.vmm, &pmm, STARSTRUCK_ADDRESS_SPACE_USER_BASE,
            STARSTRUCK_VMM_PAGE_SIZE, STARSTRUCK_VMM_USER_ACCESS_READ,
            pinned_pages, 1U, &pinned_count));
        assert(pinned_count == 1U && pinned_pages[0] == first_page);
        assert(!starstruck_address_space_unmap_user_page(
            &space, STARSTRUCK_ADDRESS_SPACE_USER_BASE));
        assert(!starstruck_address_space_seal_user_page(
            &space, STARSTRUCK_ADDRESS_SPACE_USER_BASE,
            STARSTRUCK_VMM_USER_ACCESS_READ | STARSTRUCK_VMM_USER_ACCESS_EXECUTE));
        assert(starstruck_x64_identity_range_rw_nx(
            kernel_root, first_page, STARSTRUCK_VMM_PAGE_SIZE));
        assert(starstruck_address_space_user_range_accessible(
            &space, STARSTRUCK_ADDRESS_SPACE_USER_BASE, 1U,
            STARSTRUCK_VMM_USER_ACCESS_READ));
        assert(starstruck_vmm_unpin_user_range(
            &pmm, pinned_pages, pinned_count));
    }

    assert(!starstruck_address_space_allocate_user_page(
        &space, STARSTRUCK_ADDRESS_SPACE_USER_BASE, &duplicate));
    assert(duplicate == 0U);
    assert(!starstruck_address_space_allocate_user_page(
        &space, STARSTRUCK_ADDRESS_SPACE_USER_BASE - STARSTRUCK_VMM_PAGE_SIZE,
        &duplicate));
    assert(duplicate == 0U);

    assert(starstruck_address_space_user_range_accessible(
        &space, STARSTRUCK_ADDRESS_SPACE_USER_BASE, 1U,
        STARSTRUCK_VMM_USER_ACCESS_READ));
    assert(starstruck_address_space_user_range_accessible(
        &space, STARSTRUCK_ADDRESS_SPACE_USER_BASE, 1U,
        STARSTRUCK_VMM_USER_ACCESS_WRITE));
    assert(!starstruck_address_space_user_range_accessible(
        &space, STARSTRUCK_ADDRESS_SPACE_USER_BASE, 1U,
        STARSTRUCK_VMM_USER_ACCESS_EXECUTE));
    assert(!starstruck_address_space_user_range_accessible(
        &space, STARSTRUCK_ADDRESS_SPACE_USER_BASE - 1U, 1U,
        STARSTRUCK_VMM_USER_ACCESS_READ));
    assert((space.vmm.root_table[TEST_PML4_USER_FIRST] & PTE_USER) != 0U);
    assert(kernel_root[TEST_PML4_USER_FIRST] == 0U);

    assert(starstruck_address_space_allocate_user_page(
        &space, STARSTRUCK_ADDRESS_SPACE_USER_BASE + STARSTRUCK_VMM_PAGE_SIZE,
        &second_page));
    assert(starstruck_address_space_allocate_user_page(
        &space, STARSTRUCK_ADDRESS_SPACE_USER_LIMIT - STARSTRUCK_VMM_PAGE_SIZE,
        &last_page));
    assert(starstruck_address_space_user_range_accessible(
        &space,
        STARSTRUCK_ADDRESS_SPACE_USER_LIMIT - STARSTRUCK_VMM_PAGE_SIZE,
        STARSTRUCK_VMM_PAGE_SIZE,
        STARSTRUCK_VMM_USER_ACCESS_READ));
    assert(!starstruck_address_space_user_range_accessible(
        &space,
        STARSTRUCK_ADDRESS_SPACE_USER_LIMIT - STARSTRUCK_VMM_PAGE_SIZE,
        STARSTRUCK_VMM_PAGE_SIZE + 1U,
        STARSTRUCK_VMM_USER_ACCESS_READ));

    /* Compact 16-byte records: the first and last window pages round-trip. */
    assert(sizeof(space.mappings[0]) == 16U);
    assert(starstruck_address_space_user_page_index(
        STARSTRUCK_ADDRESS_SPACE_USER_BASE) == 0U);
    assert(starstruck_address_space_user_page_index(
        STARSTRUCK_ADDRESS_SPACE_USER_LIMIT - STARSTRUCK_VMM_PAGE_SIZE) ==
        UINT32_MAX);
    {
        size_t i;
        int saw_first = 0, saw_last = 0;
        for (i = 0U; i < space.mapping_count; ++i) {
            uint64_t va = starstruck_address_space_mapping_virtual_address(
                &space.mappings[i]);
            if (va == STARSTRUCK_ADDRESS_SPACE_USER_BASE) {
                assert(space.mappings[i].virtual_page == 0U);
                assert(space.mappings[i].physical_address == first_page);
                saw_first = 1;
            }
            if (va == STARSTRUCK_ADDRESS_SPACE_USER_LIMIT -
                    STARSTRUCK_VMM_PAGE_SIZE) {
                assert(space.mappings[i].virtual_page == UINT32_MAX);
                assert(space.mappings[i].physical_address == last_page);
                saw_last = 1;
            }
        }
        assert(saw_first && saw_last);
    }

    {
        volatile uint8_t *first_bytes = (volatile uint8_t *)(uintptr_t)first_page;
        volatile uint8_t *second_bytes = (volatile uint8_t *)(uintptr_t)second_page;
        size_t i;
        for (i = 0U; i < 4U; ++i) {
            first_bytes[STARSTRUCK_VMM_PAGE_SIZE - 4U + i] = (uint8_t)(i + 1U);
            second_bytes[i] = (uint8_t)(i + 5U);
        }
        assert(starstruck_address_space_copy_from_user(
            &space, copied,
            STARSTRUCK_ADDRESS_SPACE_USER_BASE + STARSTRUCK_VMM_PAGE_SIZE - 4U,
            sizeof(copied)));
        for (i = 0U; i < sizeof(copied); ++i)
            assert(copied[i] == (uint8_t)(i + 1U));
        assert(starstruck_address_space_copy_to_user(
            &space,
            STARSTRUCK_ADDRESS_SPACE_USER_BASE + STARSTRUCK_VMM_PAGE_SIZE - 4U,
            replacement, sizeof(replacement)));
        for (i = 0U; i < 4U; ++i) {
            assert(first_bytes[STARSTRUCK_VMM_PAGE_SIZE - 4U + i] ==
                replacement[i]);
            assert(second_bytes[i] == replacement[i + 4U]);
        }
    }
    assert(starstruck_pmm_frame_metadata_get(
        &pmm, first_page, &references, &pins));
    assert(pins == 0U);
    assert(starstruck_pmm_frame_metadata_get(
        &pmm, second_page, &references, &pins));
    assert(pins == 0U);
    assert(space.reference_count == 1U);
    assert(!starstruck_address_space_copy_from_user(
        &space, copied, STARSTRUCK_ADDRESS_SPACE_USER_BASE - 1U, 1U));
    assert(!starstruck_address_space_copy_to_user(
        &space, STARSTRUCK_ADDRESS_SPACE_USER_BASE +
            2U * STARSTRUCK_VMM_PAGE_SIZE - 4U,
        replacement, sizeof(replacement)));
    assert(starstruck_pmm_frame_metadata_get(
        &pmm, second_page, &references, &pins));
    assert(pins == 0U);
    assert(!starstruck_address_space_copy_from_user(
        &space, copied, STARSTRUCK_ADDRESS_SPACE_USER_BASE,
        STARSTRUCK_VMM_MAX_USER_COPY_BYTES + 1U));

    assert(starstruck_address_space_unmap_user_page(
        &space, STARSTRUCK_ADDRESS_SPACE_USER_BASE));
    assert(!starstruck_x64_identity_range_rw_nx(
        kernel_root, first_page, STARSTRUCK_VMM_PAGE_SIZE));
    assert(!starstruck_pmm_page_is_allocated(&pmm, first_page));
    assert(starstruck_address_space_validate(&space));
    assert(starstruck_address_space_retain(&space));
    assert(!starstruck_address_space_destroy(&space));
    assert(starstruck_address_space_release(&space));

    assert(starstruck_address_space_destroy(&space));
    assert(space.initialized == 0U);
    assert(pmm.allocated_pages == 0U);
    assert(pmm.free_pages == original_free);
    assert(starstruck_pmm_validate(&pmm));
    assert(kernel_root[TEST_PML4_USER_FIRST] == 0U);
}

static void test_reserved_user_window_and_pool_bounds(void)
{
    struct starstruck_address_space space = {0};
    uint64_t free_before = pmm.free_pages;

    kernel_root[TEST_PML4_USER_FIRST] = 0x1003U;
    assert(!starstruck_address_space_create(&space, &kernel_vmm, &pmm, 16U));
    assert(pmm.free_pages == free_before);
    kernel_root[TEST_PML4_USER_FIRST] = 0U;

    {
        uint64_t shared_index =
            ((uint64_t)(uintptr_t)test_physical_memory >> 39) & 0x1FFU;
        uint64_t saved_entry = kernel_root[shared_index];
        assert(shared_index < TEST_PML4_USER_FIRST);
        assert(saved_entry != 0U && (saved_entry & PTE_USER) == 0U);
        kernel_root[shared_index] = saved_entry | PTE_USER;
        assert(!starstruck_address_space_create(
            &space, &kernel_vmm, &pmm, 16U));
        kernel_root[shared_index] = saved_entry;
        assert(pmm.free_pages == free_before);
    }

    assert(!starstruck_address_space_create(
        &space, &kernel_vmm, &pmm, STARSTRUCK_VMM_MAX_TABLE_PAGES + 1U));
    assert(pmm.free_pages == free_before);
    assert(starstruck_pmm_validate(&pmm));
}

static void test_page_table_pool_exhaustion_rolls_back_user_frame(void)
{
    struct starstruck_address_space space = {0};
    uint64_t physical = 0U;
    uint64_t free_before = pmm.free_pages;

    assert(starstruck_address_space_create(&space, &kernel_vmm, &pmm, 1U));
    assert(!starstruck_address_space_allocate_user_page(
        &space, STARSTRUCK_ADDRESS_SPACE_USER_BASE, &physical));
    assert(physical == 0U);
    assert(space.mapping_count == 0U);
    assert(starstruck_address_space_validate(&space));
    assert(starstruck_address_space_destroy(&space));
    assert(pmm.free_pages == free_before);
    assert(pmm.allocated_pages == 0U);
    assert(starstruck_pmm_validate(&pmm));
}


static void test_wx_sealing_and_read_only_copy(void)
{
    struct starstruck_address_space space = {0};
    uint64_t executable_page, read_only_page;
    uint64_t free_before = pmm.free_pages;
    const uint8_t code[4] = {0x90U, 0x90U, 0x90U, 0xC3U};
    const uint8_t replacement[4] = {1U, 2U, 3U, 4U};
    uint8_t copied[4];
    volatile uint8_t *page_bytes;
    size_t i;

    assert(starstruck_address_space_create(&space, &kernel_vmm, &pmm, 16U));
    assert(starstruck_address_space_allocate_user_page(
        &space, STARSTRUCK_ADDRESS_SPACE_USER_BASE, &executable_page));
    assert(!starstruck_vmm_protect_user_page(
        &space.vmm, &pmm, executable_page,
        STARSTRUCK_ADDRESS_SPACE_USER_BASE,
        STARSTRUCK_VMM_USER_ACCESS_READ | STARSTRUCK_VMM_USER_ACCESS_WRITE |
            STARSTRUCK_VMM_USER_ACCESS_EXECUTE));
    page_bytes = (volatile uint8_t *)(uintptr_t)executable_page;
    for (i = 0U; i < sizeof(code); ++i)
        page_bytes[i] = code[i];

    assert(starstruck_address_space_seal_user_page(
        &space, STARSTRUCK_ADDRESS_SPACE_USER_BASE,
        STARSTRUCK_VMM_USER_ACCESS_READ | STARSTRUCK_VMM_USER_ACCESS_EXECUTE));
    assert(starstruck_address_space_user_range_accessible(
        &space, STARSTRUCK_ADDRESS_SPACE_USER_BASE, 1U,
        STARSTRUCK_VMM_USER_ACCESS_READ));
    assert(starstruck_address_space_user_range_accessible(
        &space, STARSTRUCK_ADDRESS_SPACE_USER_BASE, 1U,
        STARSTRUCK_VMM_USER_ACCESS_EXECUTE));
    assert(!starstruck_address_space_user_range_accessible(
        &space, STARSTRUCK_ADDRESS_SPACE_USER_BASE, 1U,
        STARSTRUCK_VMM_USER_ACCESS_WRITE));
    assert(starstruck_x64_identity_range_readable_nx(
        kernel_root, executable_page, STARSTRUCK_VMM_PAGE_SIZE));
    assert(!starstruck_x64_identity_range_rw_nx(
        kernel_root, executable_page, STARSTRUCK_VMM_PAGE_SIZE));
    assert(starstruck_address_space_copy_from_user(
        &space, copied, STARSTRUCK_ADDRESS_SPACE_USER_BASE, sizeof(copied)));
    for (i = 0U; i < sizeof(code); ++i)
        assert(copied[i] == code[i]);
    assert(!starstruck_address_space_copy_to_user(
        &space, STARSTRUCK_ADDRESS_SPACE_USER_BASE,
        replacement, sizeof(replacement)));
    assert(!starstruck_address_space_seal_user_page(
        &space, STARSTRUCK_ADDRESS_SPACE_USER_BASE,
        STARSTRUCK_VMM_USER_ACCESS_READ | STARSTRUCK_VMM_USER_ACCESS_WRITE));
    assert(!starstruck_address_space_seal_user_page(
        &space, STARSTRUCK_ADDRESS_SPACE_USER_BASE,
        STARSTRUCK_VMM_USER_ACCESS_READ | STARSTRUCK_VMM_USER_ACCESS_WRITE |
            STARSTRUCK_VMM_USER_ACCESS_EXECUTE));
    assert(starstruck_address_space_unmap_user_page(
        &space, STARSTRUCK_ADDRESS_SPACE_USER_BASE));

    assert(starstruck_address_space_allocate_user_page(
        &space, STARSTRUCK_ADDRESS_SPACE_USER_BASE + STARSTRUCK_VMM_PAGE_SIZE,
        &read_only_page));
    assert(starstruck_address_space_seal_user_page(
        &space, STARSTRUCK_ADDRESS_SPACE_USER_BASE + STARSTRUCK_VMM_PAGE_SIZE,
        STARSTRUCK_VMM_USER_ACCESS_READ));
    assert(starstruck_address_space_user_range_accessible(
        &space, STARSTRUCK_ADDRESS_SPACE_USER_BASE + STARSTRUCK_VMM_PAGE_SIZE,
        1U, STARSTRUCK_VMM_USER_ACCESS_READ));
    assert(!starstruck_address_space_user_range_accessible(
        &space, STARSTRUCK_ADDRESS_SPACE_USER_BASE + STARSTRUCK_VMM_PAGE_SIZE,
        1U, STARSTRUCK_VMM_USER_ACCESS_WRITE));
    assert(!starstruck_address_space_user_range_accessible(
        &space, STARSTRUCK_ADDRESS_SPACE_USER_BASE + STARSTRUCK_VMM_PAGE_SIZE,
        1U, STARSTRUCK_VMM_USER_ACCESS_EXECUTE));
    assert(starstruck_x64_identity_range_readable_nx(
        kernel_root, read_only_page, STARSTRUCK_VMM_PAGE_SIZE));
    assert(!starstruck_x64_identity_range_rw_nx(
        kernel_root, read_only_page, STARSTRUCK_VMM_PAGE_SIZE));
    assert(!starstruck_address_space_copy_to_user(
        &space,
        STARSTRUCK_ADDRESS_SPACE_USER_BASE + STARSTRUCK_VMM_PAGE_SIZE,
        replacement, sizeof(replacement)));
    assert(starstruck_address_space_unmap_user_page(
        &space, STARSTRUCK_ADDRESS_SPACE_USER_BASE + STARSTRUCK_VMM_PAGE_SIZE));

    assert(starstruck_address_space_destroy(&space));
    assert(pmm.free_pages == free_before);
    assert(pmm.allocated_pages == 0U);
    assert(starstruck_pmm_validate(&pmm));
}

static void test_pin_user_pages(void)
{
    struct starstruck_address_space space = {0};
    const uint64_t code_va = STARSTRUCK_ADDRESS_SPACE_USER_BASE;
    const uint64_t data_va = STARSTRUCK_ADDRESS_SPACE_USER_BASE +
        STARSTRUCK_VMM_PAGE_SIZE;
    const uint32_t rx = STARSTRUCK_VMM_USER_ACCESS_READ |
        STARSTRUCK_VMM_USER_ACCESS_EXECUTE;
    const uint32_t rw = STARSTRUCK_VMM_USER_ACCESS_READ |
        STARSTRUCK_VMM_USER_ACCESS_WRITE;
    uint64_t code_page, data_page;
    uint64_t free_before = pmm.free_pages;
    uint32_t references, pins;
    uint8_t byte = 0x5AU;

    assert(starstruck_address_space_create(&space, &kernel_vmm, &pmm, 16U));
    assert(starstruck_address_space_allocate_user_page(&space, code_va, &code_page));
    assert(starstruck_address_space_seal_user_page(&space, code_va, rx));
    assert(starstruck_address_space_allocate_user_page(&space, data_va, &data_page));

    /* Pins need a mapped page with the requested access. */
    assert(!starstruck_address_space_pin_user_page(&space, code_va, rw));
    assert(!starstruck_address_space_pin_user_page(&space, data_va, rx));
    assert(!starstruck_address_space_pin_user_page(&space, code_va + 1U, rx));
    assert(!starstruck_address_space_pin_user_page(
        &space, data_va + STARSTRUCK_VMM_PAGE_SIZE, rw));
    assert(!starstruck_address_space_pin_user_page(&space, code_va, 0U));
    assert(!starstruck_address_space_pin_user_page(
        &space, code_va, rx | STARSTRUCK_VMM_USER_ACCESS_WRITE));
    assert(!starstruck_address_space_pin_user_page(NULL, code_va, rx));
    assert(starstruck_address_space_user_page_pins(&space, code_va, &pins));
    assert(pins == 0U);

    /* Unpinning a page with no pin fails; nothing changes. */
    assert(!starstruck_address_space_unpin_user_page(&space, code_va));
    assert(!starstruck_address_space_unpin_user_page(
        &space, data_va + STARSTRUCK_VMM_PAGE_SIZE));

    assert(starstruck_address_space_pin_user_page(&space, code_va, rx));
    assert(starstruck_address_space_pin_user_page(&space, data_va, rw));
    assert(starstruck_address_space_pin_user_page(&space, data_va,
        STARSTRUCK_VMM_USER_ACCESS_READ));
    assert(starstruck_address_space_user_page_pins(&space, code_va, &pins));
    assert(pins == 1U);
    assert(starstruck_address_space_user_page_pins(&space, data_va, &pins));
    assert(pins == 2U);
    assert(starstruck_pmm_frame_metadata_get(&pmm, code_page, &references, &pins));
    assert(pins == 1U);

    /* Pinned pages cannot be unmapped, freed, or torn down. */
    assert(!starstruck_address_space_unmap_user_page(&space, code_va));
    assert(!starstruck_address_space_unmap_user_page(&space, data_va));
    assert(!starstruck_pmm_free_page(&pmm, code_page));
    assert(!starstruck_address_space_destroy(&space));
    assert(starstruck_address_space_validate(&space));

    /* Copies still work on pinned pages (their own pins stack on top). */
    assert(starstruck_address_space_copy_to_user(&space, data_va, &byte, 1U));
    assert(starstruck_address_space_user_page_pins(&space, data_va, &pins));
    assert(pins == 2U);

    assert(starstruck_address_space_unpin_user_page(&space, data_va));
    assert(!starstruck_address_space_unmap_user_page(&space, data_va));
    assert(starstruck_address_space_unpin_user_page(&space, data_va));
    assert(!starstruck_address_space_unpin_user_page(&space, data_va));
    assert(starstruck_address_space_unmap_user_page(&space, data_va));
    assert(!starstruck_address_space_unpin_user_page(&space, data_va));
    assert(!starstruck_address_space_user_page_pins(&space, data_va, &pins));
    assert(pins == 0U);

    assert(starstruck_address_space_unpin_user_page(&space, code_va));
    assert(starstruck_address_space_destroy(&space));
    assert(pmm.free_pages == free_before);
    assert(pmm.allocated_pages == 0U);
    assert(starstruck_pmm_validate(&pmm));
}

/* Extra memory for a running program: allowed while bound, all or nothing. */
static void test_grow_heap_while_bound(void)
{
    struct starstruck_address_space space = {0};
    const uint64_t code_va = STARSTRUCK_ADDRESS_SPACE_USER_BASE;
    const uint64_t heap = STARSTRUCK_ADDRESS_SPACE_HEAP_BASE;
    uint64_t code_page = 0U, other = 0U;
    uint64_t free_before = pmm.free_pages;
    uint8_t bytes[16], back[16];
    size_t i;

    assert(starstruck_address_space_create(&space, &kernel_vmm, &pmm, 16U));
    assert(starstruck_address_space_allocate_user_page(&space, code_va, &code_page));
    assert(starstruck_address_space_heap_pages(&space) == 0U);
    assert(starstruck_address_space_bind_execution(&space));
    /* Ordinary mapping changes stay frozen while bound... */
    assert(!starstruck_address_space_allocate_user_page(
        &space, code_va + STARSTRUCK_VMM_PAGE_SIZE, &other));
    /* ...but the heap can grow. */
    assert(starstruck_address_space_grow_heap(&space, 0U) == 0U);
    assert(starstruck_address_space_grow_heap(&space, 2U) == heap);
    assert(starstruck_address_space_heap_pages(&space) == 2U);
    assert(starstruck_address_space_grow_heap(&space, 1U) ==
        heap + 2U * STARSTRUCK_VMM_PAGE_SIZE);
    assert(starstruck_address_space_heap_pages(&space) == 3U);
    /* New pages are zeroed and writable. */
    assert(starstruck_address_space_copy_from_user(&space, back,
        heap + STARSTRUCK_VMM_PAGE_SIZE, sizeof(back)));
    for (i = 0U; i < sizeof(back); ++i) {
        assert(back[i] == 0U);
        bytes[i] = (uint8_t)(0xA0U + i);
    }
    assert(starstruck_address_space_copy_to_user(&space,
        heap + 2U * STARSTRUCK_VMM_PAGE_SIZE, bytes, sizeof(bytes)));
    assert(starstruck_address_space_copy_from_user(&space, back,
        heap + 2U * STARSTRUCK_VMM_PAGE_SIZE, sizeof(back)));
    assert(memcmp(bytes, back, sizeof(bytes)) == 0);
    /* Past the 256-page window: refused and nothing added. */
    {
        uint64_t free_now = pmm.free_pages;
        assert(starstruck_address_space_grow_heap(&space,
            STARSTRUCK_ADDRESS_SPACE_HEAP_WINDOW_PAGES - 2U) == 0U);
        assert(starstruck_address_space_heap_pages(&space) == 3U);
        assert(pmm.free_pages == free_now);
    }
    /*
     * Memory that runs out midway (this test has 128 physical pages): the
     * pages this call added go back, and the earlier ones stay.
     */
    {
        uint64_t free_now = pmm.free_pages;
        uint32_t mapped_now = (uint32_t)space.mapping_count;
        assert(free_now < 200U);
        assert(starstruck_address_space_grow_heap(&space, 200U) == 0U);
        assert(starstruck_address_space_heap_pages(&space) == 3U);
        assert(pmm.free_pages == free_now);
        assert(space.mapping_count == mapped_now);
        assert(starstruck_address_space_copy_from_user(&space, back,
            heap + 2U * STARSTRUCK_VMM_PAGE_SIZE, sizeof(back)));
        assert(memcmp(bytes, back, sizeof(bytes)) == 0);
    }
    assert(starstruck_address_space_unbind_execution(&space));
    assert(starstruck_address_space_destroy(&space));
    assert(pmm.free_pages == free_before);
    assert(starstruck_pmm_validate(&pmm));
}

int main(void)
{
    initialize_memory();
    test_create_map_and_destroy();
    test_reserved_user_window_and_pool_bounds();
    test_page_table_pool_exhaustion_rolls_back_user_frame();
    test_wx_sealing_and_read_only_copy();
    test_pin_user_pages();
    test_grow_heap_while_bound();
    return 0;
}
