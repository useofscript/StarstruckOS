#include "vmm.h"

#define PTE_PRESENT 0x001ULL
#define PTE_WRITE   0x002ULL
#define PTE_USER    0x004ULL
#define PTE_PWT     0x008ULL
#define PTE_PCD     0x010ULL
#define PTE_HUGE    0x080ULL
#define PTE_ACCESSED 0x020ULL
#define PTE_DIRTY    0x040ULL
#define PTE_NX      (1ULL << 63)
#define PTE_ADDRESS 0x000ffffffffff000ULL

static void zero_bytes(volatile uint8_t *bytes, size_t size)
{
    size_t i;
    for (i = 0U; i < size; ++i)
        bytes[i] = 0U;
}

static int valid_page(uint64_t address)
{
    return (address & (STARSTRUCK_VMM_PAGE_SIZE - 1U)) == 0U &&
        address != 0U &&
        address < STARSTRUCK_VMM_LOWER_CANONICAL_LIMIT;
}

int starstruck_vmm_init(
    struct starstruck_vmm *vmm,
    uint64_t root_physical_address,
    uint64_t *root_table_identity_pointer,
    uint64_t table_pool_physical_address,
    void *table_pool_identity_pointer,
    uint32_t table_pool_page_count)
{
    uint64_t pool_bytes;
    uint64_t pool_end;
    uint64_t root_end;

    if (vmm == NULL || root_table_identity_pointer == NULL ||
        table_pool_identity_pointer == NULL || table_pool_page_count == 0U ||
        table_pool_page_count > STARSTRUCK_VMM_MAX_TABLE_PAGES)
        return 0;
    if (!valid_page(root_physical_address) ||
        !valid_page(table_pool_physical_address) ||
        ((uintptr_t)root_table_identity_pointer & (STARSTRUCK_VMM_PAGE_SIZE - 1U)) != 0U ||
        ((uintptr_t)table_pool_identity_pointer & (STARSTRUCK_VMM_PAGE_SIZE - 1U)) != 0U ||
        (uint64_t)(uintptr_t)root_table_identity_pointer != root_physical_address ||
        (uint64_t)(uintptr_t)table_pool_identity_pointer != table_pool_physical_address)
        return 0;

    pool_bytes = (uint64_t)table_pool_page_count * STARSTRUCK_VMM_PAGE_SIZE;
    if (pool_bytes > UINT64_MAX - table_pool_physical_address ||
        STARSTRUCK_VMM_PAGE_SIZE > UINT64_MAX - root_physical_address)
        return 0;
    pool_end = table_pool_physical_address + pool_bytes;
    root_end = root_physical_address + STARSTRUCK_VMM_PAGE_SIZE;
    if (pool_end > STARSTRUCK_VMM_LOWER_CANONICAL_LIMIT ||
        (root_physical_address < pool_end &&
         table_pool_physical_address < root_end))
        return 0;

    vmm->mapping_lock = 0U;
    vmm->root_table = root_table_identity_pointer;
    vmm->root_physical_address = root_physical_address;
    vmm->table_pool = (uint8_t *)table_pool_identity_pointer;
    vmm->table_pool_physical_address = table_pool_physical_address;
    vmm->table_pool_page_count = table_pool_page_count;
    vmm->table_pool_pages_used = 0U;
    return 1;
}



static uint64_t mapping_lock_acquire(struct starstruck_vmm *vmm)
{
    uint64_t interrupt_flags = 0U;

#if !defined(__STDC_HOSTED__) || __STDC_HOSTED__ == 0
    __asm__ __volatile__("pushfq; popq %0; cli"
        : "=r"(interrupt_flags) : : "memory", "cc");
#endif
    while (__atomic_exchange_n(&vmm->mapping_lock, 1U, __ATOMIC_ACQUIRE) != 0U)
        __asm__ __volatile__("pause");
    return interrupt_flags;
}

static void mapping_lock_release(
    struct starstruck_vmm *vmm,
    uint64_t interrupt_flags)
{
    __atomic_store_n(&vmm->mapping_lock, 0U, __ATOMIC_RELEASE);
#if !defined(__STDC_HOSTED__) || __STDC_HOSTED__ == 0
    __asm__ __volatile__("pushq %0; popfq"
        : : "r"(interrupt_flags) : "memory", "cc");
#else
    (void)interrupt_flags;
#endif
}

