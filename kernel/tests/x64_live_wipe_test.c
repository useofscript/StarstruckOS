#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "live_wipe.h"

#define CHECK(condition) do { \
    if (!(condition)) { \
        fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #condition); \
        exit(1); \
    } \
} while (0)

#define PAGE 4096ULL
#define MIB (1024ULL * 1024ULL)

static struct starstruck_live_wipe_range ranges[64];

static unsigned collect(const struct starstruck_live_wipe_plan *plan)
{
    struct starstruck_live_wipe_cursor cursor;
    unsigned count = 0U;
    memset(&cursor, 0, sizeof(cursor));
    while (count < 64U && starstruck_live_wipe_next(plan, &cursor, &ranges[count]))
        ++count;
    CHECK(count < 64U);
    return count;
}

static int covered(unsigned count, unsigned long long address)
{
    unsigned i;
    for (i = 0U; i < count; ++i) {
        if (address >= ranges[i].base && address < ranges[i].base + ranges[i].size)
            return 1;
    }
    return 0;
}

int main(void)
{
    struct starstruck_memory_map_entry map[5];
    struct starstruck_live_wipe_plan plan;
    unsigned count;

    memset(map, 0, sizeof(map));
    map[0].physical_base = 0x100000U;        map[0].page_count = 256U;   /* 1-2 MiB usable */
    map[0].type = STARSTRUCK_MEMORY_USABLE;
    map[1].physical_base = 0x200000U;        map[1].page_count = 512U;   /* kernel image */
    map[1].type = STARSTRUCK_MEMORY_KERNEL;
    map[2].physical_base = 0x400000U;        map[2].page_count = 1024U;  /* 4-8 MiB reclaimable */
    map[2].type = STARSTRUCK_MEMORY_BOOTLOADER_RECLAIMABLE;
    map[3].physical_base = 0x900000U;        map[3].page_count = 16U;    /* firmware */
    map[3].type = STARSTRUCK_MEMORY_RESERVED;
    map[4].physical_base = 0x80000000ULL;    map[4].page_count = 768U;   /* framebuffer */
    map[4].type = STARSTRUCK_MEMORY_FRAMEBUFFER;

    memset(&plan, 0, sizeof(plan));
    plan.map = map;
    plan.map_count = 5U;
    plan.extra_count = 1U;
    plan.extra[0].base = 0x300000U;          /* kernel writable data */
    plan.extra[0].size = 0x10000U;
    plan.keep_count = 2U;
    plan.keep[0].base = 0x500000U;           /* wipe tables + stack inside reclaimable */
    plan.keep[0].size = 4U * PAGE;
    plan.keep[1].base = 0x100000U;           /* a keep at the very start of a range */
    plan.keep[1].size = PAGE;

    CHECK(starstruck_live_wipe_limit(&plan) == 3ULL * STARSTRUCK_LIVE_WIPE_GIB);
    plan.limit = starstruck_live_wipe_limit(&plan);

    count = collect(&plan);
    CHECK(count == 5U);
    CHECK(ranges[0].base == 0x101000U && ranges[0].size == 0xFF000U);
    CHECK(ranges[1].base == 0x400000U && ranges[1].size == 0x100000U);
    CHECK(ranges[2].base == 0x504000U && ranges[2].size == 0x2FC000U);
    CHECK(ranges[3].base == 0x80000000ULL && ranges[3].size == 768U * PAGE);
    CHECK(ranges[4].base == 0x300000U && ranges[4].size == 0x10000U);
    CHECK(!covered(count, 0x100000U));             /* kept */
    CHECK(!covered(count, 0x500000U));             /* kept */
    CHECK(!covered(count, 0x503FFFU));             /* kept */
    CHECK(covered(count, 0x504000U));
    CHECK(!covered(count, 0x200000U));             /* kernel code */
    CHECK(covered(count, 0x300000U));              /* kernel data */
    CHECK(!covered(count, 0x900000U));             /* firmware */
    CHECK(covered(count, 0x7FFFFFU));

    /* The limit clips: nothing at or above it is zeroed. */
    plan.limit = 0x600000U;
    count = collect(&plan);
    CHECK(count == 4U);
    CHECK(ranges[2].base == 0x504000U && ranges[2].size == 0xFC000U);
    CHECK(!covered(count, 0x600000U));
    CHECK(!covered(count, 0x80000000ULL));

    /* Overlapping keeps, a keep covering a whole range, bad input. */
    plan.limit = 3ULL * STARSTRUCK_LIVE_WIPE_GIB;
    plan.keep_count = 3U;
    plan.keep[2].base = 0x0U;
    plan.keep[2].size = 0x101000U;                 /* overlaps keep[1] and covers range 0 */
    count = collect(&plan);
    CHECK(count == 5U);
    CHECK(!covered(count, 0x100FFFU));
    CHECK(covered(count, 0x101000U));
    plan.keep_count = STARSTRUCK_LIVE_WIPE_MAX_KEEP + 1U;
    CHECK(collect(&plan) == 0U);
    plan.keep_count = 1U;
    plan.keep[0].base = UINT64_MAX - 10U;
    plan.keep[0].size = 100U;
    CHECK(collect(&plan) == 0U);
    CHECK(starstruck_live_wipe_limit(&plan) == 0U);
    CHECK(starstruck_live_wipe_next(NULL, NULL, NULL) == 0);

    /* An overflowing map entry is skipped, not wrapped. */
    memset(&plan, 0, sizeof(plan));
    map[0].page_count = UINT64_MAX / 2U;
    plan.map = map;
    plan.map_count = 1U;
    plan.limit = STARSTRUCK_LIVE_WIPE_MAX_LIMIT;
    CHECK(collect(&plan) == 0U);
    CHECK(starstruck_live_wipe_limit(&plan) == 0U);

    /* Limits are capped at 512 GiB. */
    plan.extra_count = 1U;
    plan.extra[0].base = 600ULL * STARSTRUCK_LIVE_WIPE_GIB;
    plan.extra[0].size = PAGE;
    CHECK(starstruck_live_wipe_limit(&plan) == STARSTRUCK_LIVE_WIPE_MAX_LIMIT);

    /* Page tables. */
    CHECK(starstruck_live_wipe_table_pages(0U, 1) == 0U);
    CHECK(starstruck_live_wipe_table_pages(MIB, 1) == 0U);
    CHECK(starstruck_live_wipe_table_pages(4ULL * STARSTRUCK_LIVE_WIPE_GIB, 1) == 2U);
    CHECK(starstruck_live_wipe_table_pages(4ULL * STARSTRUCK_LIVE_WIPE_GIB, 0) == 6U);
    CHECK(starstruck_live_wipe_table_pages(STARSTRUCK_LIVE_WIPE_MAX_LIMIT, 0) ==
          STARSTRUCK_LIVE_WIPE_MAX_TABLE_PAGES);
    CHECK(starstruck_live_wipe_table_pages(STARSTRUCK_LIVE_WIPE_MAX_LIMIT + STARSTRUCK_LIVE_WIPE_GIB, 1) == 0U);
    {
        static uint64_t tables[6 * 512];
        const uint64_t phys = 0x7000000ULL;
        unsigned g, j;

        CHECK(starstruck_live_wipe_build_tables(tables, phys, 6U, 4ULL * STARSTRUCK_LIVE_WIPE_GIB, 0) == 1);
        CHECK(tables[0] == ((phys + PAGE) | 3U));
        for (j = 1U; j < 512U; ++j)
            CHECK(tables[j] == 0U);
        for (g = 0U; g < 4U; ++g) {
            CHECK(tables[512U + g] == ((phys + (2U + g) * PAGE) | 3U));
            for (j = 0U; j < 512U; ++j)
                CHECK(tables[(2U + g) * 512U + j] ==
                      ((g * STARSTRUCK_LIVE_WIPE_GIB + j * 2ULL * MIB) | 0x83U));
        }
        CHECK(tables[512U + 4U] == 0U);

        CHECK(starstruck_live_wipe_build_tables(tables, phys, 2U, 4ULL * STARSTRUCK_LIVE_WIPE_GIB, 1) == 1);
        for (g = 0U; g < 4U; ++g)
            CHECK(tables[512U + g] == ((g * STARSTRUCK_LIVE_WIPE_GIB) | 0x83U));
        CHECK(tables[512U + 4U] == 0U);

        CHECK(starstruck_live_wipe_build_tables(tables, phys, 5U, 4ULL * STARSTRUCK_LIVE_WIPE_GIB, 0) == 0);
        CHECK(starstruck_live_wipe_build_tables(tables, phys + 8U, 6U, 4ULL * STARSTRUCK_LIVE_WIPE_GIB, 0) == 0);
        CHECK(starstruck_live_wipe_build_tables(NULL, phys, 6U, 4ULL * STARSTRUCK_LIVE_WIPE_GIB, 0) == 0);
    }

    puts("x86-64 live mode RAM wipe planner tests passed.");
    return 0;
}
