#ifndef STARSTRUCK_X64_VMM_H
#define STARSTRUCK_X64_VMM_H

#include <stddef.h>
#include <stdint.h>

#include "pmm.h"

#define STARSTRUCK_VMM_PAGE_SIZE 4096ULL
#define STARSTRUCK_VMM_MAX_TABLE_PAGES 64U
#define STARSTRUCK_VMM_LOWER_CANONICAL_LIMIT 0x0000800000000000ULL

struct starstruck_vmm {
    uint64_t *root_table;
    uint64_t root_physical_address;
    uint8_t *table_pool;
    uint64_t table_pool_physical_address;
    uint32_t table_pool_page_count;
    uint32_t table_pool_pages_used;
};

int starstruck_vmm_init(
    struct starstruck_vmm *vmm,
    uint64_t root_physical_address,
    uint64_t *root_table_identity_pointer,
    uint64_t table_pool_physical_address,
    void *table_pool_identity_pointer,
    uint32_t table_pool_page_count);

/* Maps only a page currently owned by the PMM; the mapping is identity RW/NX. */
int starstruck_vmm_map_allocated_page(
    struct starstruck_vmm *vmm,
    const struct starstruck_pmm *pmm,
    uint64_t physical_address);

/* Removes only the identity mapping created by this interface. */
int starstruck_vmm_unmap_allocated_page(
    struct starstruck_vmm *vmm,
    const struct starstruck_pmm *pmm,
    uint64_t physical_address);

int starstruck_vmm_alloc_zeroed_page(
    struct starstruck_vmm *vmm,
    struct starstruck_pmm *pmm,
    uint64_t *physical_address_out);

int starstruck_vmm_free_page(
    struct starstruck_vmm *vmm,
    struct starstruck_pmm *pmm,
    uint64_t physical_address);

#endif