static int vmm_ready(const struct starstruck_vmm *vmm)
{
    uint64_t pool_bytes;
    if (vmm == NULL || vmm->root_table == NULL || vmm->table_pool == NULL ||
        vmm->table_pool_page_count == 0U ||
        vmm->table_pool_page_count > STARSTRUCK_VMM_MAX_TABLE_PAGES ||
        vmm->table_pool_pages_used > vmm->table_pool_page_count ||
        !valid_page(vmm->root_physical_address) ||
        !valid_page(vmm->table_pool_physical_address) ||
        (uint64_t)(uintptr_t)vmm->root_table != vmm->root_physical_address ||
        (uint64_t)(uintptr_t)vmm->table_pool != vmm->table_pool_physical_address)
        return 0;
    pool_bytes = (uint64_t)vmm->table_pool_page_count * STARSTRUCK_VMM_PAGE_SIZE;
    return pool_bytes <= UINT64_MAX - vmm->table_pool_physical_address &&
        vmm->table_pool_physical_address + pool_bytes <=
            STARSTRUCK_VMM_LOWER_CANONICAL_LIMIT;
}

int starstruck_vmm_validate(const struct starstruck_vmm *vmm)
{
    return vmm_ready(vmm);
}

static uint64_t *pool_table(struct starstruck_vmm *vmm, uint32_t index)
{
    return (uint64_t *)(void *)(vmm->table_pool +
        ((size_t)index * (size_t)STARSTRUCK_VMM_PAGE_SIZE));
}

static int allocate_table(struct starstruck_vmm *vmm, uint64_t *physical_out,
                          uint64_t **pointer_out)
{
    uint32_t index;
    if (vmm->table_pool_pages_used >= vmm->table_pool_page_count)
        return 0;
    index = vmm->table_pool_pages_used++;
    zero_bytes((volatile uint8_t *)pool_table(vmm, index),
               (size_t)STARSTRUCK_VMM_PAGE_SIZE);
    *physical_out = vmm->table_pool_physical_address +
        ((uint64_t)index * STARSTRUCK_VMM_PAGE_SIZE);
    *pointer_out = pool_table(vmm, index);
    return 1;
}

static int child_table(
    struct starstruck_vmm *vmm,
    uint64_t *parent_entry,
    uint64_t **child_out,
    int user_access)
{
    uint64_t entry = *parent_entry;
    if ((entry & PTE_PRESENT) != 0U) {
        uint64_t address;
        if ((entry & PTE_HUGE) != 0U)
            return 0;
        address = entry & PTE_ADDRESS;
        if (!valid_page(address))
            return 0;
        if (user_access) {
            entry |= PTE_USER;
            *parent_entry = entry;
        }
        *child_out = (uint64_t *)(uintptr_t)address;
        return 1;
    } else {
        uint64_t physical;
        uint64_t *child;
        if (!allocate_table(vmm, &physical, &child))
            return 0;
        *parent_entry = physical | PTE_PRESENT | PTE_WRITE |
            (user_access ? PTE_USER : 0U);
        *child_out = child;
        return 1;
    }
}

static int walk_to_leaf(
    struct starstruck_vmm *vmm,
    uint64_t virtual_address,
    int create,
    int user_access,
    uint64_t **leaf_out)
{
    uint64_t *pml4 = vmm->root_table;
    uint64_t *pdpt;
    uint64_t *pd;
    uint64_t *pt;
    uint64_t *entry;
    uint64_t i4 = (virtual_address >> 39) & 0x1ffU;
    uint64_t i3 = (virtual_address >> 30) & 0x1ffU;
    uint64_t i2 = (virtual_address >> 21) & 0x1ffU;
    uint64_t i1 = (virtual_address >> 12) & 0x1ffU;

    entry = &pml4[i4];
    if (( *entry & PTE_PRESENT) == 0U && !create) return 0;
    if (!child_table(vmm, entry, &pdpt, user_access)) return 0;
    entry = &pdpt[i3];
    if ((*entry & PTE_PRESENT) == 0U && !create) return 0;
    if (!child_table(vmm, entry, &pd, user_access)) return 0;
    entry = &pd[i2];
    if ((*entry & PTE_PRESENT) == 0U && !create) return 0;
    if (!child_table(vmm, entry, &pt, user_access)) return 0;
    *leaf_out = &pt[i1];
    return 1;
}


