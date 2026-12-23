#include "memory_map.h"

#include <limits.h>

static uint32_t read_u32(const uint8_t *bytes)
{
    return (uint32_t)bytes[0] |
           ((uint32_t)bytes[1] << 8) |
           ((uint32_t)bytes[2] << 16) |
           ((uint32_t)bytes[3] << 24);
}

static uint64_t read_u64(const uint8_t *bytes)
{
    return (uint64_t)read_u32(bytes) |
           ((uint64_t)read_u32(bytes + 4U) << 32);
}

#define STARSTRUCK_UEFI_MEMORY_RUNTIME (1ULL << 63)
#define STARSTRUCK_UEFI_RECLAIM_FLOOR 0x100000ULL

static uint32_t normalize_type(uint32_t uefi_type, uint64_t base,
    uint64_t attributes)
{
    switch (uefi_type) {
    case 3U:  /* EfiBootServicesCode */
    case 4U:  /* EfiBootServicesData */
        /*
         * Dead once ExitBootServices returns. Low memory stays reserved for
         * real-mode users such as a future SMP trampoline, and anything the
         * firmware flags as runtime stays reserved whatever its type.
         */
        if (base >= STARSTRUCK_UEFI_RECLAIM_FLOOR &&
            (attributes & STARSTRUCK_UEFI_MEMORY_RUNTIME) == 0U)
            return STARSTRUCK_MEMORY_BOOTLOADER_RECLAIMABLE;
        return STARSTRUCK_MEMORY_RESERVED;
    case 7U:  /* EfiConventionalMemory */
        return STARSTRUCK_MEMORY_USABLE;
    case 8U:  /* EfiUnusableMemory */
        return STARSTRUCK_MEMORY_BAD;
    case 9U:  /* EfiACPIReclaimMemory */
        return STARSTRUCK_MEMORY_ACPI_RECLAIMABLE;
    case 10U: /* EfiACPIMemoryNVS */
        return STARSTRUCK_MEMORY_ACPI_NVS;
    default:
        /* Loader, runtime, MMIO, and unknown types are reserved. */
        return STARSTRUCK_MEMORY_RESERVED;
    }
}

static void swap_descriptors(uint8_t *a, uint8_t *b, size_t size)
{
    size_t i;
    for (i = 0U; i < size; ++i) {
        uint8_t t = a[i];
        a[i] = b[i];
        b[i] = t;
    }
}

enum starstruck_memory_map_result starstruck_memory_map_sort(
    void *raw_map,
    size_t raw_size,
    size_t descriptor_size)
{
    uint8_t *bytes = (uint8_t *)raw_map;
    size_t count;
    size_t i;

    if (raw_map == NULL || raw_size == 0U ||
        descriptor_size < STARSTRUCK_UEFI_MEMORY_DESCRIPTOR_MIN_SIZE) {
        return STARSTRUCK_MEMORY_MAP_ERROR_ARGUMENT;
    }
    if (raw_size % descriptor_size != 0U) {
        return STARSTRUCK_MEMORY_MAP_ERROR_SIZE;
    }
    count = raw_size / descriptor_size;
    if (count > STARSTRUCK_MEMORY_MAP_MAX_ENTRIES) {
        return STARSTRUCK_MEMORY_MAP_ERROR_LIMIT;
    }
    /* Insertion sort: stable, no extra memory, at most 256 descriptors. */
    for (i = 1U; i < count; ++i) {
        size_t j = i;
        while (j > 0U &&
               read_u64(bytes + (j - 1U) * descriptor_size + 8U) >
                   read_u64(bytes + j * descriptor_size + 8U)) {
            swap_descriptors(bytes + (j - 1U) * descriptor_size,
                             bytes + j * descriptor_size, descriptor_size);
            --j;
        }
    }
    return STARSTRUCK_MEMORY_MAP_OK;
}

