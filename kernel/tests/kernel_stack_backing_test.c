#include <assert.h>
#include <stdint.h>
#include <stdlib.h>

#include "kernel_stack_backing.h"
#include "task_context.h"

/* This test exercises stack backing only. Stub unrelated task-context symbols
 * referenced by the monolithic host Rust archive. */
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
    struct starstruck_x64_task_context *context,
    uint64_t stack_base,
    uint64_t stack_size,
    starstruck_x64_task_entry entry,
    void *argument,
    starstruck_x64_task_exit on_exit)
{
    (void)context;
    (void)stack_base;
    (void)stack_size;
    (void)entry;
    (void)argument;
    (void)on_exit;
    return 1;
}

int starstruck_x64_task_context_valid(
    const struct starstruck_x64_task_context *context)
{
    (void)context;
    return 1;
}

#define TEST_PAGE_SIZE 4096U
#define TEST_ARENA_PAGES 8U

static uint64_t *leaf_for(uint64_t *root, uint64_t address)
{
    uint64_t entry = root[(address >> 39) & 0x1ffU];
    uint64_t *table;
    if ((entry & 1U) == 0U) return 0;
    table = (uint64_t *)(uintptr_t)(entry & 0x000ffffffffff000ULL);
    entry = table[(address >> 30) & 0x1ffU];
    if ((entry & 1U) == 0U) return 0;
    table = (uint64_t *)(uintptr_t)(entry & 0x000ffffffffff000ULL);
    entry = table[(address >> 21) & 0x1ffU];
    if ((entry & 1U) == 0U) return 0;
    table = (uint64_t *)(uintptr_t)(entry & 0x000ffffffffff000ULL);
    return &table[(address >> 12) & 0x1ffU];
}

static void initialize_memory(
    uint8_t *physical,
    uint64_t *root,
    uint8_t *tables,
    struct starstruck_memory_map_entry *map,
    struct starstruck_pmm_reservation *reservation,
    uint64_t table_pages)
{
    map->physical_base = (uint64_t)(uintptr_t)physical;
    map->page_count = TEST_ARENA_PAGES;
    map->type = STARSTRUCK_MEMORY_USABLE;
    map->attributes = 0U;

    reservation->physical_base = map->physical_base;
    reservation->byte_size = TEST_PAGE_SIZE;

    for (size_t i = 0U; i < TEST_ARENA_PAGES * TEST_PAGE_SIZE; ++i)
        physical[i] = 0xA5U;
    for (size_t i = 0U; i < TEST_PAGE_SIZE; ++i)
        ((uint8_t *)root)[i] = 0U;
    for (size_t i = 0U; i < table_pages * TEST_PAGE_SIZE; ++i)
        tables[i] = 0xCCU;
}

