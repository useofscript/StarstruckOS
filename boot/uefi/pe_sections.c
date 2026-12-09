#include "pe_sections.h"

#define PE_DOS_MAGIC 0x5a4dU
#define PE_SIGNATURE 0x00004550U
#define PE_MACHINE_AMD64 0x8664U
#define PE_OPTIONAL_MAGIC_PE32_PLUS 0x020bU
#define PE_SECTION_EXECUTE 0x20000000U
#define PE_SECTION_READ 0x40000000U
#define PE_SECTION_WRITE 0x80000000U
#define PE_COFF_HEADER_SIZE 20U
#define PE_SECTION_HEADER_SIZE 40U
#define PE_MAX_OPTIONAL_HEADER_SIZE 4096U

static uint16_t read_u16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t read_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
        ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int range_inside(size_t offset, size_t size, size_t limit)
{
    return offset <= limit && size <= limit - offset;
}

static int power_of_two(uint32_t value)
{
    return value != 0U && (value & (value - 1U)) == 0U;
}

static uint64_t align_down(uint64_t value)
{
    return value & ~(STARSTRUCK_PE_PAGE_SIZE - 1U);
}

static int align_up(uint64_t value, uint64_t *result)
{
    if (value > UINT64_MAX - (STARSTRUCK_PE_PAGE_SIZE - 1U)) return 0;
    *result = (value + STARSTRUCK_PE_PAGE_SIZE - 1U) &
        ~(STARSTRUCK_PE_PAGE_SIZE - 1U);
    return 1;
}

static void sort_ranges(struct starstruck_x64_map_range *ranges, size_t count)
{
    size_t i;
    for (i = 1U; i < count; ++i) {
        struct starstruck_x64_map_range current = ranges[i];
        size_t j = i;
        while (j > 0U && ranges[j - 1U].physical_base > current.physical_base) {
            ranges[j] = ranges[j - 1U];
            --j;
        }
        ranges[j] = current;
    }
}