enum starstruck_memory_map_result starstruck_memory_map_normalize(
    const void *raw_map,
    size_t raw_size,
    size_t descriptor_size,
    uint32_t descriptor_version,
    struct starstruck_memory_map_entry *output,
    size_t output_capacity,
    size_t *output_count)
{
    const uint8_t *bytes = (const uint8_t *)raw_map;
    size_t descriptor_count;
    size_t i;
    size_t count = 0U;

    if (raw_map == NULL || output == NULL || output_count == NULL ||
        raw_size == 0U || descriptor_size < STARSTRUCK_UEFI_MEMORY_DESCRIPTOR_MIN_SIZE) {
        return STARSTRUCK_MEMORY_MAP_ERROR_ARGUMENT;
    }
    *output_count = 0U;
    if (descriptor_version != STARSTRUCK_UEFI_MEMORY_DESCRIPTOR_VERSION) {
        return STARSTRUCK_MEMORY_MAP_ERROR_VERSION;
    }
    if (raw_size % descriptor_size != 0U) {
        return STARSTRUCK_MEMORY_MAP_ERROR_SIZE;
    }
    descriptor_count = raw_size / descriptor_size;
    if (descriptor_count == 0U || descriptor_count > STARSTRUCK_MEMORY_MAP_MAX_ENTRIES) {
        return STARSTRUCK_MEMORY_MAP_ERROR_LIMIT;
    }

    for (i = 0U; i < descriptor_count; ++i) {
        const uint8_t *descriptor = bytes + (i * descriptor_size);
        uint64_t base = read_u64(descriptor + 8U);
        uint64_t pages = read_u64(descriptor + 24U);
        uint64_t attributes = read_u64(descriptor + 32U);
        uint64_t byte_size;
        uint64_t end;
        uint32_t type = normalize_type(read_u32(descriptor), base, attributes);
        uint32_t normalized_attributes = (uint32_t)(attributes & 0xffffffffULL);

        if (pages == 0U || base % STARSTRUCK_UEFI_PAGE_SIZE != 0U ||
            pages > UINT64_MAX / STARSTRUCK_UEFI_PAGE_SIZE) {
            return STARSTRUCK_MEMORY_MAP_ERROR_RANGE;
        }
        byte_size = pages * STARSTRUCK_UEFI_PAGE_SIZE;
        if (base > UINT64_MAX - byte_size) {
            return STARSTRUCK_MEMORY_MAP_ERROR_RANGE;
        }
        end = base + byte_size;

        if (i > 0U) {
            const struct starstruck_memory_map_entry *previous = &output[count - 1U];
            uint64_t previous_size;
            uint64_t previous_end;

            if (previous->page_count > UINT64_MAX / STARSTRUCK_UEFI_PAGE_SIZE) {
                return STARSTRUCK_MEMORY_MAP_ERROR_RANGE;
            }
            previous_size = previous->page_count * STARSTRUCK_UEFI_PAGE_SIZE;
            if (previous->physical_base > UINT64_MAX - previous_size) {
                return STARSTRUCK_MEMORY_MAP_ERROR_RANGE;
            }
            previous_end = previous->physical_base + previous_size;
            if (base < previous_end) {
                return STARSTRUCK_MEMORY_MAP_ERROR_ORDER;
            }
            if (base == previous_end && previous->type == type &&
                previous->attributes == normalized_attributes) {
                if (previous->page_count > UINT64_MAX - pages) {
                    return STARSTRUCK_MEMORY_MAP_ERROR_RANGE;
                }
                output[count - 1U].page_count += pages;
                continue;
            }
        }

        if (count >= output_capacity) {
            return STARSTRUCK_MEMORY_MAP_ERROR_LIMIT;
        }
        output[count].physical_base = base;
        output[count].page_count = pages;
        output[count].type = type;
        output[count].attributes = normalized_attributes;
        ++count;
        (void)end;
    }

    *output_count = count;
    return STARSTRUCK_MEMORY_MAP_OK;
}
