#ifndef STARSTRUCK_X64_ADDRESS_SPACE_H
#define STARSTRUCK_X64_ADDRESS_SPACE_H

#include <stddef.h>
#include <stdint.h>

#include "vmm.h"

#define STARSTRUCK_ADDRESS_SPACE_USER_BASE  0x0000700000000000ULL
#define STARSTRUCK_ADDRESS_SPACE_USER_LIMIT 0x0000800000000000ULL
#define STARSTRUCK_ADDRESS_SPACE_MAX_MAPPINGS 256U
/*
 * Where a program's extra memory goes (memory_grow): a window of 256 pages
 * (1 MiB), 256 MiB into the user range, away from program images and
 * stacks. The per-program limit (program_limits.h) is smaller.
 */
#define STARSTRUCK_ADDRESS_SPACE_HEAP_BASE (STARSTRUCK_ADDRESS_SPACE_USER_BASE + 0x10000000ULL)
#define STARSTRUCK_ADDRESS_SPACE_HEAP_WINDOW_PAGES 256U

/*
 * One record per mapped user page, kept at 16 bytes (it was 32). The user
 * window is exactly 2^32 pages, so the virtual page is stored as a 32-bit
 * index from STARSTRUCK_ADDRESS_SPACE_USER_BASE, and both access sets fit in
 * a byte. Read the address back with
 * starstruck_address_space_mapping_virtual_address().
 */
struct starstruck_address_space_mapping {
    uint64_t physical_address;
    uint32_t virtual_page;
    uint8_t kernel_mapped;
    uint8_t user_mapped;
    uint8_t user_access;
    uint8_t kernel_access;
};

_Static_assert(sizeof(struct starstruck_address_space_mapping) == 16U,
    "address-space mapping records must stay 16 bytes");
_Static_assert((STARSTRUCK_ADDRESS_SPACE_USER_LIMIT -
                STARSTRUCK_ADDRESS_SPACE_USER_BASE) / STARSTRUCK_VMM_PAGE_SIZE -
                   1U <= UINT32_MAX,
    "every user-window page index must fit in 32 bits");

/* Page index of a page-aligned address inside the user window. */
static inline uint32_t starstruck_address_space_user_page_index(
    uint64_t virtual_address)
{
    return (uint32_t)((virtual_address - STARSTRUCK_ADDRESS_SPACE_USER_BASE) /
        STARSTRUCK_VMM_PAGE_SIZE);
}

static inline uint64_t starstruck_address_space_mapping_virtual_address(
    const struct starstruck_address_space_mapping *mapping)
{
    return STARSTRUCK_ADDRESS_SPACE_USER_BASE +
        (uint64_t)mapping->virtual_page * STARSTRUCK_VMM_PAGE_SIZE;
}

struct starstruck_address_space {
    struct starstruck_vmm vmm;
    struct starstruck_vmm *kernel_vmm;
    struct starstruck_pmm *pmm;
    uint64_t allocation_base;
    uint32_t table_pool_page_count;
    uint32_t reference_count;
    uint32_t execution_bindings;
    uint32_t mapping_count;
    uint8_t initialized;
    struct starstruck_address_space_mapping
        mappings[STARSTRUCK_ADDRESS_SPACE_MAX_MAPPINGS];
};

/*
 * Create an isolated lower-half user window with a private CR3 root and
 * page-table pool. The caller must pass a zero-initialized object.
 *
 * Kernel PML4 entries are shared except slots 224..255, reserved for user
 * mappings. Kernel virtual mappings must remain outside that reserved window.
 */
int starstruck_address_space_create(
    struct starstruck_address_space *space,
    struct starstruck_vmm *kernel_vmm,
    struct starstruck_pmm *pmm,
    uint32_t table_pool_page_count);

int starstruck_address_space_validate(
    const struct starstruck_address_space *space);

int starstruck_address_space_retain(struct starstruck_address_space *space);
int starstruck_address_space_release(struct starstruck_address_space *space);