static int user_page_accessible(
    const struct starstruck_vmm *vmm,
    uint64_t virtual_address,
    uint32_t access)
{
    uint64_t entry;
    uint64_t *table;
    uint64_t indexes[4];
    unsigned int level;

    indexes[0] = (virtual_address >> 39) & 0x1ffU;
    indexes[1] = (virtual_address >> 30) & 0x1ffU;
    indexes[2] = (virtual_address >> 21) & 0x1ffU;
    indexes[3] = (virtual_address >> 12) & 0x1ffU;
    table = vmm->root_table;

    for (level = 0U; level < 4U; ++level) {
        entry = table[indexes[level]];
        if ((entry & (PTE_PRESENT | PTE_USER)) !=
            (PTE_PRESENT | PTE_USER))
            return 0;
        if ((access & STARSTRUCK_VMM_USER_ACCESS_WRITE) != 0U &&
            (entry & PTE_WRITE) == 0U)
            return 0;
        if ((access & STARSTRUCK_VMM_USER_ACCESS_EXECUTE) != 0U &&
            (entry & PTE_NX) != 0U)
            return 0;
        if (level != 3U) {
            uint64_t child_address;
            if ((entry & PTE_HUGE) != 0U)
                return 0;
            child_address = entry & PTE_ADDRESS;
            if (!valid_page(child_address))
                return 0;
            table = (uint64_t *)(uintptr_t)child_address;
        }
    }

    return 1;
}

static int user_range_accessible_locked(
    const struct starstruck_vmm *vmm,
    uint64_t virtual_address,
    size_t length,
    uint32_t access)
{
    uint64_t end_address;
    uint64_t page_address;
    uint64_t last_page;

    if (!vmm_ready(vmm) || length == 0U ||
        virtual_address < 0x1000ULL ||
        virtual_address >= STARSTRUCK_VMM_LOWER_CANONICAL_LIMIT ||
        (access & ~(STARSTRUCK_VMM_USER_ACCESS_READ |
                    STARSTRUCK_VMM_USER_ACCESS_WRITE |
                    STARSTRUCK_VMM_USER_ACCESS_EXECUTE)) != 0U ||
        (access & (STARSTRUCK_VMM_USER_ACCESS_READ |
                   STARSTRUCK_VMM_USER_ACCESS_WRITE |
                   STARSTRUCK_VMM_USER_ACCESS_EXECUTE)) == 0U)
        return 0;

    if ((uint64_t)length >
        STARSTRUCK_VMM_LOWER_CANONICAL_LIMIT - virtual_address)
        return 0;
    end_address = virtual_address + (uint64_t)length;
    last_page = (end_address - 1U) & ~(STARSTRUCK_VMM_PAGE_SIZE - 1U);
    page_address = virtual_address & ~(STARSTRUCK_VMM_PAGE_SIZE - 1U);

    for (;;) {
        if (!user_page_accessible(vmm, page_address, access))
            return 0;
        if (page_address == last_page)
            return 1;
        if (page_address > UINT64_MAX - STARSTRUCK_VMM_PAGE_SIZE)
            return 0;
        page_address += STARSTRUCK_VMM_PAGE_SIZE;
    }
}

int starstruck_vmm_user_range_accessible(
    struct starstruck_vmm *vmm,
    uint64_t virtual_address,
    size_t length,
    uint32_t access)
{
    uint64_t flags;
    int result;
    if (!vmm_ready(vmm)) return 0;
    flags = mapping_lock_acquire(vmm);
    result = user_range_accessible_locked(vmm, virtual_address, length, access);
    mapping_lock_release(vmm, flags);
    return result;
}

