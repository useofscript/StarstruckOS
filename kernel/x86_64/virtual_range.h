#ifndef STARSTRUCK_X64_VIRTUAL_RANGE_H
#define STARSTRUCK_X64_VIRTUAL_RANGE_H

#include <stddef.h>
#include <stdint.h>

#define STARSTRUCK_VRANGE_PAGE_SIZE 4096ULL
#define STARSTRUCK_VRANGE_MAX_RANGES 128U
#define STARSTRUCK_VRANGE_MAX_ALLOCATIONS 256U
#define STARSTRUCK_VRANGE_LOWER_LIMIT 0x0000800000000000ULL

struct starstruck_vrange {
    uint64_t virtual_base;
    uint64_t page_count;
};

/* Fixed-capacity lower-half virtual-address extent allocator. */
struct starstruck_vrange_allocator {
    struct starstruck_vrange free_ranges[STARSTRUCK_VRANGE_MAX_RANGES];
    struct starstruck_vrange allocated_ranges[STARSTRUCK_VRANGE_MAX_ALLOCATIONS];
    size_t free_range_count;
    size_t allocated_range_count;
    uint64_t managed_base;
    uint64_t managed_pages;
    uint64_t free_pages;
    uint64_t allocated_pages;
};

int starstruck_vrange_init(
    struct starstruck_vrange_allocator *allocator,
    uint64_t virtual_base,
    uint64_t byte_size);

int starstruck_vrange_alloc(
    struct starstruck_vrange_allocator *allocator,
    uint64_t page_count,
    uint64_t *virtual_base_out);

int starstruck_vrange_free(
    struct starstruck_vrange_allocator *allocator,
    uint64_t virtual_base,
    uint64_t page_count);

int starstruck_vrange_validate(
    const struct starstruck_vrange_allocator *allocator);

#endif
