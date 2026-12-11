#ifndef STARSTRUCK_X64_HEAP_MEMORY_H
#define STARSTRUCK_X64_HEAP_MEMORY_H

#include <stddef.h>
#include <stdint.h>

#include "heap.h"
#include "pmm.h"
#include "virtual_range.h"
#include "vmm.h"

#define STARSTRUCK_HEAP_MEMORY_MAX_PAGES 64U
#define STARSTRUCK_HEAP_MEMORY_PAGE_SIZE 4096ULL

struct starstruck_heap_memory {
    struct starstruck_heap heap;
    uint64_t physical_pages[STARSTRUCK_HEAP_MEMORY_MAX_PAGES];
    uint8_t allocated[STARSTRUCK_HEAP_MEMORY_MAX_PAGES];
    uint8_t mapped[STARSTRUCK_HEAP_MEMORY_MAX_PAGES];
    uint64_t virtual_base;
    uint64_t page_count;
    size_t arena_bytes;
    int range_reserved;
    int heap_ready;
};

/* Converts an arena byte size to a bounded, page-rounded backing requirement. */
int starstruck_heap_memory_page_count(size_t arena_bytes, uint64_t *page_count_out);

/*
 * Reserves virtual space, allocates PMM frames, maps and zeroes each page,
 * then initializes the heap. On failure, transactional cleanup is attempted.
 * If cleanup itself fails, the object retains ownership metadata for retry.
 */
int starstruck_heap_memory_init(
    struct starstruck_heap_memory *memory,
    struct starstruck_vrange_allocator *ranges,
    struct starstruck_vmm *vmm,
    struct starstruck_pmm *pmm,
    size_t arena_bytes);

/* Releases the arena only when no heap allocations remain. Safe to retry. */
int starstruck_heap_memory_destroy(
    struct starstruck_heap_memory *memory,
    struct starstruck_vrange_allocator *ranges,
    struct starstruck_vmm *vmm,
    struct starstruck_pmm *pmm);

int starstruck_heap_memory_validate(
    const struct starstruck_heap_memory *memory,
    const struct starstruck_vrange_allocator *ranges,
    const struct starstruck_pmm *pmm);

#endif
