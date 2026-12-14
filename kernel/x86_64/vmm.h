#ifndef STARSTRUCK_X64_VMM_H
#define STARSTRUCK_X64_VMM_H

#include <stddef.h>
#include <stdint.h>

#include "pmm.h"

#define STARSTRUCK_VMM_PAGE_SIZE 4096ULL
#define STARSTRUCK_VMM_MAX_USER_PIN_PAGES 256U
#define STARSTRUCK_VMM_MAX_USER_COPY_BYTES (64U * 1024U)
#define STARSTRUCK_VMM_MAX_TABLE_PAGES 64U
#define STARSTRUCK_VMM_LOWER_CANONICAL_LIMIT 0x0000800000000000ULL
#define STARSTRUCK_VMM_TEST_VIRTUAL_ADDRESS 0x0000400000000000ULL
/* Virtual window reserved for device register mappings. */
#define STARSTRUCK_VMM_MMIO_WINDOW_BASE 0x0000500000000000ULL

#define STARSTRUCK_VMM_USER_ACCESS_READ    0x01U
#define STARSTRUCK_VMM_USER_ACCESS_WRITE   0x02U
#define STARSTRUCK_VMM_USER_ACCESS_EXECUTE 0x04U

struct starstruck_vmm {
    volatile uint32_t mapping_lock;
    uint64_t *root_table;
    uint64_t root_physical_address;
    uint8_t *table_pool;
    uint64_t table_pool_physical_address;
    uint32_t table_pool_page_count;
    uint32_t table_pool_pages_used;
};

/* Validate root, table-pool bounds, and identity pointers. */
int starstruck_vmm_validate(const struct starstruck_vmm *vmm);

int starstruck_vmm_init(
    struct starstruck_vmm *vmm,
    uint64_t root_physical_address,
    uint64_t *root_table_identity_pointer,
    uint64_t table_pool_physical_address,
    void *table_pool_identity_pointer,
    uint32_t table_pool_page_count);

/* Maps a PMM-owned physical page at a lower-half virtual address as supervisor RW/NX. */
int starstruck_vmm_map_page(
    struct starstruck_vmm *vmm,
    struct starstruck_pmm *pmm,
    uint64_t physical_address,
    uint64_t virtual_address);

/* Removes a supervisor RW/NX or RO/NX mapping installed by this VMM. */
int starstruck_vmm_unmap_page(
    struct starstruck_vmm *vmm,
    struct starstruck_pmm *pmm,
    uint64_t physical_address,
    uint64_t virtual_address);

/*
 * Maps one page of device registers (MMIO) at a lower-half virtual address as
 * supervisor RW/NX with caching disabled (PCD|PWT). The physical page must not
 * lie inside any PMM-managed RAM range, so RAM can never be mapped uncached
 * through this call. The mapping holds no PMM reference.
 */
int starstruck_vmm_map_mmio_page(
    struct starstruck_vmm *vmm,
    const struct starstruck_pmm *pmm,
    uint64_t physical_address,
    uint64_t virtual_address);

/* Removes only a mapping installed by starstruck_vmm_map_mmio_page. */
int starstruck_vmm_unmap_mmio_page(
    struct starstruck_vmm *vmm,
    uint64_t physical_address,
    uint64_t virtual_address);

/* Changes an existing supervisor NX mapping between RW/NX and RO/NX. */
/* Use the address-space sealing API for user-frame aliases to preserve W^X. */
int starstruck_vmm_protect_page(
    struct starstruck_vmm *vmm,
    struct starstruck_pmm *pmm,
    uint64_t physical_address,
    uint64_t virtual_address,
    uint32_t access);

/* Maps a PMM-owned page for ring-3 access as user RW/NX. */
int starstruck_vmm_map_user_page(
    struct starstruck_vmm *vmm,
    struct starstruck_pmm *pmm,
    uint64_t physical_address,
    uint64_t virtual_address);

/* Removes an owned user RW/NX, RO/NX, or RX mapping. */
int starstruck_vmm_unmap_user_page(
    struct starstruck_vmm *vmm,
    struct starstruck_pmm *pmm,
    uint64_t physical_address,
    uint64_t virtual_address);

/* Changes an existing user page to RO/NX, RW/NX, or RX; W+X is rejected. */
int starstruck_vmm_protect_user_page(
    struct starstruck_vmm *vmm,
    struct starstruck_pmm *pmm,
    uint64_t physical_address,
    uint64_t virtual_address,
    uint32_t access);

/*
 * Checks every page in a user range against the active VMM page-table tree.
 * This verifies present/user/write/NX permission bits only. It does not pin
 * pages, prevent concurrent unmapping, or make a later dereference race-free.
 */
int starstruck_vmm_user_range_accessible(
    struct starstruck_vmm *vmm,
    uint64_t virtual_address,
    size_t length,
    uint32_t access);

/*
 * Pins every physical frame backing a user range. The VMM lock protects
 * validation and pin acquisition; the returned physical frames remain pinned
 * after the lock is released, but their virtual mappings may later be removed.
 */
int starstruck_vmm_pin_user_range(
    struct starstruck_vmm *vmm,
    struct starstruck_pmm *pmm,
    uint64_t virtual_address,
    size_t length,
    uint32_t access,
    uint64_t *physical_pages_out,
    size_t physical_page_capacity,
    size_t *pinned_count_out);

int starstruck_vmm_unpin_user_range(
    struct starstruck_pmm *pmm,
    const uint64_t *physical_pages,
    size_t physical_page_count);

/* Copies hold the VMM mapping lock across validation, pinning, and copying. */
int starstruck_vmm_copy_from_user(
    struct starstruck_vmm *vmm,
    struct starstruck_pmm *pmm,
    void *kernel_destination,
    uint64_t user_source,
    size_t length,
    uint64_t *pinned_pages,
    size_t pinned_page_capacity);

int starstruck_vmm_copy_to_user(
    struct starstruck_vmm *vmm,
    struct starstruck_pmm *pmm,
    uint64_t user_destination,
    const void *kernel_source,
    size_t length,
    uint64_t *pinned_pages,
    size_t pinned_page_capacity);

/* Compatibility helpers for identity mappings. */
int starstruck_vmm_map_allocated_page(
    struct starstruck_vmm *vmm,
    struct starstruck_pmm *pmm,
    uint64_t physical_address);

/* Removes only the identity mapping created by this interface. */
int starstruck_vmm_unmap_allocated_page(
    struct starstruck_vmm *vmm,
    struct starstruck_pmm *pmm,
    uint64_t physical_address);

int starstruck_vmm_alloc_zeroed_page_at(
    struct starstruck_vmm *vmm,
    struct starstruck_pmm *pmm,
    uint64_t virtual_address,
    uint64_t *physical_address_out);

int starstruck_vmm_free_page_at(
    struct starstruck_vmm *vmm,
    struct starstruck_pmm *pmm,
    uint64_t physical_address,
    uint64_t virtual_address);

int starstruck_vmm_alloc_zeroed_page(
    struct starstruck_vmm *vmm,
    struct starstruck_pmm *pmm,
    uint64_t *physical_address_out);

int starstruck_vmm_free_page(
    struct starstruck_vmm *vmm,
    struct starstruck_pmm *pmm,
    uint64_t physical_address);

#endif
