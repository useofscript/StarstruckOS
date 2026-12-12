#include <stddef.h>

#include "boot_page_tables.h"

#define BOOT_PT_PAGE_SIZE 4096ULL
#define BOOT_PT_CANONICAL_LIMIT 0x0000800000000000ULL
#define PTE_PRESENT 0x001ULL
#define PTE_WRITE   0x002ULL
#define PTE_USER    0x004ULL
#define PTE_HUGE    0x080ULL
#define PTE_NX      (1ULL << 63)
#define PTE_ADDRESS 0x000ffffffffff000ULL

static int valid_table_address(uint64_t address)
{
    return address >= BOOT_PT_PAGE_SIZE &&
        address < BOOT_PT_CANONICAL_LIMIT &&
        (address & (BOOT_PT_PAGE_SIZE - 1U)) == 0U;
}

static int page_identity_nx(
    const uint64_t *root,
    uint64_t address,
    int require_write)
{
    const uint64_t required = PTE_PRESENT |
        (require_write != 0 ? PTE_WRITE : 0U);
    const uint64_t indexes[4] = {
        (address >> 39) & 0x1FFU,
        (address >> 30) & 0x1FFU,
        (address >> 21) & 0x1FFU,
        (address >> 12) & 0x1FFU
    };
    const uint64_t *table = root;
    uint64_t entry;
    unsigned int level;

    for (level = 0U; level < 4U; ++level) {
        entry = table[indexes[level]];
        if ((entry & required) != required || (entry & PTE_USER) != 0U)
            return 0;
        if (level == 3U) {
            return (entry & PTE_NX) != 0U &&
                (entry & PTE_ADDRESS) == address;
        }
        if ((entry & PTE_HUGE) != 0U)
            return 0;
        {
            uint64_t child = entry & PTE_ADDRESS;
            if (!valid_table_address(child))
                return 0;
            table = (const uint64_t *)(uintptr_t)child;
        }
    }
    return 0;
}

static int identity_range_nx(
    const uint64_t *root_table,
    uint64_t physical_base,
    uint64_t byte_size,
    int require_write)
{
    uint64_t end, address;

    if (root_table == NULL ||
        (uint64_t)(uintptr_t)root_table >= BOOT_PT_CANONICAL_LIMIT ||
        ((uintptr_t)root_table & (BOOT_PT_PAGE_SIZE - 1U)) != 0U ||
        physical_base < BOOT_PT_PAGE_SIZE ||
        (physical_base & (BOOT_PT_PAGE_SIZE - 1U)) != 0U ||
        byte_size == 0U ||
        (byte_size & (BOOT_PT_PAGE_SIZE - 1U)) != 0U ||
        physical_base >= BOOT_PT_CANONICAL_LIMIT ||
        byte_size > UINT64_MAX - physical_base)
        return 0;
    end = physical_base + byte_size;
    if (end > BOOT_PT_CANONICAL_LIMIT)
        return 0;

    for (address = physical_base; address < end;
         address += BOOT_PT_PAGE_SIZE) {
        if (!page_identity_nx(root_table, address, require_write))
            return 0;
    }
    return 1;
}

int starstruck_x64_identity_range_rw_nx(
    const uint64_t *root_table,
    uint64_t physical_base,
    uint64_t byte_size)
{
    return identity_range_nx(root_table, physical_base, byte_size, 1);
}

int starstruck_x64_identity_range_readable_nx(
    const uint64_t *root_table,
    uint64_t physical_base,
    uint64_t byte_size)
{
    return identity_range_nx(root_table, physical_base, byte_size, 0);
}
