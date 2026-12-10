#include "virtual_range.h"

#define PAGE_MASK (STARSTRUCK_VRANGE_PAGE_SIZE - 1ULL)

static int range_end(uint64_t base, uint64_t pages, uint64_t *end_out)
{
    uint64_t bytes;
    if (pages == 0U || pages > UINT64_MAX / STARSTRUCK_VRANGE_PAGE_SIZE)
        return 0;
    bytes = pages * STARSTRUCK_VRANGE_PAGE_SIZE;
    if (base > UINT64_MAX - bytes)
        return 0;
    *end_out = base + bytes;
    return 1;
}

static int valid_extent(uint64_t base, uint64_t pages)
{
    uint64_t end;
    return base != 0U && (base & PAGE_MASK) == 0U &&
        range_end(base, pages, &end) &&
        end <= STARSTRUCK_VRANGE_LOWER_LIMIT;
}

int starstruck_vrange_init(
    struct starstruck_vrange_allocator *allocator,
    uint64_t virtual_base,
    uint64_t byte_size)
{
    uint64_t end;
    uint64_t aligned_base;
    uint64_t aligned_end;
    uint64_t pages;
    size_t i;

    if (allocator == NULL || virtual_base == 0U || byte_size == 0U ||
        virtual_base > UINT64_MAX - byte_size)
        return 0;
    end = virtual_base + byte_size;
    if (end > STARSTRUCK_VRANGE_LOWER_LIMIT)
        return 0;
    aligned_base = (virtual_base + PAGE_MASK) & ~PAGE_MASK;
    aligned_end = end & ~PAGE_MASK;
    if (aligned_base < virtual_base || aligned_end <= aligned_base)
        return 0;
    pages = (aligned_end - aligned_base) / STARSTRUCK_VRANGE_PAGE_SIZE;

    for (i = 0U; i < sizeof(*allocator); ++i)
        ((uint8_t *)allocator)[i] = 0U;
    allocator->free_ranges[0].virtual_base = aligned_base;
    allocator->free_ranges[0].page_count = pages;
    allocator->free_range_count = 1U;
    allocator->managed_base = aligned_base;
    allocator->managed_pages = pages;
    allocator->free_pages = pages;
    return 1;
}

static size_t allocated_insert_index(
    const struct starstruck_vrange_allocator *allocator,
    uint64_t base)
{
    size_t index = 0U;
    while (index < allocator->allocated_range_count &&
           allocator->allocated_ranges[index].virtual_base < base)
        ++index;
    return index;
}

static int insert_allocated(
    struct starstruck_vrange_allocator *allocator,
    uint64_t base,
    uint64_t pages)
{
    size_t index = allocated_insert_index(allocator, base);
    size_t i;
    if (allocator->allocated_range_count >= STARSTRUCK_VRANGE_MAX_ALLOCATIONS)
        return 0;
    for (i = allocator->allocated_range_count; i > index; --i)
        allocator->allocated_ranges[i] = allocator->allocated_ranges[i - 1U];
    allocator->allocated_ranges[index].virtual_base = base;
    allocator->allocated_ranges[index].page_count = pages;
    ++allocator->allocated_range_count;
    return 1;
}

static int free_insert_would_fit(
    const struct starstruck_vrange_allocator *allocator,
    uint64_t base,
    uint64_t pages)
{
    uint64_t end;
    size_t index = 0U;
    int joins_left = 0;
    int joins_right = 0;
    if (!range_end(base, pages, &end))
        return 0;
    while (index < allocator->free_range_count &&
           allocator->free_ranges[index].virtual_base < base)
        ++index;
    if (index > 0U) {
        uint64_t left_end;
        if (!range_end(allocator->free_ranges[index - 1U].virtual_base,
                       allocator->free_ranges[index - 1U].page_count, &left_end) ||
            left_end > base)
            return 0;
        joins_left = (left_end == base);
    }
    if (index < allocator->free_range_count) {
        if (end > allocator->free_ranges[index].virtual_base)
            return 0;
        joins_right = (end == allocator->free_ranges[index].virtual_base);
    }
    return allocator->free_range_count < STARSTRUCK_VRANGE_MAX_RANGES ||
        joins_left || joins_right;
}