static int pin_user_range_locked(
    struct starstruck_vmm *vmm,
    struct starstruck_pmm *pmm,
    uint64_t virtual_address,
    size_t length,
    uint32_t access,
    uint64_t *physical_pages_out,
    size_t physical_page_capacity,
    size_t *pinned_count_out)
{
    uint64_t first_page, last_page, page_address;
    uint64_t page_count;
    size_t pinned_count = 0U;

    if (pinned_count_out == NULL)
        return 0;
    *pinned_count_out = 0U;
    if (length == 0U)
        return 1;

    if (!vmm_ready(vmm) || pmm == NULL || pmm->frame_metadata == NULL ||
        physical_pages_out == NULL ||
        (access & ~(STARSTRUCK_VMM_USER_ACCESS_READ |
                    STARSTRUCK_VMM_USER_ACCESS_WRITE)) != 0U ||
        (access & (STARSTRUCK_VMM_USER_ACCESS_READ |
                   STARSTRUCK_VMM_USER_ACCESS_WRITE)) == 0U ||
        !user_range_accessible_locked(
            vmm, virtual_address, length, access))
        return 0;

    first_page = virtual_address & ~(STARSTRUCK_VMM_PAGE_SIZE - 1U);
    last_page = (virtual_address + (uint64_t)length - 1U) &
        ~(STARSTRUCK_VMM_PAGE_SIZE - 1U);
    page_count = ((last_page - first_page) / STARSTRUCK_VMM_PAGE_SIZE) + 1U;
    if (page_count > STARSTRUCK_VMM_MAX_USER_PIN_PAGES ||
        page_count > (uint64_t)physical_page_capacity)
        return 0;

    for (page_address = first_page; ; page_address += STARSTRUCK_VMM_PAGE_SIZE) {
        uint64_t *leaf;
        uint64_t physical_address;

        if (!walk_to_leaf(vmm, page_address, 0, 1, &leaf) ||
            (*leaf & (PTE_PRESENT | PTE_USER)) != (PTE_PRESENT | PTE_USER)) {
            goto rollback;
        }
        physical_address = *leaf & PTE_ADDRESS;
        if (!valid_page(physical_address) ||
            !starstruck_pmm_page_is_allocated(pmm, physical_address) ||
            !starstruck_pmm_frame_pin(pmm, physical_address))
            goto rollback;

        physical_pages_out[pinned_count++] = physical_address;
        if (page_address == last_page)
            break;
    }

    *pinned_count_out = pinned_count;
    return 1;

rollback:
    while (pinned_count != 0U) {
        --pinned_count;
        (void)starstruck_pmm_frame_unpin(
            pmm, physical_pages_out[pinned_count]);
    }
    return 0;
}

int starstruck_vmm_pin_user_range(
    struct starstruck_vmm *vmm,
    struct starstruck_pmm *pmm,
    uint64_t virtual_address,
    size_t length,
    uint32_t access,
    uint64_t *physical_pages_out,
    size_t physical_page_capacity,
    size_t *pinned_count_out)
{
    uint64_t flags;
    int result;
    if (pinned_count_out == NULL) return 0;
    *pinned_count_out = 0U;
    if (length == 0U) return 1;
    if (!vmm_ready(vmm)) return 0;
    flags = mapping_lock_acquire(vmm);
    result = pin_user_range_locked(vmm, pmm, virtual_address, length, access,
        physical_pages_out, physical_page_capacity, pinned_count_out);
    mapping_lock_release(vmm, flags);
    return result;
}

int starstruck_vmm_unpin_user_range(
    struct starstruck_pmm *pmm,
    const uint64_t *physical_pages,
    size_t physical_page_count)
{
    size_t i;
    int success = 1;

    if (physical_page_count == 0U)
        return 1;
    if (pmm == NULL || pmm->frame_metadata == NULL || physical_pages == NULL)
        return 0;

    for (i = 0U; i < physical_page_count; ++i) {
        if (!starstruck_pmm_frame_unpin(pmm, physical_pages[i]))
            success = 0;
    }
    return success;
}



int starstruck_vmm_copy_from_user(
    struct starstruck_vmm *vmm,
    struct starstruck_pmm *pmm,
    void *kernel_destination,
    uint64_t user_source,
    size_t length,
    uint64_t *pinned_pages,
    size_t pinned_page_capacity)
{
    uint64_t flags;
    size_t pinned_count = 0U;
    size_t i;
    int result;
    volatile const uint8_t *source =
        (volatile const uint8_t *)(uintptr_t)user_source;
    uint8_t *destination = (uint8_t *)kernel_destination;

    if (length == 0U) return 1;
    if (length > STARSTRUCK_VMM_MAX_USER_COPY_BYTES ||
        destination == NULL || pinned_pages == NULL || !vmm_ready(vmm))
        return 0;

    flags = mapping_lock_acquire(vmm);
    if (!pin_user_range_locked(vmm, pmm, user_source, length,
            STARSTRUCK_VMM_USER_ACCESS_READ, pinned_pages,
            pinned_page_capacity, &pinned_count)) {
        mapping_lock_release(vmm, flags);
        return 0;
    }

    for (i = 0U; i < length; ++i)
        destination[i] = source[i];

    result = starstruck_vmm_unpin_user_range(pmm, pinned_pages, pinned_count);
    mapping_lock_release(vmm, flags);
    return result;
}



