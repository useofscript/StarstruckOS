#include "x64_paging.h"

#define STARSTRUCK_PTE_PRESENT 0x001ULL
#define STARSTRUCK_PTE_WRITE   0x002ULL
#define STARSTRUCK_PTE_HUGE    0x080ULL
#define STARSTRUCK_PTE_NX      (1ULL << 63)
#define STARSTRUCK_PTE_ADDRESS 0x000ffffffffff000ULL
#define STARSTRUCK_X64_PAGING_MAX_MAPPED_PAGES 262144ULL

struct paging_builder {
    uint8_t *memory;
    uint64_t physical_base;
    uint32_t capacity;
    uint32_t used;
};

static void zero_bytes(void *memory, size_t size)
{
    uint8_t *bytes = (uint8_t *)memory;
    size_t i;
    for (i = 0U; i < size; ++i) bytes[i] = 0U;
}

static uint64_t *table_pointer(struct paging_builder *builder, uint32_t index)
{
    return (uint64_t *)(void *)(builder->memory +
        ((size_t)index * (size_t)STARSTRUCK_X64_PAGING_PAGE_SIZE));
}

static int allocate_table(struct paging_builder *builder, uint32_t *index_out)
{
    uint32_t index;
    if (builder->used >= builder->capacity) return -1;
    index = builder->used++;
    zero_bytes(table_pointer(builder, index),
        (size_t)STARSTRUCK_X64_PAGING_PAGE_SIZE);
    *index_out = index;
    return 0;
}

static uint64_t table_physical(struct paging_builder *builder, uint32_t index)
{
    return builder->physical_base +
        ((uint64_t)index * STARSTRUCK_X64_PAGING_PAGE_SIZE);
}

static int child_table(
    struct paging_builder *builder,
    uint64_t *parent_entry,
    uint32_t *child_index)
{
    uint64_t entry = *parent_entry;
    if ((entry & STARSTRUCK_PTE_PRESENT) != 0U) {
        uint64_t address;
        uint64_t offset;
        if ((entry & STARSTRUCK_PTE_HUGE) != 0U) return -2;
        address = entry & STARSTRUCK_PTE_ADDRESS;
        if (address < builder->physical_base) return -2;
        offset = address - builder->physical_base;
        if ((offset % STARSTRUCK_X64_PAGING_PAGE_SIZE) != 0U ||
            offset / STARSTRUCK_X64_PAGING_PAGE_SIZE >= builder->used)
            return -2;
        *child_index = (uint32_t)(offset / STARSTRUCK_X64_PAGING_PAGE_SIZE);
        return 0;
    }
    if (allocate_table(builder, child_index) != 0) return -1;
    *parent_entry = table_physical(builder, *child_index) |
        STARSTRUCK_PTE_PRESENT | STARSTRUCK_PTE_WRITE;
    return 0;
}

static enum starstruck_x64_paging_status map_page(
    struct paging_builder *builder,
    uint64_t physical_address,
    uint32_t flags)
{
    uint64_t *pml4 = table_pointer(builder, 0U);
    uint64_t *pdpt;
    uint64_t *pd;
    uint64_t *pt;
    uint32_t pdpt_index, pd_index, pt_index;
    int child_status;
    uint64_t pml4_index = (physical_address >> 39) & 0x1ffU;
    uint64_t pdpt_slot = (physical_address >> 30) & 0x1ffU;
    uint64_t pd_slot = (physical_address >> 21) & 0x1ffU;
    uint64_t pt_slot = (physical_address >> 12) & 0x1ffU;
    uint64_t leaf;

    child_status = child_table(builder, &pml4[pml4_index], &pdpt_index);
    if (child_status != 0)
        return child_status == -1 ? STARSTRUCK_X64_PAGING_NO_MEMORY : STARSTRUCK_X64_PAGING_COLLISION;
    pdpt = table_pointer(builder, pdpt_index);
    child_status = child_table(builder, &pdpt[pdpt_slot], &pd_index);
    if (child_status != 0)
        return child_status == -1 ? STARSTRUCK_X64_PAGING_NO_MEMORY : STARSTRUCK_X64_PAGING_COLLISION;
    pd = table_pointer(builder, pd_index);
    child_status = child_table(builder, &pd[pd_slot], &pt_index);
    if (child_status != 0)
        return child_status == -1 ? STARSTRUCK_X64_PAGING_NO_MEMORY : STARSTRUCK_X64_PAGING_COLLISION;
    pt = table_pointer(builder, pt_index);

    if ((pt[pt_slot] & STARSTRUCK_PTE_PRESENT) != 0U)
        return STARSTRUCK_X64_PAGING_COLLISION;

    leaf = physical_address | STARSTRUCK_PTE_PRESENT;
    if ((flags & STARSTRUCK_X64_MAP_WRITE) != 0U)
        leaf |= STARSTRUCK_PTE_WRITE;
    if ((flags & STARSTRUCK_X64_MAP_EXEC) == 0U)
        leaf |= STARSTRUCK_PTE_NX;
    pt[pt_slot] = leaf;
    return STARSTRUCK_X64_PAGING_OK;
}