static void insert_free(
    struct starstruck_vrange_allocator *allocator,
    uint64_t base,
    uint64_t pages)
{
    size_t index = 0U;
    size_t i;
    while (index < allocator->free_range_count &&
           allocator->free_ranges[index].virtual_base < base)
        ++index;
    if (allocator->free_range_count == STARSTRUCK_VRANGE_MAX_RANGES) {
        uint64_t left_end = 0U;
        uint64_t new_end = 0U;
        int joins_left = 0;
        int joins_right = 0;
        if (index > 0U) {
            if (!range_end(allocator->free_ranges[index - 1U].virtual_base,
                           allocator->free_ranges[index - 1U].page_count,
                           &left_end))
                return;
            joins_left = left_end == base;
        }
        if (!range_end(base, pages, &new_end))
            return;
        if (index < allocator->free_range_count)
            joins_right = new_end == allocator->free_ranges[index].virtual_base;
        if (joins_left && joins_right) {
            allocator->free_ranges[index - 1U].page_count += pages +
                allocator->free_ranges[index].page_count;
            for (i = index; i + 1U < allocator->free_range_count; ++i)
                allocator->free_ranges[i] = allocator->free_ranges[i + 1U];
            --allocator->free_range_count;
        } else if (joins_left) {
            allocator->free_ranges[index - 1U].page_count += pages;
        } else if (joins_right) {
            allocator->free_ranges[index].virtual_base = base;
            allocator->free_ranges[index].page_count += pages;
        }
        return;
    }
    for (i = allocator->free_range_count; i > index; --i)
        allocator->free_ranges[i] = allocator->free_ranges[i - 1U];
    allocator->free_ranges[index].virtual_base = base;
    allocator->free_ranges[index].page_count = pages;
    ++allocator->free_range_count;

    if (index > 0U) {
        uint64_t left_end = 0U;
        struct starstruck_vrange *left = &allocator->free_ranges[index - 1U];
        if (!range_end(left->virtual_base, left->page_count, &left_end))
            return;
        if (left_end == allocator->free_ranges[index].virtual_base) {
            left->page_count += allocator->free_ranges[index].page_count;
            for (i = index; i + 1U < allocator->free_range_count; ++i)
                allocator->free_ranges[i] = allocator->free_ranges[i + 1U];
            --allocator->free_range_count;
            --index;
        }
    }
    if (index + 1U < allocator->free_range_count) {
        uint64_t current_end = 0U;
        struct starstruck_vrange *current = &allocator->free_ranges[index];
        if (!range_end(current->virtual_base, current->page_count, &current_end))
            return;
        if (current_end == allocator->free_ranges[index + 1U].virtual_base) {
            current->page_count += allocator->free_ranges[index + 1U].page_count;
            for (i = index + 1U; i + 1U < allocator->free_range_count; ++i)
                allocator->free_ranges[i] = allocator->free_ranges[i + 1U];
            --allocator->free_range_count;
        }
    }
}

int starstruck_vrange_alloc(
    struct starstruck_vrange_allocator *allocator,
    uint64_t page_count,
    uint64_t *virtual_base_out)
{
    size_t i;
    if (allocator == NULL || virtual_base_out == NULL || page_count == 0U ||
        !starstruck_vrange_validate(allocator) ||
        allocator->allocated_range_count >= STARSTRUCK_VRANGE_MAX_ALLOCATIONS)
        return 0;
    for (i = 0U; i < allocator->free_range_count; ++i) {
        struct starstruck_vrange *range = &allocator->free_ranges[i];
        uint64_t base;
        if (range->page_count < page_count)
            continue;
        base = range->virtual_base;
        if (range->page_count == page_count) {
            size_t j;
            for (j = i; j + 1U < allocator->free_range_count; ++j)
                allocator->free_ranges[j] = allocator->free_ranges[j + 1U];
            --allocator->free_range_count;
        } else {
            range->virtual_base += page_count * STARSTRUCK_VRANGE_PAGE_SIZE;
            range->page_count -= page_count;
        }
        if (!insert_allocated(allocator, base, page_count))
            return 0;
        allocator->free_pages -= page_count;
        allocator->allocated_pages += page_count;
        *virtual_base_out = base;
        return 1;
    }
    return 0;
}