int starstruck_vmm_copy_to_user(
    struct starstruck_vmm *vmm,
    struct starstruck_pmm *pmm,
    uint64_t user_destination,
    const void *kernel_source,
    size_t length,
    uint64_t *pinned_pages,
    size_t pinned_page_capacity)
{
    uint64_t flags;
    size_t pinned_count = 0U;
    size_t i;
    int result;
    volatile uint8_t *destination =
        (volatile uint8_t *)(uintptr_t)user_destination;
    const uint8_t *source = (const uint8_t *)kernel_source;

    if (length == 0U) return 1;
    if (length > STARSTRUCK_VMM_MAX_USER_COPY_BYTES ||
        source == NULL || pinned_pages == NULL || !vmm_ready(vmm))
        return 0;

    flags = mapping_lock_acquire(vmm);
    if (!pin_user_range_locked(vmm, pmm, user_destination, length,
            STARSTRUCK_VMM_USER_ACCESS_WRITE, pinned_pages,
            pinned_page_capacity, &pinned_count)) {
        mapping_lock_release(vmm, flags);
        return 0;
    }

    for (i = 0U; i < length; ++i)
        destination[i] = source[i];

    result = starstruck_vmm_unpin_user_range(pmm, pinned_pages, pinned_count);
    mapping_lock_release(vmm, flags);
    return result;
}

static void invalidate_page(uint64_t address)
{
#ifdef STARSTRUCK_VMM_FREESTANDING
    __asm__ __volatile__("invlpg (%0)" : : "r"((uintptr_t)address) : "memory");
#else
    (void)address;
#endif
}

static int map_page_locked(
    struct starstruck_vmm *vmm,
    struct starstruck_pmm *pmm,
    uint64_t physical_address,
    uint64_t virtual_address)
{
    uint64_t *leaf;
    if (!vmm_ready(vmm) || !valid_page(physical_address) ||
        !valid_page(virtual_address) ||
        !starstruck_pmm_page_is_allocated(pmm, physical_address) ||
        !walk_to_leaf(vmm, virtual_address, 1, 0, &leaf) ||
        (*leaf & PTE_PRESENT) != 0U)
        return 0;
    if (pmm->frame_metadata != NULL &&
        !starstruck_pmm_mapping_reference_acquire(pmm, physical_address))
        return 0;
    *leaf = physical_address | PTE_PRESENT | PTE_WRITE | PTE_NX;
    invalidate_page(virtual_address);
    return 1;
}

int starstruck_vmm_map_page(
    struct starstruck_vmm *vmm,
    struct starstruck_pmm *pmm,
    uint64_t physical_address,
    uint64_t virtual_address)
{
    uint64_t flags;
    int result;
    if (!vmm_ready(vmm)) return 0;
    flags = mapping_lock_acquire(vmm);
    result = map_page_locked(vmm, pmm, physical_address, virtual_address);
    mapping_lock_release(vmm, flags);
    return result;
}

static int unmap_page_locked(
    struct starstruck_vmm *vmm,
    struct starstruck_pmm *pmm,
    uint64_t physical_address,
    uint64_t virtual_address)
{
    uint64_t *leaf;
    uint64_t expected;
    if (!vmm_ready(vmm) || !valid_page(physical_address) ||
        !valid_page(virtual_address) ||
        !starstruck_pmm_page_is_allocated(pmm, physical_address))
        return 0;
    expected = physical_address | PTE_PRESENT | PTE_NX;
    if (!walk_to_leaf(vmm, virtual_address, 0, 0, &leaf) ||
        (*leaf & ~(PTE_ACCESSED | PTE_DIRTY | PTE_WRITE)) != expected)
        return 0;
    if (pmm->frame_metadata != NULL &&
        !starstruck_pmm_mapping_reference_release(pmm, physical_address))
        return 0;
    *leaf = 0U;
    invalidate_page(virtual_address);
    return 1;
}

int starstruck_vmm_unmap_page(
    struct starstruck_vmm *vmm,
    struct starstruck_pmm *pmm,
    uint64_t physical_address,
    uint64_t virtual_address)
{
    uint64_t flags;
    int result;
    if (!vmm_ready(vmm)) return 0;
    flags = mapping_lock_acquire(vmm);
    result = unmap_page_locked(vmm, pmm, physical_address, virtual_address);
    mapping_lock_release(vmm, flags);
    return result;
}

