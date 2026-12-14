#include "task_runtime.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

_Static_assert(sizeof(struct starstruck_kernel_stack_backing) == 624U,
               "kernel stack backing ABI size changed");
_Static_assert(offsetof(struct starstruck_task_runtime_slot, context) == 640U,
               "task runtime context offset changed");
_Static_assert(offsetof(struct starstruck_task_runtime_slot, execution_active) == 4864U,
               "task runtime execution flag offset changed");
_Static_assert(offsetof(struct starstruck_task_runtime, slots) == 576U,
               "task runtime slots offset changed");
_Static_assert(sizeof(struct starstruck_task_runtime) == 158336U,
               "task runtime ABI size changed");

#define TEST_PAGE_SIZE 4096U
#define TEST_ARENA_PAGES 32U

static uint64_t task_entry(void *argument)
{
    return (uint64_t)(uintptr_t)argument;
}

static void task_exit(uint64_t result)
{
    (void)result;
    for (;;) { }
}

static void initialize_memory(
    uint8_t *physical,
    uint64_t *root,
    uint8_t *tables,
    struct starstruck_memory_map_entry *map,
    struct starstruck_pmm_reservation *reservation)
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
    for (size_t i = 0U; i < STARSTRUCK_VMM_MAX_TABLE_PAGES * TEST_PAGE_SIZE; ++i)
        tables[i] = 0xCCU;
}

static void test_task_stack_ownership_and_reaping(void)
{
    uint8_t *physical = aligned_alloc(TEST_PAGE_SIZE,
        TEST_ARENA_PAGES * TEST_PAGE_SIZE);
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
    struct starstruck_task_runtime runtime;
    uint64_t first = 0U, second = 0U, selected = 0U;
    uint64_t initial_free;

    assert(physical != NULL && root != NULL && tables != NULL);
    initialize_memory(physical, root, tables, &map, &reservation);
    assert(starstruck_pmm_init_with_metadata(&pmm, &map, 1U,
        &reservation, 1U, metadata, TEST_ARENA_PAGES));
    assert(starstruck_vmm_init(&vmm, (uint64_t)(uintptr_t)root, root,
        (uint64_t)(uintptr_t)tables, tables, STARSTRUCK_VMM_MAX_TABLE_PAGES));
    assert(starstruck_vrange_init(&ranges, map.physical_base,
        TEST_ARENA_PAGES * TEST_PAGE_SIZE));
    initial_free = pmm.free_pages;

    assert(starstruck_task_runtime_init(
        &runtime, 2U, &ranges, &pmm, &vmm, 4U));
    assert(starstruck_task_runtime_create(
        &runtime, task_entry, (void *)(uintptr_t)0x1234U, task_exit, &first));
    assert(first != STARSTRUCK_TASK_INVALID_ID);
    assert(starstruck_task_runtime_create(
        &runtime, task_entry, (void *)(uintptr_t)0x5678U, task_exit, &second));
    assert(second != first);
    assert(starstruck_task_runtime_validate(&runtime));
    assert(starstruck_task_runtime_context(&runtime, first) != NULL);
    assert(starstruck_task_runtime_context(&runtime, second) != NULL);
    assert(pmm.free_pages == initial_free - 8U);

    assert(starstruck_task_runtime_select_next(&runtime, &selected));
    assert(selected == first);
    assert(!starstruck_task_runtime_reap(&runtime, first));

    /* A yielded task remains ineligible until execution leaves its stack. */
    assert(starstruck_task_runtime_yield_current(&runtime));
    assert(starstruck_task_runtime_select_next(&runtime, &selected));
    assert(selected == second);
    assert(starstruck_task_runtime_yield_current(&runtime));
    assert(!starstruck_task_runtime_select_next(&runtime, &selected));
    assert(selected == STARSTRUCK_TASK_INVALID_ID);

    assert(starstruck_task_runtime_mark_switched_off(&runtime, first));
    assert(starstruck_task_runtime_select_next(&runtime, &selected));
    assert(selected == first);
    assert(starstruck_task_runtime_terminate_current(&runtime));
    assert(!starstruck_task_runtime_reap(&runtime, first));
    assert(starstruck_task_runtime_mark_switched_off(&runtime, first));
    assert(starstruck_task_runtime_reap(&runtime, first));
    assert(starstruck_task_runtime_context(&runtime, first) == NULL);
    assert(pmm.free_pages == initial_free - 4U);

    assert(starstruck_task_runtime_terminate(&runtime, second));
    assert(starstruck_task_runtime_mark_switched_off(&runtime, second));
    assert(starstruck_task_runtime_reap(&runtime, second));
    assert(pmm.free_pages == initial_free);
    assert(ranges.allocated_pages == 0U);
    assert(starstruck_task_runtime_validate(&runtime));

    free(tables);
    free(root);
    free(physical);
}

static void test_creation_failure_does_not_leak_task_slot(void)
{
    uint8_t *physical = aligned_alloc(TEST_PAGE_SIZE,
        TEST_ARENA_PAGES * TEST_PAGE_SIZE);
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
    struct starstruck_task_runtime runtime;
    uint64_t task_id = 99U;
    uint64_t initial_free;

    assert(physical != NULL && root != NULL && tables != NULL);
    initialize_memory(physical, root, tables, &map, &reservation);
    assert(starstruck_pmm_init_with_metadata(&pmm, &map, 1U,
        &reservation, 1U, metadata, TEST_ARENA_PAGES));
    assert(starstruck_vmm_init(&vmm, (uint64_t)(uintptr_t)root, root,
        (uint64_t)(uintptr_t)tables, tables, STARSTRUCK_VMM_MAX_TABLE_PAGES));
    assert(starstruck_vrange_init(&ranges, map.physical_base,
        TEST_ARENA_PAGES * TEST_PAGE_SIZE));
    initial_free = pmm.free_pages;

    assert(starstruck_task_runtime_init(
        &runtime, 1U, &ranges, &pmm, &vmm, 4U));
    assert(!starstruck_task_runtime_create(
        &runtime, NULL, NULL, task_exit, &task_id));
    assert(task_id == STARSTRUCK_TASK_INVALID_ID);
    assert(starstruck_task_runtime_validate(&runtime));
    assert(pmm.free_pages == initial_free);
    assert(ranges.allocated_pages == 0U);

    free(tables);
    free(root);
    free(physical);
}

int main(void)
{
    test_task_stack_ownership_and_reaping();
    test_creation_failure_does_not_leak_task_slot();
    puts("task runtime stack ownership tests passed.");
    return 0;
}
