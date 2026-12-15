#ifndef STARSTRUCK_X64_PMM_H
#define STARSTRUCK_X64_PMM_H

#include <stddef.h>
#include <stdint.h>

#include "boot_info.h"

#define STARSTRUCK_PMM_PAGE_SIZE 4096ULL
#define STARSTRUCK_PMM_MAX_RANGES 512U
#define STARSTRUCK_PMM_MAX_MAP_ENTRIES 512U
#define STARSTRUCK_PMM_MAX_RESERVATIONS 16U
/* Reclaimed boot-services memory below this address is never managed. */
#define STARSTRUCK_PMM_RECLAIM_FLOOR 0x100000ULL

struct starstruck_pmm_range {
    uint64_t physical_base;
    uint64_t page_count;
};

struct starstruck_pmm_reservation {
    uint64_t physical_base;
    uint64_t byte_size;
};

/*
 * One record per managed frame. 16-bit counters keep the table at
 * 4 bytes per 4 KiB frame (about 0.1% of RAM). Acquire and pin refuse
 * to go past STARSTRUCK_PMM_FRAME_COUNTER_MAX rather than wrap.
 */
#define STARSTRUCK_PMM_FRAME_COUNTER_MAX UINT16_MAX

struct starstruck_pmm_frame_metadata {
    uint16_t mapping_references;
    uint16_t transient_pins;
};

_Static_assert(sizeof(struct starstruck_pmm_frame_metadata) ==
                   STARSTRUCK_BOOT_FRAME_METADATA_RECORD_SIZE,
               "frame metadata record must match the boot-info ABI");

/*
 * Fixed-capacity early physical-page allocator.
 * Returned values are physical addresses, not automatically mapped pointers.
 */
struct starstruck_pmm {
    struct starstruck_pmm_range free_ranges[STARSTRUCK_PMM_MAX_RANGES];
    struct starstruck_pmm_range managed_ranges[STARSTRUCK_PMM_MAX_RANGES];
    struct starstruck_pmm_range allocated_ranges[STARSTRUCK_PMM_MAX_RANGES];
    size_t free_range_count;
    size_t managed_range_count;
    size_t allocated_range_count;
    uint64_t free_pages;
    uint64_t managed_pages;
    uint64_t allocated_pages;
    struct starstruck_pmm_frame_metadata *frame_metadata;
    uint64_t frame_metadata_capacity;
};

/*
 * The part of a memory-map entry the allocator manages: all of a USABLE
 * entry, or the part of a BOOTLOADER_RECLAIMABLE entry at or above
 * STARSTRUCK_PMM_RECLAIM_FLOOR. Returns 0 when the entry adds no pages.
 */
int starstruck_pmm_entry_allocatable_range(
    const struct starstruck_memory_map_entry *entry,
    uint64_t *start_out,
    uint64_t *end_out);

int starstruck_pmm_init(
    struct starstruck_pmm *pmm,
    const struct starstruck_memory_map_entry *entries,
    size_t entry_count,
    const struct starstruck_pmm_reservation *reservations,
    size_t reservation_count);

int starstruck_pmm_init_with_metadata(
    struct starstruck_pmm *pmm,
    const struct starstruck_memory_map_entry *entries,
    size_t entry_count,
    const struct starstruck_pmm_reservation *reservations,
    size_t reservation_count,
    struct starstruck_pmm_frame_metadata *frame_metadata,
    uint64_t frame_metadata_capacity);

int starstruck_pmm_frame_metadata_index(
    const struct starstruck_pmm *pmm,
    uint64_t physical_address,
    uint64_t *index_out);

int starstruck_pmm_frame_metadata_get(
    const struct starstruck_pmm *pmm,
    uint64_t physical_address,
    uint32_t *mapping_references_out,
    uint32_t *transient_pins_out);

int starstruck_pmm_mapping_reference_acquire(
    struct starstruck_pmm *pmm,
    uint64_t physical_address);
int starstruck_pmm_mapping_reference_release(
    struct starstruck_pmm *pmm,
    uint64_t physical_address);
int starstruck_pmm_frame_pin(
    struct starstruck_pmm *pmm,
    uint64_t physical_address);
int starstruck_pmm_frame_unpin(
    struct starstruck_pmm *pmm,
    uint64_t physical_address);

int starstruck_pmm_validate(const struct starstruck_pmm *pmm);

int starstruck_pmm_page_is_allocated(
    const struct starstruck_pmm *pmm,
    uint64_t physical_address);

int starstruck_pmm_alloc_page(
    struct starstruck_pmm *pmm,
    uint64_t *physical_address_out);

/* Allocate a physically contiguous run of page_count frames. */
int starstruck_pmm_alloc_contiguous(
    struct starstruck_pmm *pmm,
    uint64_t page_count,
    uint64_t *physical_base_out);

/* Return an exact contiguous run to the free ledger after all references clear. */
int starstruck_pmm_free_contiguous(
    struct starstruck_pmm *pmm,
    uint64_t physical_base,
    uint64_t page_count);

int starstruck_pmm_free_page(
    struct starstruck_pmm *pmm,
    uint64_t physical_address);

#endif
