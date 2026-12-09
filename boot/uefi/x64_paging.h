#ifndef STARSTRUCK_X64_PAGING_H
#define STARSTRUCK_X64_PAGING_H

#include <stddef.h>
#include <stdint.h>

#define STARSTRUCK_X64_PAGING_PAGE_SIZE 4096ULL
#define STARSTRUCK_X64_PAGING_ENTRIES 512U
#define STARSTRUCK_X64_PAGING_MAX_POOL_PAGES 4096U
#define STARSTRUCK_X64_PAGING_LOWER_CANONICAL_LIMIT 0x0000800000000000ULL

#define STARSTRUCK_X64_MAP_READ  (1U << 0)
#define STARSTRUCK_X64_MAP_WRITE (1U << 1)
#define STARSTRUCK_X64_MAP_EXEC  (1U << 2)

struct starstruck_x64_map_range {
    uint64_t physical_base;
    uint64_t byte_size;
    uint32_t flags;
};

struct starstruck_x64_paging_result {
    uint64_t root_physical_address;
    uint32_t pages_used;
    uint32_t pages_available;
};

enum starstruck_x64_paging_status {
    STARSTRUCK_X64_PAGING_OK = 0,
    STARSTRUCK_X64_PAGING_ARGUMENT = 1,
    STARSTRUCK_X64_PAGING_ALIGNMENT = 2,
    STARSTRUCK_X64_PAGING_RANGE = 3,
    STARSTRUCK_X64_PAGING_FLAGS = 4,
    STARSTRUCK_X64_PAGING_OVERLAP = 5,
    STARSTRUCK_X64_PAGING_NO_MEMORY = 6,
    STARSTRUCK_X64_PAGING_COLLISION = 7
};

/*
 * Build four-level x86-64 identity mappings with 4 KiB leaves.
 *
 * The caller supplies a page-aligned, writable, physically contiguous table
 * pool. table_memory is its writable CPU mapping and table_physical_base is
 * the physical address encoded into page-table entries. The pool must itself
 * be identity-addressable under the current lower-half mapping policy.
 *
 * Each requested range must be page-aligned, readable, non-overlapping, and
 * below the lower canonical-address limit. Writable+executable mappings are
 * rejected. Non-executable leaves receive the x86-64 NX bit; the caller must
 * enable EFER.NXE before activating the tables.
 *
 * The builder is allocation-free. It does not change CR3, alter EFER, map the
 * guard page, call ExitBootServices, or transfer control. Callers must include
 * every required code/data/stack range explicitly and omit guard-page ranges.
 */
enum starstruck_x64_paging_status starstruck_x64_paging_build(
    void *table_memory,
    uint64_t table_physical_base,
    uint32_t table_page_count,
    const struct starstruck_x64_map_range *ranges,
    size_t range_count,
    struct starstruck_x64_paging_result *result);

#endif
