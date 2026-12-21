#ifndef STARSTRUCK_X64_LIVE_WIPE_H
#define STARSTRUCK_X64_LIVE_WIPE_H

/*
 * Live mode RAM wipe (docs/architecture/live-image.md, stage L4).
 *
 * Before a live session powers off or restarts, the kernel switches to its
 * own small page tables that identity-map all RAM, moves onto its own stack
 * page, and writes zeros over every byte of RAM it can reach that may hold
 * the person's data: all usable and reclaimed RAM (free or in use), the
 * framebuffer, the kernel's own writable data, the frame metadata and the
 * bootstrap stack. Firmware-owned memory, the kernel's code and read-only
 * data, and the wipe's own page tables and stack page are left alone.
 *
 * This file only plans: which ranges to zero, and the page tables. It is
 * host-tested (kernel/tests/x64_live_wipe_test.c); kernel.c does the switch.
 */

#include <stddef.h>
#include <stdint.h>

#include "boot_info.h"

#define STARSTRUCK_LIVE_WIPE_PAGE_SIZE 4096ULL
#define STARSTRUCK_LIVE_WIPE_GIB (1ULL << 30)
/* One page-directory-pointer table: the wipe reaches the first 512 GiB. */
#define STARSTRUCK_LIVE_WIPE_MAX_LIMIT (512ULL * STARSTRUCK_LIVE_WIPE_GIB)
#define STARSTRUCK_LIVE_WIPE_MAX_EXTRA 4U
#define STARSTRUCK_LIVE_WIPE_MAX_KEEP 4U
/* PML4 + PDPT + one page directory per GiB without 1 GiB pages. */
#define STARSTRUCK_LIVE_WIPE_MAX_TABLE_PAGES (2U + 512U)

struct starstruck_live_wipe_range {
    uint64_t base;
    uint64_t size;
};

struct starstruck_live_wipe_plan {
    /* Boot memory map: USABLE, BOOTLOADER_RECLAIMABLE and FRAMEBUFFER
     * entries are zeroed; every other type is left alone. */
    const struct starstruck_memory_map_entry *map;
    uint32_t map_count;
    uint32_t extra_count;
    uint32_t keep_count;
    uint32_t reserved0;
    /* More ranges to zero (kernel writable data, frame metadata, ...). */
    struct starstruck_live_wipe_range extra[STARSTRUCK_LIVE_WIPE_MAX_EXTRA];
    /* Ranges never zeroed, even inside a zeroed range. */
    struct starstruck_live_wipe_range keep[STARSTRUCK_LIVE_WIPE_MAX_KEEP];
    /* Nothing at or above this address is zeroed (not identity-mapped). */
    uint64_t limit;
};

struct starstruck_live_wipe_cursor {
    uint32_t source;  /* map entries first, then extra ranges */
    uint32_t reserved0;
    uint64_t position;
};

/*
 * Next range to zero, in order, with keep ranges cut out and everything
 * clipped to plan->limit. Returns 1 and fills *out, or 0 when done (also for
 * bad arguments). Start with a zeroed cursor. Ranges can repeat if the map or
 * extras overlap; zeroing twice is harmless.
 */
int starstruck_live_wipe_next(
    const struct starstruck_live_wipe_plan *plan,
    struct starstruck_live_wipe_cursor *cursor,
    struct starstruck_live_wipe_range *out);

/*
 * Highest end address the wipe must reach: the end of every zeroed map
 * entry and extra range, and of every keep range (the wipe runs from them),
 * rounded up to whole GiB and capped at STARSTRUCK_LIVE_WIPE_MAX_LIMIT.
 * Returns 0 on bad arguments.
 */
uint64_t starstruck_live_wipe_limit(const struct starstruck_live_wipe_plan *plan);

/* Page-table pages needed to identity-map [0, limit). 0 for a bad limit. */
uint32_t starstruck_live_wipe_table_pages(uint64_t limit, int huge_1g);

/*
 * Fills pages (accessible at tables, physical address tables_physical,
 * page-aligned, table_pages long) with page tables that identity-map
 * [0, limit) read-write with 1 GiB pages (huge_1g) or 2 MiB pages.
 * Page 0 is the PML4 (the new CR3). Returns 1 on success.
 */
int starstruck_live_wipe_build_tables(
    uint64_t *tables,
    uint64_t tables_physical,
    uint32_t table_pages,
    uint64_t limit,
    int huge_1g);

#endif