enum starstruck_pe_sections_status starstruck_pe_sections_parse(
    const void *loaded_image,
    size_t loaded_image_size,
    uint64_t physical_image_base,
    struct starstruck_x64_map_range *ranges,
    size_t range_capacity,
    size_t *range_count)
{
    const uint8_t *bytes = (const uint8_t *)loaded_image;
    uint32_t pe_offset, section_alignment, size_of_image;
    uint16_t section_count, optional_size;
    size_t optional_offset, section_table, i, count = 0U;

    if (loaded_image == NULL || ranges == NULL || range_count == NULL ||
        loaded_image_size < 64U || physical_image_base == 0U ||
        (physical_image_base & (STARSTRUCK_PE_PAGE_SIZE - 1U)) != 0U) {
        return STARSTRUCK_PE_SECTIONS_ARGUMENT;
    }
    *range_count = 0U;
    if (read_u16(bytes) != PE_DOS_MAGIC) return STARSTRUCK_PE_SECTIONS_FORMAT;
    pe_offset = read_u32(bytes + 0x3cU);
    if (!range_inside((size_t)pe_offset, 4U + PE_COFF_HEADER_SIZE, loaded_image_size) ||
        read_u32(bytes + pe_offset) != PE_SIGNATURE) {
        return STARSTRUCK_PE_SECTIONS_FORMAT;
    }
    if (read_u16(bytes + pe_offset + 4U) != PE_MACHINE_AMD64) {
        return STARSTRUCK_PE_SECTIONS_FORMAT;
    }
    section_count = read_u16(bytes + pe_offset + 6U);
    optional_size = read_u16(bytes + pe_offset + 20U);
    if (section_count == 0U || section_count > STARSTRUCK_PE_MAX_SECTIONS ||
        optional_size < 64U || optional_size > PE_MAX_OPTIONAL_HEADER_SIZE) {
        return STARSTRUCK_PE_SECTIONS_LIMIT;
    }

    optional_offset = (size_t)pe_offset + 4U + PE_COFF_HEADER_SIZE;
    if (!range_inside(optional_offset, optional_size, loaded_image_size) ||
        read_u16(bytes + optional_offset) != PE_OPTIONAL_MAGIC_PE32_PLUS) {
        return STARSTRUCK_PE_SECTIONS_FORMAT;
    }
    section_alignment = read_u32(bytes + optional_offset + 32U);
    size_of_image = read_u32(bytes + optional_offset + 56U);
    if (!power_of_two(section_alignment) || size_of_image == 0U ||
        (uint64_t)size_of_image > loaded_image_size ||
        (uint64_t)physical_image_base > UINT64_MAX - loaded_image_size) {
        return STARSTRUCK_PE_SECTIONS_RANGE;
    }
    section_table = optional_offset + optional_size;
    if (!range_inside(section_table,
            (size_t)section_count * PE_SECTION_HEADER_SIZE, loaded_image_size)) {
        return STARSTRUCK_PE_SECTIONS_RANGE;
    }

    for (i = 0U; i < section_count; ++i) {
        const uint8_t *section = bytes + section_table + i * PE_SECTION_HEADER_SIZE;
        uint32_t virtual_size = read_u32(section + 8U);
        uint32_t virtual_address = read_u32(section + 12U);
        uint32_t raw_size = read_u32(section + 16U);
        uint32_t characteristics = read_u32(section + 36U);
        uint64_t extent = virtual_size > raw_size ? virtual_size : raw_size;
        uint64_t section_end, page_start, page_end, physical_start;
        uint32_t flags = STARSTRUCK_X64_MAP_READ;

        if (extent == 0U) continue;
        if ((virtual_address % section_alignment) != 0U ||
            virtual_address >= size_of_image ||
            extent > (uint64_t)size_of_image - virtual_address) {
            return STARSTRUCK_PE_SECTIONS_RANGE;
        }
        section_end = (uint64_t)virtual_address + extent;
        page_start = align_down(virtual_address);
        if (!align_up(section_end, &page_end) || page_end > loaded_image_size ||
            physical_image_base > UINT64_MAX - page_start) {
            return STARSTRUCK_PE_SECTIONS_RANGE;
        }
        physical_start = physical_image_base + page_start;
        if ((characteristics & PE_SECTION_WRITE) != 0U) flags |= STARSTRUCK_X64_MAP_WRITE;
        if ((characteristics & PE_SECTION_EXECUTE) != 0U) flags |= STARSTRUCK_X64_MAP_EXEC;
        if ((flags & (STARSTRUCK_X64_MAP_WRITE | STARSTRUCK_X64_MAP_EXEC)) ==
            (STARSTRUCK_X64_MAP_WRITE | STARSTRUCK_X64_MAP_EXEC)) {
            return STARSTRUCK_PE_SECTIONS_PERMISSIONS;
        }
        if (count >= range_capacity) return STARSTRUCK_PE_SECTIONS_LIMIT;
        ranges[count].physical_base = physical_start;
        ranges[count].byte_size = page_end - page_start;
        ranges[count].flags = flags;
        ++count;
    }

    sort_ranges(ranges, count);
    {
        size_t out = 0U;
        for (i = 0U; i < count; ++i) {
            uint64_t previous_end;
            if (out == 0U) {
                ranges[out++] = ranges[i];
                continue;
            }
            previous_end = ranges[out - 1U].physical_base + ranges[out - 1U].byte_size;
            if (ranges[i].physical_base < previous_end) {
                uint64_t current_end = ranges[i].physical_base + ranges[i].byte_size;
                uint32_t combined = ranges[out - 1U].flags | ranges[i].flags;
                if ((combined & (STARSTRUCK_X64_MAP_WRITE | STARSTRUCK_X64_MAP_EXEC)) ==
                    (STARSTRUCK_X64_MAP_WRITE | STARSTRUCK_X64_MAP_EXEC)) {
                    return STARSTRUCK_PE_SECTIONS_PERMISSIONS;
                }
                if (current_end > previous_end) {
                    ranges[out - 1U].byte_size = current_end - ranges[out - 1U].physical_base;
                }
                ranges[out - 1U].flags = combined;
            } else {
                ranges[out++] = ranges[i];
            }
        }
        count = out;
    }
    *range_count = count;
    return STARSTRUCK_PE_SECTIONS_OK;
}
