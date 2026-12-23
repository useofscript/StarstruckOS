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

    {
        uint8_t reclaim_map[DESC_SIZE * 7U];
        struct starstruck_memory_map_entry out[7];

        /* Low boot-services memory stays reserved (real-mode users). */
        descriptor(reclaim_map, 0U, 4U, 0x1000ULL, 15U, 8U);
        /* Boot-services code and data above 1 MiB merge into one range. */
        descriptor(reclaim_map, 1U, 3U, 0x100000ULL, 2U, 8U);
        descriptor(reclaim_map, 2U, 4U, 0x102000ULL, 3U, 8U);
        /* Loader data stays reserved: the kernel still uses it. */
        descriptor(reclaim_map, 3U, 2U, 0x105000ULL, 1U, 8U);
        /* Runtime services data stays reserved. */
        descriptor(reclaim_map, 4U, 6U, 0x107000ULL, 1U, 8U);
        /* Boot-services data flagged EFI_MEMORY_RUNTIME stays reserved. */
        descriptor(reclaim_map, 5U, 4U, 0x109000ULL, 1U, 8U | (1ULL << 63));
        /* Higher boot-services data is reclaimable too. */
        descriptor(reclaim_map, 6U, 4U, 0x200000ULL, 1U, 8U);

        assert(starstruck_memory_map_normalize(
            reclaim_map, sizeof(reclaim_map), DESC_SIZE, 1U, out, 7U, &count) ==
            STARSTRUCK_MEMORY_MAP_OK);
        assert(count == 6U);
        assert(out[0].physical_base == 0x1000ULL);
        assert(out[0].type == STARSTRUCK_MEMORY_RESERVED);
        assert(out[1].physical_base == 0x100000ULL);
        assert(out[1].page_count == 5U);
        assert(out[1].type == STARSTRUCK_MEMORY_BOOTLOADER_RECLAIMABLE);
        assert(out[2].type == STARSTRUCK_MEMORY_RESERVED);
        assert(out[3].type == STARSTRUCK_MEMORY_RESERVED);
        assert(out[4].physical_base == 0x109000ULL);
        assert(out[4].type == STARSTRUCK_MEMORY_RESERVED);
        assert(out[5].physical_base == 0x200000ULL);
        assert(out[5].type == STARSTRUCK_MEMORY_BOOTLOADER_RECLAIMABLE);

        /* Boot-services data straddling 1 MiB is left reserved whole. */
        descriptor(reclaim_map, 0U, 4U, 0xF0000ULL, 32U, 8U);
        assert(starstruck_memory_map_normalize(
            reclaim_map, DESC_SIZE, DESC_SIZE, 1U, out, 7U, &count) ==
            STARSTRUCK_MEMORY_MAP_OK);
        assert(count == 1U);
        assert(out[0].type == STARSTRUCK_MEMORY_RESERVED);
    }

    {
        /* Firmware may return descriptors out of order: sort, then normalize. */
        uint8_t unsorted[DESC_SIZE * 4U];
        uint8_t copy[DESC_SIZE * 4U];
        struct starstruck_memory_map_entry out[4];
        size_t n = 0U;

        descriptor(unsorted, 0U, 7U, 0x300000ULL, 1U, 8U);
        descriptor(unsorted, 1U, 7U, 0x100000ULL, 1U, 8U);
        descriptor(unsorted, 2U, 2U, 0x200000ULL, 1U, 8U);
        descriptor(unsorted, 3U, 7U, 0x101000ULL, 1U, 8U);
        assert(starstruck_memory_map_normalize(
            unsorted, sizeof(unsorted), DESC_SIZE, 1U, out, 4U, &n) ==
            STARSTRUCK_MEMORY_MAP_ERROR_ORDER);
        assert(starstruck_memory_map_sort(unsorted, sizeof(unsorted), DESC_SIZE) ==
               STARSTRUCK_MEMORY_MAP_OK);
        assert(starstruck_memory_map_normalize(
            unsorted, sizeof(unsorted), DESC_SIZE, 1U, out, 4U, &n) ==
            STARSTRUCK_MEMORY_MAP_OK);
        assert(n == 3U);
        assert(out[0].physical_base == 0x100000ULL && out[0].page_count == 2U);
        assert(out[1].physical_base == 0x200000ULL);
        assert(out[2].physical_base == 0x300000ULL);

        /* Sorting a sorted map changes nothing. */
        memcpy(copy, unsorted, sizeof(copy));
        assert(starstruck_memory_map_sort(unsorted, sizeof(unsorted), DESC_SIZE) ==
               STARSTRUCK_MEMORY_MAP_OK);
        assert(memcmp(copy, unsorted, sizeof(copy)) == 0);

        /* A real overlap is still refused after sorting. */
        descriptor(unsorted, 0U, 7U, 0x101000ULL, 2U, 8U);
        descriptor(unsorted, 1U, 7U, 0x100000ULL, 2U, 8U);
        assert(starstruck_memory_map_sort(unsorted, DESC_SIZE * 2U, DESC_SIZE) ==
               STARSTRUCK_MEMORY_MAP_OK);
        assert(starstruck_memory_map_normalize(
            unsorted, DESC_SIZE * 2U, DESC_SIZE, 1U, out, 4U, &n) ==
            STARSTRUCK_MEMORY_MAP_ERROR_ORDER);

        /* Whole descriptors move, including bytes past the fields we read. */
        descriptor(unsorted, 0U, 7U, 0x200000ULL, 1U, 8U);
        descriptor(unsorted, 1U, 7U, 0x100000ULL, 1U, 8U);
        unsorted[DESC_SIZE - 1U] = 0xAAU;
        unsorted[2U * DESC_SIZE - 1U] = 0xBBU;
        assert(starstruck_memory_map_sort(unsorted, DESC_SIZE * 2U, DESC_SIZE) ==
               STARSTRUCK_MEMORY_MAP_OK);
        assert(unsorted[DESC_SIZE - 1U] == 0xBBU && unsorted[2U * DESC_SIZE - 1U] == 0xAAU);

        /* Bad arguments change nothing. */
        memcpy(copy, unsorted, DESC_SIZE * 2U);
        assert(starstruck_memory_map_sort(NULL, DESC_SIZE, DESC_SIZE) ==
               STARSTRUCK_MEMORY_MAP_ERROR_ARGUMENT);
        assert(starstruck_memory_map_sort(unsorted, 0U, DESC_SIZE) ==
               STARSTRUCK_MEMORY_MAP_ERROR_ARGUMENT);
        assert(starstruck_memory_map_sort(unsorted, DESC_SIZE * 2U, 39U) ==
               STARSTRUCK_MEMORY_MAP_ERROR_ARGUMENT);
        assert(starstruck_memory_map_sort(unsorted, DESC_SIZE * 2U - 1U, DESC_SIZE) ==
               STARSTRUCK_MEMORY_MAP_ERROR_SIZE);
        assert(starstruck_memory_map_sort(unsorted, DESC_SIZE * 257U, DESC_SIZE) ==
               STARSTRUCK_MEMORY_MAP_ERROR_LIMIT);
        assert(memcmp(copy, unsorted, DESC_SIZE * 2U) == 0);
    }

    {
        /* Reverse-ordered maximum-size map sorts fully. */
        static uint8_t big[DESC_SIZE * STARSTRUCK_MEMORY_MAP_MAX_ENTRIES];
        static struct starstruck_memory_map_entry out[STARSTRUCK_MEMORY_MAP_MAX_ENTRIES];
        size_t n = 0U, k;
        for (k = 0U; k < STARSTRUCK_MEMORY_MAP_MAX_ENTRIES; ++k) {
            descriptor(big, k, (k % 2U) ? 7U : 2U,
                       0x100000ULL * (STARSTRUCK_MEMORY_MAP_MAX_ENTRIES - k), 1U, 8U);
        }
        assert(starstruck_memory_map_sort(big, sizeof(big), DESC_SIZE) ==
               STARSTRUCK_MEMORY_MAP_OK);
        assert(starstruck_memory_map_normalize(big, sizeof(big), DESC_SIZE, 1U, out,
               STARSTRUCK_MEMORY_MAP_MAX_ENTRIES, &n) == STARSTRUCK_MEMORY_MAP_OK);
        assert(n == STARSTRUCK_MEMORY_MAP_MAX_ENTRIES);
        for (k = 1U; k < n; ++k) {
            assert(out[k - 1U].physical_base < out[k].physical_base);
        }
    }

    puts("UEFI memory-map normalization tests passed.");
    return 0;
}