static int physical_page_is_managed(
    const struct starstruck_pmm *pmm,
    uint64_t physical_address)
{
    size_t i;
    for (i = 0U; i < pmm->managed_range_count; ++i) {
        uint64_t base = pmm->managed_ranges[i].physical_base;
        uint64_t pages = pmm->managed_ranges[i].page_count;
        if (physical_address >= base &&
            (physical_address - base) / STARSTRUCK_VMM_PAGE_SIZE < pages)
            return 1;
    }
    return 0;
}

static int map_mmio_page_locked(
    struct starstruck_vmm *vmm,
    const struct starstruck_pmm *pmm,
    uint64_t physical_address,
    uint64_t virtual_address)
{
    uint64_t *leaf;
    if (!vmm_ready(vmm) || pmm == NULL || !valid_page(physical_address) ||
        !valid_page(virtual_address) ||
        physical_page_is_managed(pmm, physical_address) ||
        !walk_to_leaf(vmm, virtual_address, 1, 0, &leaf) ||
        (*leaf & PTE_PRESENT) != 0U)
        return 0;
    *leaf = physical_address | PTE_PRESENT | PTE_WRITE | PTE_PCD | PTE_PWT |
        PTE_NX;
    invalidate_page(virtual_address);
    return 1;
}

int starstruck_vmm_map_mmio_page(
    struct starstruck_vmm *vmm,
    const struct starstruck_pmm *pmm,
    uint64_t physical_address,
    uint64_t virtual_address)
{
    uint64_t flags;
    int result;
    if (!vmm_ready(vmm)) return 0;
    flags = mapping_lock_acquire(vmm);
    result = map_mmio_page_locked(vmm, pmm, physical_address, virtual_address);
    mapping_lock_release(vmm, flags);
    return result;
}

static int unmap_mmio_page_locked(
    struct starstruck_vmm *vmm,
    uint64_t physical_address,
    uint64_t virtual_address)
{
    uint64_t *leaf;
    uint64_t expected;
    if (!vmm_ready(vmm) || !valid_page(physical_address) ||
        !valid_page(virtual_address))
        return 0;
    expected = physical_address | PTE_PRESENT | PTE_WRITE | PTE_PCD |
        PTE_PWT | PTE_NX;
    if (!walk_to_leaf(vmm, virtual_address, 0, 0, &leaf) ||
        (*leaf & ~(PTE_ACCESSED | PTE_DIRTY)) != expected)
        return 0;
    *leaf = 0U;
    invalidate_page(virtual_address);
    return 1;
}

int starstruck_vmm_unmap_mmio_page(
    struct starstruck_vmm *vmm,
    uint64_t physical_address,
    uint64_t virtual_address)
{
    uint64_t flags;
    int result;
    if (!vmm_ready(vmm)) return 0;
    flags = mapping_lock_acquire(vmm);
    result = unmap_mmio_page_locked(vmm, physical_address, virtual_address);
    mapping_lock_release(vmm, flags);
    return result;
}

static int protect_page_locked(
    struct starstruck_vmm *vmm,
    struct starstruck_pmm *pmm,
    uint64_t physical_address,
    uint64_t virtual_address,
    uint32_t access)
{
    uint64_t *leaf;
    uint64_t expected, hardware_bits;

    if (!vmm_ready(vmm) || !valid_page(physical_address) ||
        !valid_page(virtual_address) ||
        !starstruck_pmm_page_is_allocated(pmm, physical_address) ||
        (access & ~(STARSTRUCK_VMM_USER_ACCESS_READ |
                    STARSTRUCK_VMM_USER_ACCESS_WRITE)) != 0U ||
        (access & STARSTRUCK_VMM_USER_ACCESS_READ) == 0U)
        return 0;

    expected = physical_address | PTE_PRESENT | PTE_NX;
    if (!walk_to_leaf(vmm, virtual_address, 0, 0, &leaf) ||
        (*leaf & ~(PTE_ACCESSED | PTE_DIRTY | PTE_WRITE)) != expected)
        return 0;

    hardware_bits = *leaf & (PTE_ACCESSED | PTE_DIRTY);
    *leaf = expected | hardware_bits |
        ((access & STARSTRUCK_VMM_USER_ACCESS_WRITE) != 0U ? PTE_WRITE : 0U);
    invalidate_page(virtual_address);
    return 1;
}