static enum starstruck_x64_paging_status validate_ranges(
    const struct starstruck_x64_map_range *ranges,
    size_t range_count)
{
    size_t i, j;
    if (ranges == 0 || range_count == 0U || range_count > 128U)
        return STARSTRUCK_X64_PAGING_ARGUMENT;

    for (i = 0U; i < range_count; ++i) {
        uint64_t end;
        const struct starstruck_x64_map_range *range = &ranges[i];
        if (range->byte_size == 0U) return STARSTRUCK_X64_PAGING_ARGUMENT;
        if ((range->physical_base % STARSTRUCK_X64_PAGING_PAGE_SIZE) != 0U ||
            (range->byte_size % STARSTRUCK_X64_PAGING_PAGE_SIZE) != 0U)
            return STARSTRUCK_X64_PAGING_ALIGNMENT;
        if (range->physical_base >= STARSTRUCK_X64_PAGING_LOWER_CANONICAL_LIMIT ||
            range->byte_size > UINT64_MAX - range->physical_base)
            return STARSTRUCK_X64_PAGING_RANGE;
        end = range->physical_base + range->byte_size;
        if (end > STARSTRUCK_X64_PAGING_LOWER_CANONICAL_LIMIT)
            return STARSTRUCK_X64_PAGING_RANGE;
        total_mapped_pages += range->byte_size / STARSTRUCK_X64_PAGING_PAGE_SIZE;
        if (total_mapped_pages > STARSTRUCK_X64_PAGING_MAX_MAPPED_PAGES)
            return STARSTRUCK_X64_PAGING_RANGE;
        if ((range->flags & STARSTRUCK_X64_MAP_READ) == 0U ||
            (range->flags & ~(STARSTRUCK_X64_MAP_READ |
                              STARSTRUCK_X64_MAP_WRITE |
                              STARSTRUCK_X64_MAP_EXEC)) != 0U ||
            (range->flags & (STARSTRUCK_X64_MAP_WRITE |
                             STARSTRUCK_X64_MAP_EXEC)) ==
                            (STARSTRUCK_X64_MAP_WRITE |
                             STARSTRUCK_X64_MAP_EXEC))
            return STARSTRUCK_X64_PAGING_FLAGS;

        for (j = 0U; j < i; ++j) {
            uint64_t prior_end = ranges[j].physical_base + ranges[j].byte_size;
            if (range->physical_base < prior_end &&
                ranges[j].physical_base < end)
                return STARSTRUCK_X64_PAGING_OVERLAP;
        }
    }
    return STARSTRUCK_X64_PAGING_OK;
}

enum starstruck_x64_paging_status starstruck_x64_paging_build(
    void *table_memory,
    uint64_t table_physical_base,
    uint32_t table_page_count,
    const struct starstruck_x64_map_range *ranges,
    size_t range_count,
    struct starstruck_x64_paging_result *result)
{
    struct paging_builder builder;
    enum starstruck_x64_paging_status status;
    uint64_t pool_bytes, pool_end;
    size_t i;
    uint64_t total_mapped_pages = 0U;
    uint32_t root_index;
    uint32_t pool_page;

    if (result == 0) return STARSTRUCK_X64_PAGING_ARGUMENT;
    result->root_physical_address = 0U;
    result->pages_used = 0U;
    result->pages_available = 0U;

    if (table_memory == 0 || table_page_count == 0U ||
        table_page_count > STARSTRUCK_X64_PAGING_MAX_POOL_PAGES)
        return STARSTRUCK_X64_PAGING_ARGUMENT;
    if (((uintptr_t)table_memory % STARSTRUCK_X64_PAGING_PAGE_SIZE) != 0U ||
        (table_physical_base % STARSTRUCK_X64_PAGING_PAGE_SIZE) != 0U)
        return STARSTRUCK_X64_PAGING_ALIGNMENT;

    pool_bytes = (uint64_t)table_page_count * STARSTRUCK_X64_PAGING_PAGE_SIZE;
    if (table_physical_base >= STARSTRUCK_X64_PAGING_LOWER_CANONICAL_LIMIT ||
        pool_bytes > UINT64_MAX - table_physical_base)
        return STARSTRUCK_X64_PAGING_RANGE;
    pool_end = table_physical_base + pool_bytes;
    if (pool_end > STARSTRUCK_X64_PAGING_LOWER_CANONICAL_LIMIT)
        return STARSTRUCK_X64_PAGING_RANGE;

    status = validate_ranges(ranges, range_count);
    if (status != STARSTRUCK_X64_PAGING_OK) return status;

    for (i = 0U; i < range_count; ++i) {
        uint64_t range_end = ranges[i].physical_base + ranges[i].byte_size;
        if (ranges[i].physical_base < pool_end &&
            table_physical_base < range_end)
            return STARSTRUCK_X64_PAGING_OVERLAP;
    }

    builder.memory = (uint8_t *)table_memory;
    builder.physical_base = table_physical_base;
    builder.capacity = table_page_count;
    builder.used = 0U;
    if (allocate_table(&builder, &root_index) != 0 || root_index != 0U)
        return STARSTRUCK_X64_PAGING_NO_MEMORY;

    /* The page-table pages must remain accessible after this root is active. */
    for (pool_page = 0U; pool_page < table_page_count; ++pool_page) {
        status = map_page(&builder,
            table_physical(&builder, pool_page),
            STARSTRUCK_X64_MAP_READ | STARSTRUCK_X64_MAP_WRITE);
        if (status != STARSTRUCK_X64_PAGING_OK) {
            result->pages_used = builder.used;
            result->pages_available = builder.capacity;
            return status;
        }
    }

    for (i = 0U; i < range_count; ++i) {
        uint64_t address;
        uint64_t end = ranges[i].physical_base + ranges[i].byte_size;
        for (address = ranges[i].physical_base; address < end;
             address += STARSTRUCK_X64_PAGING_PAGE_SIZE) {
            status = map_page(&builder, address, ranges[i].flags);
            if (status != STARSTRUCK_X64_PAGING_OK) {
                result->pages_used = builder.used;
                result->pages_available = builder.capacity;
                return status;
            }
        }
    }

    result->root_physical_address = builder.physical_base;
    result->pages_used = builder.used;
    result->pages_available = builder.capacity;
    return STARSTRUCK_X64_PAGING_OK;
}
