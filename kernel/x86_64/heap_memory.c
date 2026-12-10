#include "heap_memory.h"

static void zero_object(void *object, size_t size)
{
    volatile uint8_t *bytes = (volatile uint8_t *)object;
    size_t i;
    for (i = 0U; i < size; ++i)
        bytes[i] = 0U;
}

int starstruck_heap_memory_page_count(size_t arena_bytes, uint64_t *page_count_out)
{
    uint64_t rounded;
    uint64_t pages;

    if (page_count_out == NULL ||
        arena_bytes < STARSTRUCK_HEAP_MINIMUM_BYTES ||
        arena_bytes > SIZE_MAX - (size_t)(STARSTRUCK_HEAP_MEMORY_PAGE_SIZE - 1U))
        return 0;

    rounded = (uint64_t)arena_bytes +
        (STARSTRUCK_HEAP_MEMORY_PAGE_SIZE - 1U);
    pages = rounded / STARSTRUCK_HEAP_MEMORY_PAGE_SIZE;
    if (pages == 0U || pages > STARSTRUCK_HEAP_MEMORY_MAX_PAGES)
        return 0;

    *page_count_out = pages;
    return 1;
}

static int cleanup_backing(
    struct starstruck_heap_memory *memory,
    struct starstruck_vrange_allocator *ranges,
    struct starstruck_vmm *vmm,
    struct starstruck_pmm *pmm)
{
    uint64_t i;

    for (i = memory->page_count; i > 0U; --i) {
        uint64_t index = i - 1U;
        uint64_t virtual_address = memory->virtual_base +
            index * STARSTRUCK_HEAP_MEMORY_PAGE_SIZE;

        if (memory->mapped[index] != 0U) {
            if (!starstruck_vmm_unmap_page(
                    vmm, pmm, memory->physical_pages[index], virtual_address))
                return 0;
            memory->mapped[index] = 0U;
        }
        if (memory->allocated[index] != 0U) {
            if (!starstruck_pmm_free_page(pmm, memory->physical_pages[index]))
                return 0;
            memory->allocated[index] = 0U;
        }
    }

    if (memory->range_reserved != 0) {
        if (!starstruck_vrange_free(
                ranges, memory->virtual_base, memory->page_count))
            return 0;
        memory->range_reserved = 0;
    }

    zero_object(memory, sizeof(*memory));
    return 1;
}

int starstruck_heap_memory_init(
    struct starstruck_heap_memory *memory,
    struct starstruck_vrange_allocator *ranges,
    struct starstruck_vmm *vmm,
    struct starstruck_pmm *pmm,
    size_t arena_bytes)
{
    uint64_t pages;
    uint64_t i;

    if (memory == NULL || ranges == NULL || vmm == NULL || pmm == NULL ||
        !starstruck_heap_memory_page_count(arena_bytes, &pages) ||
        !starstruck_vrange_validate(ranges) ||
        !starstruck_pmm_validate(pmm))
        return 0;

    zero_object(memory, sizeof(*memory));
    if (!starstruck_vrange_alloc(ranges, pages, &memory->virtual_base))
        return 0;

    memory->range_reserved = 1;
    memory->page_count = pages;
    memory->arena_bytes = arena_bytes;

    for (i = 0U; i < pages; ++i) {
        uint64_t physical_address;
        uint64_t virtual_address = memory->virtual_base +
            i * STARSTRUCK_HEAP_MEMORY_PAGE_SIZE;
        volatile uint8_t *page;
        size_t byte;

        if (!starstruck_pmm_alloc_page(pmm, &physical_address))
            goto rollback;

        memory->physical_pages[i] = physical_address;
        memory->allocated[i] = 1U;

        if (!starstruck_vmm_map_page(
                vmm, pmm, physical_address, virtual_address))
            goto rollback;

        memory->mapped[i] = 1U;
        page = (volatile uint8_t *)(uintptr_t)virtual_address;
        for (byte = 0U; byte < (size_t)STARSTRUCK_HEAP_MEMORY_PAGE_SIZE; ++byte)
            page[byte] = 0U;
    }

    if (!starstruck_heap_init(
            &memory->heap,
            (void *)(uintptr_t)memory->virtual_base,
            arena_bytes))
        goto rollback;

    memory->heap_ready = 1;
    if (!starstruck_heap_memory_validate(memory, ranges, pmm))
        goto rollback;

    return 1;

rollback:
    (void)cleanup_backing(memory, ranges, vmm, pmm);
    return 0;
}

int starstruck_heap_memory_destroy(
    struct starstruck_heap_memory *memory,
    struct starstruck_vrange_allocator *ranges,
    struct starstruck_vmm *vmm,
    struct starstruck_pmm *pmm)
{
    if (memory == NULL || ranges == NULL || vmm == NULL || pmm == NULL)
        return 0;
    if (memory->heap_ready != 0 &&
        (memory->heap.allocation_count != 0U ||
         memory->heap.allocated_bytes != 0U))
        return 0;
    return cleanup_backing(memory, ranges, vmm, pmm);
}

int starstruck_heap_memory_validate(
    const struct starstruck_heap_memory *memory,
    const struct starstruck_vrange_allocator *ranges,
    const struct starstruck_pmm *pmm)
{
    uint64_t i;
    int reservation_found = 0;

    if (memory == NULL || ranges == NULL || pmm == NULL ||
        memory->range_reserved == 0 || memory->heap_ready == 0 ||
        memory->page_count == 0U ||
        memory->page_count > STARSTRUCK_HEAP_MEMORY_MAX_PAGES ||
        !starstruck_vrange_validate(ranges) ||
        !starstruck_pmm_validate(pmm) ||
        !starstruck_heap_validate(&memory->heap))
        return 0;

    for (i = 0U; i < ranges->allocated_range_count; ++i) {
        if (ranges->allocated_ranges[i].virtual_base == memory->virtual_base &&
            ranges->allocated_ranges[i].page_count == memory->page_count) {
            reservation_found = 1;
            break;
        }
    }
    if (!reservation_found)
        return 0;

    for (i = 0U; i < memory->page_count; ++i) {
        if (memory->allocated[i] == 0U || memory->mapped[i] == 0U ||
            !starstruck_pmm_page_is_allocated(pmm, memory->physical_pages[i]))
            return 0;
    }
    return 1;
}