int starstruck_vmm_protect_page(
    struct starstruck_vmm *vmm,
    struct starstruck_pmm *pmm,
    uint64_t physical_address,
    uint64_t virtual_address,
    uint32_t access)
{
    uint64_t flags;
    int result;
    if (!vmm_ready(vmm)) return 0;
    flags = mapping_lock_acquire(vmm);
    result = protect_page_locked(
        vmm, pmm, physical_address, virtual_address, access);
    mapping_lock_release(vmm, flags);
    return result;
}

static int map_user_page_locked(
    struct starstruck_vmm *vmm,
    struct starstruck_pmm *pmm,
    uint64_t physical_address,
    uint64_t virtual_address)
{
    uint64_t *leaf;
    if (!vmm_ready(vmm) || !valid_page(physical_address) ||
        !valid_page(virtual_address) ||
        !starstruck_pmm_page_is_allocated(pmm, physical_address))
        return 0;
    /* Reject collisions before changing any existing ancestor permissions. */
    if (walk_to_leaf(vmm, virtual_address, 0, 0, &leaf) &&
        (*leaf & PTE_PRESENT) != 0U)
        return 0;
    if (pmm->frame_metadata != NULL &&
        !starstruck_pmm_mapping_reference_acquire(pmm, physical_address))
        return 0;
    if (!walk_to_leaf(vmm, virtual_address, 1, 1, &leaf) ||
        (*leaf & PTE_PRESENT) != 0U) {
        if (pmm->frame_metadata != NULL)
            (void)starstruck_pmm_mapping_reference_release(pmm, physical_address);
        return 0;
    }
    *leaf = physical_address | PTE_PRESENT | PTE_WRITE | PTE_USER | PTE_NX;
    invalidate_page(virtual_address);
    return 1;
}

int starstruck_vmm_map_user_page(
    struct starstruck_vmm *vmm,
    struct starstruck_pmm *pmm,
    uint64_t physical_address,
    uint64_t virtual_address)
{
    uint64_t flags;
    int result;
    if (!vmm_ready(vmm)) return 0;
    flags = mapping_lock_acquire(vmm);
    result = map_user_page_locked(vmm, pmm, physical_address, virtual_address);
    mapping_lock_release(vmm, flags);
    return result;
}

static int unmap_user_page_locked(
    struct starstruck_vmm *vmm,
    struct starstruck_pmm *pmm,
    uint64_t physical_address,
    uint64_t virtual_address)
{
    uint64_t *leaf;
    uint64_t expected;
    if (!vmm_ready(vmm) || !valid_page(physical_address) ||
        !valid_page(virtual_address) ||
        !starstruck_pmm_page_is_allocated(pmm, physical_address))
        return 0;
    expected = physical_address | PTE_PRESENT | PTE_USER;
    if (!walk_to_leaf(vmm, virtual_address, 0, 0, &leaf) ||
        (*leaf & ~(PTE_ACCESSED | PTE_DIRTY | PTE_WRITE | PTE_NX)) != expected ||
        ((*leaf & PTE_WRITE) != 0U && (*leaf & PTE_NX) == 0U))
        return 0;
    if (pmm->frame_metadata != NULL &&
        !starstruck_pmm_mapping_reference_release(pmm, physical_address))
        return 0;
    *leaf = 0U;
    invalidate_page(virtual_address);
    return 1;
}

int starstruck_vmm_unmap_user_page(
    struct starstruck_vmm *vmm,
    struct starstruck_pmm *pmm,
    uint64_t physical_address,
    uint64_t virtual_address)
{
    uint64_t flags;
    int result;
    if (!vmm_ready(vmm)) return 0;
    flags = mapping_lock_acquire(vmm);
    result = unmap_user_page_locked(vmm, pmm, physical_address, virtual_address);
    mapping_lock_release(vmm, flags);
    return result;
}

