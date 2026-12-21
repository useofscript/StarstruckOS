#include "live_wipe.h"

#define PTE_PRESENT  (1ULL << 0)
#define PTE_WRITABLE (1ULL << 1)
#define PTE_LARGE    (1ULL << 7)
#define ENTRIES_PER_TABLE 512U
#define TWO_MIB (1ULL << 21)

static int wiped_type(uint32_t type)
{
    return type == (uint32_t)STARSTRUCK_MEMORY_USABLE ||
        type == (uint32_t)STARSTRUCK_MEMORY_BOOTLOADER_RECLAIMABLE ||
        type == (uint32_t)STARSTRUCK_MEMORY_FRAMEBUFFER;
}

/* [base, end) of source index, 0 if it is empty, overflows or is not wiped. */
static int source_range(const struct starstruck_live_wipe_plan *plan,
                        uint32_t source, uint64_t *base, uint64_t *end)
{
    uint64_t b, size;
    if (source < plan->map_count) {
        const struct starstruck_memory_map_entry *entry = &plan->map[source];
        if (!wiped_type(entry->type) ||
            entry->page_count > UINT64_MAX / STARSTRUCK_LIVE_WIPE_PAGE_SIZE)
            return 0;
        b = entry->physical_base;
        size = entry->page_count * STARSTRUCK_LIVE_WIPE_PAGE_SIZE;
    } else {
        uint32_t index = source - plan->map_count;
        if (index >= plan->extra_count)
            return 0;
        b = plan->extra[index].base;
        size = plan->extra[index].size;
    }
    if (size == 0U || size > UINT64_MAX - b)
        return 0;
    *base = b;
    *end = b + size;
    return 1;
}

static int plan_valid(const struct starstruck_live_wipe_plan *plan)
{
    uint32_t i;
    if (plan == NULL || (plan->map == NULL && plan->map_count != 0U) ||
        plan->extra_count > STARSTRUCK_LIVE_WIPE_MAX_EXTRA ||
        plan->keep_count > STARSTRUCK_LIVE_WIPE_MAX_KEEP ||
        plan->map_count > UINT32_MAX - STARSTRUCK_LIVE_WIPE_MAX_EXTRA)
        return 0;
    for (i = 0U; i < plan->keep_count; ++i) {
        if (plan->keep[i].size > UINT64_MAX - plan->keep[i].base)
            return 0;
    }
    return 1;
}

int starstruck_live_wipe_next(
    const struct starstruck_live_wipe_plan *plan,
    struct starstruck_live_wipe_cursor *cursor,
    struct starstruck_live_wipe_range *out)
{
    uint32_t total;

    if (cursor == NULL || out == NULL || !plan_valid(plan))
        return 0;
    total = plan->map_count + plan->extra_count;
    while (cursor->source < total) {
        uint64_t base, end, position;
        uint32_t i;
        int moved;

        if (!source_range(plan, cursor->source, &base, &end)) {
            ++cursor->source;
            cursor->position = 0U;
            continue;
        }
        if (end > plan->limit)
            end = plan->limit;
        position = cursor->position > base ? cursor->position : base;

        /* Step over any keep range that covers the position. */
        do {
            moved = 0;
            for (i = 0U; i < plan->keep_count; ++i) {
                uint64_t keep_base = plan->keep[i].base;
                uint64_t keep_end = keep_base + plan->keep[i].size;
                if (plan->keep[i].size != 0U &&
                    position >= keep_base && position < keep_end) {
                    position = keep_end;
                    moved = 1;
                }
            }
        } while (moved);

        if (position >= end) {
            ++cursor->source;
            cursor->position = 0U;
            continue;
        }
        /* Stop at the next keep range that starts inside [position, end). */
        for (i = 0U; i < plan->keep_count; ++i) {
            uint64_t keep_base = plan->keep[i].base;
            if (plan->keep[i].size != 0U && keep_base > position && keep_base < end)
                end = keep_base;
        }
        out->base = position;
        out->size = end - position;
        cursor->position = end;
        return 1;
    }
    return 0;
}

uint64_t starstruck_live_wipe_limit(const struct starstruck_live_wipe_plan *plan)
{
    uint64_t highest = 0U;
    uint32_t source, i;

    if (!plan_valid(plan))
        return 0U;
    for (source = 0U; source < plan->map_count + plan->extra_count; ++source) {
        uint64_t base, end;
        if (source_range(plan, source, &base, &end) && end > highest)
            highest = end;
    }
    for (i = 0U; i < plan->keep_count; ++i) {
        uint64_t end = plan->keep[i].base + plan->keep[i].size;
        if (plan->keep[i].size != 0U && end > highest)
            highest = end;
    }
    if (highest == 0U)
        return 0U;
    if (highest >= STARSTRUCK_LIVE_WIPE_MAX_LIMIT)
        return STARSTRUCK_LIVE_WIPE_MAX_LIMIT;
    return (highest + STARSTRUCK_LIVE_WIPE_GIB - 1U) & ~(STARSTRUCK_LIVE_WIPE_GIB - 1U);
}

uint32_t starstruck_live_wipe_table_pages(uint64_t limit, int huge_1g)
{
    if (limit == 0U || limit > STARSTRUCK_LIVE_WIPE_MAX_LIMIT ||
        (limit & (STARSTRUCK_LIVE_WIPE_GIB - 1U)) != 0U)
        return 0U;
    return huge_1g ? 2U : 2U + (uint32_t)(limit / STARSTRUCK_LIVE_WIPE_GIB);
}

int starstruck_live_wipe_build_tables(
    uint64_t *tables,
    uint64_t tables_physical,
    uint32_t table_pages,
    uint64_t limit,
    int huge_1g)
{
    uint32_t needed = starstruck_live_wipe_table_pages(limit, huge_1g);
    uint32_t gib_count, g, j;
    uint64_t *pml4, *pdpt;
    size_t i;

    if (tables == NULL || needed == 0U || table_pages < needed ||
        (tables_physical & (STARSTRUCK_LIVE_WIPE_PAGE_SIZE - 1U)) != 0U ||
        tables_physical > UINT64_MAX - (uint64_t)needed * STARSTRUCK_LIVE_WIPE_PAGE_SIZE)
        return 0;
    for (i = 0U; i < (size_t)needed * ENTRIES_PER_TABLE; ++i)
        tables[i] = 0U;

    pml4 = tables;
    pdpt = tables + ENTRIES_PER_TABLE;
    pml4[0] = (tables_physical + STARSTRUCK_LIVE_WIPE_PAGE_SIZE) | PTE_PRESENT | PTE_WRITABLE;
    gib_count = (uint32_t)(limit / STARSTRUCK_LIVE_WIPE_GIB);
    for (g = 0U; g < gib_count; ++g) {
        uint64_t gib_base = (uint64_t)g * STARSTRUCK_LIVE_WIPE_GIB;
        if (huge_1g) {
            pdpt[g] = gib_base | PTE_PRESENT | PTE_WRITABLE | PTE_LARGE;
        } else {
            uint64_t *pd = tables + (size_t)(2U + g) * ENTRIES_PER_TABLE;
            pdpt[g] = (tables_physical + (uint64_t)(2U + g) * STARSTRUCK_LIVE_WIPE_PAGE_SIZE) |
                PTE_PRESENT | PTE_WRITABLE;
            for (j = 0U; j < ENTRIES_PER_TABLE; ++j)
                pd[j] = (gib_base + (uint64_t)j * TWO_MIB) | PTE_PRESENT | PTE_WRITABLE | PTE_LARGE;
        }
    }
    return 1;
}
