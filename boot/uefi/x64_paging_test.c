#include "x64_paging.h"

#include <assert.h>
#include <stdio.h>
#include <stdint.h>

#define PTE_PRESENT 0x001ULL
#define PTE_WRITE 0x002ULL
#define PTE_NX (1ULL << 63)
#define PTE_ADDRESS 0x000ffffffffff000ULL

_Alignas(4096) static uint8_t pool[32U * 4096U];

static uint64_t *table_at(uint64_t physical)
{
    uint64_t offset = physical - 0x10000000ULL;
    assert((offset % 4096U) == 0U);
    assert(offset < sizeof(pool));
    return (uint64_t *)(void *)(pool + offset);
}

static uint64_t lookup(uint64_t root, uint64_t virtual_address)
{
    uint64_t entry;
    entry = table_at(root)[(virtual_address >> 39) & 0x1ffU];
    if ((entry & PTE_PRESENT) == 0U) return 0U;
    entry = table_at(entry & PTE_ADDRESS)[(virtual_address >> 30) & 0x1ffU];
    if ((entry & PTE_PRESENT) == 0U) return 0U;
    entry = table_at(entry & PTE_ADDRESS)[(virtual_address >> 21) & 0x1ffU];
    if ((entry & PTE_PRESENT) == 0U) return 0U;
    entry = table_at(entry & PTE_ADDRESS)[(virtual_address >> 12) & 0x1ffU];
    return entry;
}

static void reset_pool(void)
{
    size_t i;
    for (i = 0U; i < sizeof(pool); ++i) pool[i] = 0U;
}

static void test_identity_map_and_permissions(void)
{
    struct starstruck_x64_map_range ranges[] = {
        {0x200000ULL, 0x2000ULL, STARSTRUCK_X64_MAP_READ | STARSTRUCK_X64_MAP_EXEC},
        {0x202000ULL, 0x1000ULL, STARSTRUCK_X64_MAP_READ | STARSTRUCK_X64_MAP_WRITE}
    };
    struct starstruck_x64_paging_result result;
    uint64_t code, data;
    reset_pool();
    assert(starstruck_x64_paging_build(pool, 0x10000000ULL, 32U,
        ranges, 2U, &result) == STARSTRUCK_X64_PAGING_OK);
    assert(result.root_physical_address == 0x10000000ULL);
    assert(result.pages_used == 4U);
    code = lookup(result.root_physical_address, 0x200000ULL);
    data = lookup(result.root_physical_address, 0x202000ULL);
    assert((code & PTE_PRESENT) != 0U);
    assert((code & PTE_ADDRESS) == 0x200000ULL);
    assert((code & PTE_WRITE) == 0U);
    assert((code & PTE_NX) == 0U);
    assert((data & PTE_PRESENT) != 0U);
    assert((data & PTE_WRITE) != 0U);
    assert((data & PTE_NX) != 0U);
    assert((lookup(result.root_physical_address, 0x10000000ULL) &
            (PTE_PRESENT | PTE_WRITE | PTE_NX)) ==
           (PTE_PRESENT | PTE_WRITE | PTE_NX));
}

static void test_guard_page_is_not_mapped(void)
{
    struct starstruck_x64_map_range ranges[] = {
        {0x800000ULL, 0x1000ULL, STARSTRUCK_X64_MAP_READ | STARSTRUCK_X64_MAP_WRITE},
        {0x802000ULL, 0x10000ULL, STARSTRUCK_X64_MAP_READ | STARSTRUCK_X64_MAP_WRITE}
    };
    struct starstruck_x64_paging_result result;
    reset_pool();
    assert(starstruck_x64_paging_build(pool, 0x10000000ULL, 32U,
        ranges, 2U, &result) == STARSTRUCK_X64_PAGING_OK);
    assert((lookup(result.root_physical_address, 0x800000ULL) & PTE_PRESENT) != 0U);
    assert(lookup(result.root_physical_address, 0x801000ULL) == 0U);
    assert((lookup(result.root_physical_address, 0x802000ULL) & PTE_PRESENT) != 0U);
}

static void test_invalid_ranges(void)
{
    struct starstruck_x64_paging_result result;
    struct starstruck_x64_map_range range;

    range.physical_base = 0x200001ULL;
    range.byte_size = 0x1000ULL;
    range.flags = STARSTRUCK_X64_MAP_READ;
    assert(starstruck_x64_paging_build(pool, 0x10000000ULL, 32U,
        &range, 1U, &result) == STARSTRUCK_X64_PAGING_ALIGNMENT);

    range.physical_base = 0x200000ULL;
    range.byte_size = 0x1000ULL;
    range.flags = STARSTRUCK_X64_MAP_READ | STARSTRUCK_X64_MAP_WRITE |
                  STARSTRUCK_X64_MAP_EXEC;
    assert(starstruck_x64_paging_build(pool, 0x10000000ULL, 32U,
        &range, 1U, &result) == STARSTRUCK_X64_PAGING_FLAGS);

    range.physical_base = 0x10000000ULL;
    range.flags = STARSTRUCK_X64_MAP_READ;
    assert(starstruck_x64_paging_build(pool, 0x10000000ULL, 32U,
        &range, 1U, &result) == STARSTRUCK_X64_PAGING_OVERLAP);

    range.physical_base = STARSTRUCK_X64_PAGING_LOWER_CANONICAL_LIMIT - 4096U;
    range.byte_size = 8192U;
    assert(starstruck_x64_paging_build(pool, 0x10000000ULL, 32U,
        &range, 1U, &result) == STARSTRUCK_X64_PAGING_RANGE);

    range.physical_base = 0x200000ULL;
    range.byte_size = 0U;
    assert(starstruck_x64_paging_build(pool, 0x10000000ULL, 32U,
        &range, 1U, &result) == STARSTRUCK_X64_PAGING_ARGUMENT);

    range.byte_size = 0x1000ULL;
    range.physical_base = 0x200000ULL;
    range.flags = STARSTRUCK_X64_MAP_WRITE;
    assert(starstruck_x64_paging_build(pool, 0x10000000ULL, 32U,
        &range, 1U, &result) == STARSTRUCK_X64_PAGING_FLAGS);
}

static void test_pool_bounds_and_exhaustion(void)
{
    struct starstruck_x64_paging_result result;
    struct starstruck_x64_map_range range = {
        0x40000000ULL, 0x1000ULL, STARSTRUCK_X64_MAP_READ
    };
    assert(starstruck_x64_paging_build(pool, 0x10000000ULL, 3U,
        &range, 1U, &result) == STARSTRUCK_X64_PAGING_NO_MEMORY);
    assert(starstruck_x64_paging_build(pool, 0x10000001ULL, 32U,
        &range, 1U, &result) == STARSTRUCK_X64_PAGING_ALIGNMENT);
    assert(starstruck_x64_paging_build(pool, 0x10000000ULL, 0U,
        &range, 1U, &result) == STARSTRUCK_X64_PAGING_ARGUMENT);
}

int main(void)
{
    test_identity_map_and_permissions();
    test_guard_page_is_not_mapped();
    test_invalid_ranges();
    test_pool_bounds_and_exhaustion();
    puts("x86-64 page-table builder tests passed.");
    return 0;
}
