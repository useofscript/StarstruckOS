#include "memory_map.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

#define DESC_SIZE 48U

static void write_u32(uint8_t *bytes, uint32_t value)
{
    bytes[0] = (uint8_t)value;
    bytes[1] = (uint8_t)(value >> 8);
    bytes[2] = (uint8_t)(value >> 16);
    bytes[3] = (uint8_t)(value >> 24);
}

static void write_u64(uint8_t *bytes, uint64_t value)
{
    write_u32(bytes, (uint32_t)value);
    write_u32(bytes + 4U, (uint32_t)(value >> 32));
}

static void descriptor(uint8_t *map, size_t index, uint32_t type,
                       uint64_t base, uint64_t pages, uint64_t attributes)
{
    uint8_t *item = map + index * DESC_SIZE;
    memset(item, 0, DESC_SIZE);
    write_u32(item, type);
    write_u64(item + 8U, base);
    write_u64(item + 24U, pages);
    write_u64(item + 32U, attributes);
}

int main(void)
{
    uint8_t map[DESC_SIZE * 4U];
    struct starstruck_memory_map_entry entries[4];
    size_t count = 99U;

    descriptor(map, 0U, 7U, 0x100000ULL, 4U, 8U);
    descriptor(map, 1U, 7U, 0x104000ULL, 2U, 8U);
    descriptor(map, 2U, 9U, 0x200000ULL, 1U, 0U);
    descriptor(map, 3U, 10U, 0x300000ULL, 1U, 0U);

    assert(starstruck_memory_map_normalize(
        map, sizeof(map), DESC_SIZE, 1U, entries, 4U, &count) ==
        STARSTRUCK_MEMORY_MAP_OK);
    assert(count == 3U);
    assert(entries[0].physical_base == 0x100000ULL);
    assert(entries[0].page_count == 6U);
    assert(entries[0].type == STARSTRUCK_MEMORY_USABLE);
    assert(entries[0].attributes == 8U);
    assert(entries[1].type == STARSTRUCK_MEMORY_ACPI_RECLAIMABLE);
    assert(entries[2].type == STARSTRUCK_MEMORY_ACPI_NVS);

    assert(starstruck_memory_map_normalize(
        map, sizeof(map), DESC_SIZE, 2U, entries, 4U, &count) ==
        STARSTRUCK_MEMORY_MAP_ERROR_VERSION);
    assert(starstruck_memory_map_normalize(
        map, sizeof(map) - 1U, DESC_SIZE, 1U, entries, 4U, &count) ==
        STARSTRUCK_MEMORY_MAP_ERROR_SIZE);
    assert(starstruck_memory_map_normalize(
        map, sizeof(map), DESC_SIZE, 1U, entries, 2U, &count) ==
        STARSTRUCK_MEMORY_MAP_ERROR_LIMIT);

    descriptor(map, 1U, 7U, 0x103000ULL, 2U, 8U);
    assert(starstruck_memory_map_normalize(
        map, DESC_SIZE * 2U, DESC_SIZE, 1U, entries, 4U, &count) ==
        STARSTRUCK_MEMORY_MAP_ERROR_ORDER);

    descriptor(map, 0U, 7U, 0x100000ULL, UINT64_MAX, 0U);
    assert(starstruck_memory_map_normalize(
        map, DESC_SIZE, DESC_SIZE, 1U, entries, 4U, &count) ==
        STARSTRUCK_MEMORY_MAP_ERROR_RANGE);

    puts("UEFI memory-map normalization tests passed.");
    return 0;
}