static int protect_user_page_locked(
    struct starstruck_vmm *vmm,
    struct starstruck_pmm *pmm,
    uint64_t physical_address,
    uint64_t virtual_address,
    uint32_t access)
{
    uint64_t *leaf;
    uint64_t expected, hardware_bits, permissions;

    if (!vmm_ready(vmm) || !valid_page(physical_address) ||
        !valid_page(virtual_address) ||
        !starstruck_pmm_page_is_allocated(pmm, physical_address) ||
        (access & ~(STARSTRUCK_VMM_USER_ACCESS_READ |
                    STARSTRUCK_VMM_USER_ACCESS_WRITE |
                    STARSTRUCK_VMM_USER_ACCESS_EXECUTE)) != 0U ||
        (access & STARSTRUCK_VMM_USER_ACCESS_READ) == 0U ||
        ((access & STARSTRUCK_VMM_USER_ACCESS_WRITE) != 0U &&
         (access & STARSTRUCK_VMM_USER_ACCESS_EXECUTE) != 0U))
        return 0;

    expected = physical_address | PTE_PRESENT | PTE_USER;
    if (!walk_to_leaf(vmm, virtual_address, 0, 0, &leaf) ||
        (*leaf & ~(PTE_ACCESSED | PTE_DIRTY | PTE_WRITE | PTE_NX)) != expected ||
        ((*leaf & PTE_WRITE) != 0U && (*leaf & PTE_NX) == 0U))
        return 0;

    hardware_bits = *leaf & (PTE_ACCESSED | PTE_DIRTY);
    permissions = expected | hardware_bits;
    if ((access & STARSTRUCK_VMM_USER_ACCESS_WRITE) != 0U)
        permissions |= PTE_WRITE;
    if ((access & STARSTRUCK_VMM_USER_ACCESS_EXECUTE) == 0U)
        permissions |= PTE_NX;
    *leaf = permissions;
    invalidate_page(virtual_address);
    return 1;
}

int starstruck_vmm_protect_user_page(
    struct starstruck_vmm *vmm,
    struct starstruck_pmm *pmm,
    uint64_t physical_address,
    uint64_t virtual_address,
    uint32_t access)
{
    uint64_t flags;
    int result;
    if (!vmm_ready(vmm)) return 0;
    flags = mapping_lock_acquire(vmm);
    result = protect_user_page_locked(
        vmm, pmm, physical_address, virtual_address, access);
    mapping_lock_release(vmm, flags);
    return result;
}

int starstruck_vmm_map_allocated_page(
    struct starstruck_vmm *vmm,
    struct starstruck_pmm *pmm,
    uint64_t physical_address)
{
    return starstruck_vmm_map_page(vmm, pmm, physical_address, physical_address);
}

int starstruck_vmm_unmap_allocated_page(
    struct starstruck_vmm *vmm,
    struct starstruck_pmm *pmm,
    uint64_t physical_address)
{
    return starstruck_vmm_unmap_page(vmm, pmm, physical_address, physical_address);
}

int starstruck_vmm_alloc_zeroed_page_at(
    struct starstruck_vmm *vmm,
    struct starstruck_pmm *pmm,
    uint64_t virtual_address,
    uint64_t *physical_address_out)
{
    uint64_t physical_address;
    if (physical_address_out == NULL || !valid_page(virtual_address) ||
        !starstruck_pmm_alloc_page(pmm, &physical_address))
        return 0;
    if (!starstruck_vmm_map_page(vmm, pmm, physical_address, virtual_address)) {
        (void)starstruck_pmm_free_page(pmm, physical_address);
        return 0;
    }
    zero_bytes((volatile uint8_t *)(uintptr_t)virtual_address,
               (size_t)STARSTRUCK_VMM_PAGE_SIZE);
    *physical_address_out = physical_address;
    return 1;
}

int starstruck_vmm_free_page_at(
    struct starstruck_vmm *vmm,
    struct starstruck_pmm *pmm,
    uint64_t physical_address,
    uint64_t virtual_address)
{
    if (!starstruck_vmm_unmap_page(vmm, pmm, physical_address, virtual_address))
        return 0;
    /* A failed PMM release is a safe leak: the page remains owned, not mapped. */
    return starstruck_pmm_free_page(pmm, physical_address);
}

int starstruck_vmm_alloc_zeroed_page(
    struct starstruck_vmm *vmm,
    struct starstruck_pmm *pmm,
    uint64_t *physical_address_out)
{
    uint64_t physical_address;
    if (physical_address_out == NULL ||
        !starstruck_pmm_alloc_page(pmm, &physical_address))
        return 0;
    if (!starstruck_vmm_map_allocated_page(vmm, pmm, physical_address)) {
        (void)starstruck_pmm_free_page(pmm, physical_address);
        return 0;
    }
    zero_bytes((volatile uint8_t *)(uintptr_t)physical_address,
               (size_t)STARSTRUCK_VMM_PAGE_SIZE);
    *physical_address_out = physical_address;
    return 1;
}

int starstruck_vmm_free_page(
    struct starstruck_vmm *vmm,
    struct starstruck_pmm *pmm,
    uint64_t physical_address)
{
    return starstruck_vmm_free_page_at(
        vmm, pmm, physical_address, physical_address);
}