/*
 * Freeze user mapping topology while a prepared process is scheduler-bound.
 * User-memory copies remain available; allocate/unmap/seal/destroy are blocked.
 */
int starstruck_address_space_bind_execution(struct starstruck_address_space *space);
int starstruck_address_space_unbind_execution(struct starstruck_address_space *space);

/*
 * Pin the frame behind one mapped user page so the PMM can never free or
 * reuse it while the pin is held. `access` is the user access the page must
 * still have (for example READ|EXECUTE for code). Pins stack: each pin must
 * be matched by one unpin of the same page. Unmapping, sealing and
 * destroying all refuse pinned pages, so callers must unpin first.
 *
 * Used for pages that live execution state points at (the initial frame's
 * code and stack pages today, other per-process metadata later). Pinning
 * walks the page table once; it is not meant for hot paths.
 */
int starstruck_address_space_pin_user_page(
    struct starstruck_address_space *space,
    uint64_t virtual_address,
    uint32_t access);

/* Drop one pin taken by starstruck_address_space_pin_user_page. */
int starstruck_address_space_unpin_user_page(
    struct starstruck_address_space *space,
    uint64_t virtual_address);

/* Number of pins currently held on the frame behind a mapped user page. */
int starstruck_address_space_user_page_pins(
    const struct starstruck_address_space *space,
    uint64_t virtual_address,
    uint32_t *pins_out);

/*
 * Allocate a zeroed PMM frame, keep a supervisor identity mapping for kernel
 * loading, and add a user RW/NX mapping. The returned physical address is
 * kernel-internal and must never be exposed to user mode.
 */
int starstruck_address_space_allocate_user_page(
    struct starstruck_address_space *space,
    uint64_t virtual_address,
    uint64_t *physical_address_out);

/* Pages mapped in the heap window. */
uint32_t starstruck_address_space_heap_pages(
    const struct starstruck_address_space *space);

/*
 * Add page_count zeroed user RW/NX pages right after the heap window's
 * mapped pages and return the first one's address, or 0 (nothing added).
 * Allowed while a process is bound to execution: it only adds pages in an
 * empty part of the window. Pages go back when the space is destroyed.
 */
uint64_t starstruck_address_space_grow_heap(
    struct starstruck_address_space *space,
    uint32_t page_count);

/* Removes the user mapping and its supervisor identity mapping, then frees the frame. */
int starstruck_address_space_unmap_user_page(
    struct starstruck_address_space *space,
    uint64_t virtual_address);

/*
 * Preflight and remove a set of user pages as one cleanup operation. Every
 * mapping must be present, unpinned, uniquely referenced by this address
 * space, and execution must be unbound before any page is removed.
 */
int starstruck_address_space_unmap_user_pages(
    struct starstruck_address_space *space,
    const uint64_t virtual_addresses[],
    size_t page_count);

/* One-way seal from RW/NX to RO/NX or RX; the writable alias is removed first.
 * A failed transition may leave the page more restrictive, but never W+X. */
int starstruck_address_space_seal_user_page(
    struct starstruck_address_space *space,
    uint64_t virtual_address,
    uint32_t access);

int starstruck_address_space_user_range_accessible(
    struct starstruck_address_space *space,
    uint64_t virtual_address,
    size_t length,
    uint32_t access);

/* Safe copies use pinned frames through supervisor identity mappings, not user VAs. */
int starstruck_address_space_copy_from_user(
    struct starstruck_address_space *space,
    void *kernel_destination,
    uint64_t user_source,
    size_t length);

int starstruck_address_space_copy_to_user(
    struct starstruck_address_space *space,
    uint64_t user_destination,
    const void *kernel_source,
    size_t length);

/*
 * Destroy only after switching away from this CR3. All owned user pages are
 * released first; shared kernel page tables are never freed by this object.
 */
int starstruck_address_space_destroy(struct starstruck_address_space *space);

#endif