static void test_backed_stack_mapping_and_release(void)
{
    uint8_t *physical = aligned_alloc(TEST_PAGE_SIZE, TEST_ARENA_PAGES * TEST_PAGE_SIZE);
    uint64_t *root = aligned_alloc(TEST_PAGE_SIZE, TEST_PAGE_SIZE);
    uint8_t *tables = aligned_alloc(TEST_PAGE_SIZE,
        STARSTRUCK_VMM_MAX_TABLE_PAGES * TEST_PAGE_SIZE);
    struct starstruck_pmm_frame_metadata metadata[TEST_ARENA_PAGES]
        __attribute__((aligned(TEST_PAGE_SIZE)));
    struct starstruck_memory_map_entry map;
    struct starstruck_pmm_reservation reservation;
    struct starstruck_pmm pmm;
    struct starstruck_vmm vmm;
    struct starstruck_vrange_allocator ranges;
    struct starstruck_kernel_stack_backing backing;
    uint64_t initial_free;
    uint64_t lower_guard;
    uint64_t upper_guard;

    assert(physical != 0 && root != 0 && tables != 0);
    starstruck_kernel_stack_backing_init(&backing);
    initialize_memory(physical, root, tables, &map, &reservation,
        STARSTRUCK_VMM_MAX_TABLE_PAGES);
    assert(starstruck_pmm_init_with_metadata(&pmm, &map, 1U,
        &reservation, 1U, metadata, TEST_ARENA_PAGES));
    initial_free = pmm.free_pages;
    assert(initial_free == TEST_ARENA_PAGES - 1U);
    assert(starstruck_vmm_init(&vmm, (uint64_t)(uintptr_t)root, root,
        (uint64_t)(uintptr_t)tables, tables, STARSTRUCK_VMM_MAX_TABLE_PAGES));
    assert(starstruck_vrange_init(&ranges, map.physical_base,
        TEST_ARENA_PAGES * TEST_PAGE_SIZE));

    assert(starstruck_kernel_stack_backing_reserve(
        &backing, &ranges, &pmm, &vmm, 4U));
    assert(starstruck_kernel_stack_backing_validate(&backing, &ranges));
    assert(backing.page_count == 4U);
    assert(backing.stack.stack_base == map.physical_base + TEST_PAGE_SIZE);
    assert(pmm.free_pages == initial_free - 4U);
    lower_guard = backing.stack.reservation_base;
    upper_guard = backing.stack.stack_base + backing.stack.stack_size;
    assert(leaf_for(root, lower_guard) == 0 ||
        (*leaf_for(root, lower_guard) & 1U) == 0U);
    assert(leaf_for(root, upper_guard) == 0 ||
        (*leaf_for(root, upper_guard) & 1U) == 0U);

    for (uint64_t i = 0U; i < backing.page_count; ++i) {
        uint64_t address = backing.stack.stack_base + i * TEST_PAGE_SIZE;
        uint64_t *leaf = leaf_for(root, address);
        assert(leaf != 0);
        assert((*leaf & ~(0x020ULL | 0x040ULL)) ==
            (backing.physical_pages[i] | 0x001ULL | 0x002ULL | (1ULL << 63)));
        for (size_t byte = 0U; byte < TEST_PAGE_SIZE; ++byte)
            assert(((volatile uint8_t *)(uintptr_t)address)[byte] == 0U);
    }

    assert(starstruck_kernel_stack_backing_release(&backing, &ranges, &pmm, &vmm));
    assert(starstruck_kernel_stack_backing_validate(&backing, &ranges));
    assert(pmm.free_pages == initial_free);
    assert(ranges.allocated_pages == 0U);
    assert(backing.reservation_active == 0U);
    for (uint64_t i = 0U; i < 4U; ++i) {
        uint64_t address = map.physical_base + TEST_PAGE_SIZE +
            i * TEST_PAGE_SIZE;
        uint64_t *leaf = leaf_for(root, address);
        assert(leaf == 0 || (*leaf & 1U) == 0U);
    }

    free(tables);
    free(root);
    free(physical);
}

static void test_mapping_failure_rolls_back_frames_and_reservation(void)
{
    uint8_t *physical = aligned_alloc(TEST_PAGE_SIZE, TEST_ARENA_PAGES * TEST_PAGE_SIZE);
    uint64_t *root = aligned_alloc(TEST_PAGE_SIZE, TEST_PAGE_SIZE);
    uint8_t *tables = aligned_alloc(TEST_PAGE_SIZE, 2U * TEST_PAGE_SIZE);
    struct starstruck_pmm_frame_metadata metadata[TEST_ARENA_PAGES]
        __attribute__((aligned(TEST_PAGE_SIZE)));
    struct starstruck_memory_map_entry map;
    struct starstruck_pmm_reservation reservation;
    struct starstruck_pmm pmm;
    struct starstruck_vmm vmm;
    struct starstruck_vrange_allocator ranges;
    struct starstruck_kernel_stack_backing backing;
    uint64_t initial_free;

    assert(physical != 0 && root != 0 && tables != 0);
    starstruck_kernel_stack_backing_init(&backing);
    initialize_memory(physical, root, tables, &map, &reservation, 2U);
    assert(starstruck_pmm_init_with_metadata(&pmm, &map, 1U,
        &reservation, 1U, metadata, TEST_ARENA_PAGES));
    initial_free = pmm.free_pages;
    assert(starstruck_vmm_init(&vmm, (uint64_t)(uintptr_t)root, root,
        (uint64_t)(uintptr_t)tables, tables, 2U));
    assert(starstruck_vrange_init(&ranges, map.physical_base,
        TEST_ARENA_PAGES * TEST_PAGE_SIZE));

    assert(!starstruck_kernel_stack_backing_reserve(
        &backing, &ranges, &pmm, &vmm, 4U));
    assert(starstruck_kernel_stack_backing_validate(&backing, &ranges));
    assert(backing.reservation_active == 0U);
    assert(pmm.free_pages == initial_free);
    assert(pmm.allocated_pages == 0U);
    assert(ranges.allocated_pages == 0U);
    assert(starstruck_pmm_validate(&pmm));

    free(tables);
    free(root);
    free(physical);
}

int main(void)
{
    test_backed_stack_mapping_and_release();
    test_mapping_failure_rolls_back_frames_and_reservation();
    return 0;
}