int starstruck_vrange_free(
    struct starstruck_vrange_allocator *allocator,
    uint64_t virtual_base,
    uint64_t page_count)
{
    size_t i;
    if (allocator == NULL || !valid_extent(virtual_base, page_count) ||
        !starstruck_vrange_validate(allocator) ||
        !free_insert_would_fit(allocator, virtual_base, page_count))
        return 0;
    for (i = 0U; i < allocator->allocated_range_count; ++i) {
        if (allocator->allocated_ranges[i].virtual_base == virtual_base &&
            allocator->allocated_ranges[i].page_count == page_count)
            break;
    }
    if (i == allocator->allocated_range_count)
        return 0;
    insert_free(allocator, virtual_base, page_count);
    for (; i + 1U < allocator->allocated_range_count; ++i)
        allocator->allocated_ranges[i] = allocator->allocated_ranges[i + 1U];
    --allocator->allocated_range_count;
    allocator->allocated_pages -= page_count;
    allocator->free_pages += page_count;
    return 1;
}

int starstruck_vrange_validate(
    const struct starstruck_vrange_allocator *allocator)
{
    uint64_t free_total = 0U;
    uint64_t allocated_total = 0U;
    uint64_t managed_end;
    uint64_t previous_end = 0U;
    size_t i;

    if (allocator == NULL || allocator->managed_base == 0U ||
        (allocator->managed_base & PAGE_MASK) != 0U ||
        allocator->managed_pages == 0U ||
        !range_end(allocator->managed_base, allocator->managed_pages, &managed_end) ||
        managed_end > STARSTRUCK_VRANGE_LOWER_LIMIT ||
        allocator->free_range_count > STARSTRUCK_VRANGE_MAX_RANGES ||
        allocator->allocated_range_count > STARSTRUCK_VRANGE_MAX_ALLOCATIONS)
        return 0;
    for (i = 0U; i < allocator->free_range_count; ++i) {
        const struct starstruck_vrange *range = &allocator->free_ranges[i];
        uint64_t end;
        if (!valid_extent(range->virtual_base, range->page_count) ||
            !range_end(range->virtual_base, range->page_count, &end) ||
            range->virtual_base < allocator->managed_base || end > managed_end ||
            (i != 0U && range->virtual_base <= previous_end) ||
            free_total > UINT64_MAX - range->page_count)
            return 0;
        previous_end = end;
        free_total += range->page_count;
    }
    previous_end = 0U;
    for (i = 0U; i < allocator->allocated_range_count; ++i) {
        const struct starstruck_vrange *range = &allocator->allocated_ranges[i];
        uint64_t end;
        if (!valid_extent(range->virtual_base, range->page_count) ||
            !range_end(range->virtual_base, range->page_count, &end) ||
            range->virtual_base < allocator->managed_base || end > managed_end ||
            (i != 0U && range->virtual_base < previous_end) ||
            allocated_total > UINT64_MAX - range->page_count)
            return 0;
        previous_end = end;
        allocated_total += range->page_count;
    }
    for (i = 0U; i < allocator->free_range_count; ++i) {
        size_t j;
        uint64_t free_end = 0U;
        if (!range_end(allocator->free_ranges[i].virtual_base,
                        allocator->free_ranges[i].page_count, &free_end))
            return 0;
        for (j = 0U; j < allocator->allocated_range_count; ++j) {
            uint64_t allocated_end = 0U;
            if (!range_end(allocator->allocated_ranges[j].virtual_base,
                            allocator->allocated_ranges[j].page_count,
                            &allocated_end))
                return 0;
            if (allocator->free_ranges[i].virtual_base < allocated_end &&
                allocator->allocated_ranges[j].virtual_base < free_end)
                return 0;
        }
    }
    if (free_total > UINT64_MAX - allocated_total)
        return 0;
    return free_total == allocator->free_pages &&
        allocated_total == allocator->allocated_pages &&
        allocator->managed_pages == free_total + allocated_total;
}
