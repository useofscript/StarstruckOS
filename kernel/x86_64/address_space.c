#include <stddef.h>
#include <stdint.h>

#include "address_space.h"
#include "boot_page_tables.h"

#define ADDRESS_SPACE_PTE_ADDRESS 0x000ffffffffff000ULL
#define ADDRESS_SPACE_PTE_USER 0x004ULL
#define ADDRESS_SPACE_PTE_ACCESSED 0x020ULL
#define ADDRESS_SPACE_PML4_USER_FIRST 224U
#define ADDRESS_SPACE_PML4_USER_END 256U
#define ADDRESS_SPACE_MAX_COPY_PAGES 17U

static void zero_bytes(volatile uint8_t *destination, size_t length)
{
    size_t i;
    for (i = 0U; i < length; ++i)
        destination[i] = 0U;
}

static int valid_user_page_address(uint64_t address)
{
    return address >= STARSTRUCK_ADDRESS_SPACE_USER_BASE &&
        address < STARSTRUCK_ADDRESS_SPACE_USER_LIMIT &&
        (address & (STARSTRUCK_VMM_PAGE_SIZE - 1U)) == 0U;
}

static uint64_t mapping_va(
    const struct starstruck_address_space_mapping *mapping)
{
    return starstruck_address_space_mapping_virtual_address(mapping);
}

static int valid_user_access(uint32_t access)
{
    return (access & ~(STARSTRUCK_VMM_USER_ACCESS_READ |
                       STARSTRUCK_VMM_USER_ACCESS_WRITE |
                       STARSTRUCK_VMM_USER_ACCESS_EXECUTE)) == 0U &&
        (access & STARSTRUCK_VMM_USER_ACCESS_READ) != 0U &&
        !((access & STARSTRUCK_VMM_USER_ACCESS_WRITE) != 0U &&
          (access & STARSTRUCK_VMM_USER_ACCESS_EXECUTE) != 0U);
}

static int valid_kernel_access(uint32_t access)
{
    return (access & ~(STARSTRUCK_VMM_USER_ACCESS_READ |
                       STARSTRUCK_VMM_USER_ACCESS_WRITE)) == 0U &&
        (access & STARSTRUCK_VMM_USER_ACCESS_READ) != 0U;
}

static int ranges_overlap(
    uint64_t a_base,
    uint64_t a_size,
    uint64_t b_base,
    uint64_t b_size)
{
    uint64_t a_end, b_end;

    if (a_size == 0U || b_size == 0U ||
        a_size > UINT64_MAX - a_base ||
        b_size > UINT64_MAX - b_base)
        return 1;
    a_end = a_base + a_size;
    b_end = b_base + b_size;
    return a_base < b_end && b_base < a_end;
}

static int kernel_vmm_valid(const struct starstruck_vmm *vmm)
{
    uint64_t pool_bytes;

    if (vmm == NULL || vmm->root_table == NULL || vmm->table_pool == NULL ||
        vmm->root_physical_address == 0U ||
        vmm->table_pool_physical_address == 0U ||
        (vmm->root_physical_address &
            (STARSTRUCK_VMM_PAGE_SIZE - 1U)) != 0U ||
        (vmm->table_pool_physical_address &
            (STARSTRUCK_VMM_PAGE_SIZE - 1U)) != 0U ||
        vmm->root_physical_address !=
            (uint64_t)(uintptr_t)vmm->root_table ||
        vmm->table_pool_physical_address !=
            (uint64_t)(uintptr_t)vmm->table_pool ||
        vmm->table_pool_page_count == 0U ||
        vmm->table_pool_page_count > STARSTRUCK_VMM_MAX_TABLE_PAGES ||
        vmm->table_pool_pages_used > vmm->table_pool_page_count ||
        vmm->root_physical_address >= STARSTRUCK_VMM_LOWER_CANONICAL_LIMIT ||
        vmm->table_pool_physical_address >=
            STARSTRUCK_VMM_LOWER_CANONICAL_LIMIT)
        return 0;

    pool_bytes = (uint64_t)vmm->table_pool_page_count *
        STARSTRUCK_VMM_PAGE_SIZE;
    return pool_bytes <= STARSTRUCK_VMM_LOWER_CANONICAL_LIMIT -
        vmm->table_pool_physical_address &&
        STARSTRUCK_VMM_PAGE_SIZE <= STARSTRUCK_VMM_LOWER_CANONICAL_LIMIT -
        vmm->root_physical_address &&
        !ranges_overlap(vmm->root_physical_address,
            STARSTRUCK_VMM_PAGE_SIZE,
            vmm->table_pool_physical_address, pool_bytes);
}

static int address_space_mapping_valid(
    const struct starstruck_address_space *space,
    const struct starstruck_address_space_mapping *mapping)
{
    if (!valid_user_page_address(mapping_va(mapping)) ||
        mapping->physical_address == 0U ||
        mapping->physical_address >= STARSTRUCK_ADDRESS_SPACE_USER_BASE ||
        (mapping->physical_address & (STARSTRUCK_VMM_PAGE_SIZE - 1U)) != 0U ||
        mapping->kernel_mapped > 1U || mapping->user_mapped > 1U ||
        (mapping->user_mapped != 0U && mapping->kernel_mapped == 0U) ||
        !valid_user_access(mapping->user_access) ||
        !valid_kernel_access(mapping->kernel_access) ||
        ((mapping->user_access & STARSTRUCK_VMM_USER_ACCESS_EXECUTE) != 0U &&
         (mapping->kernel_access & STARSTRUCK_VMM_USER_ACCESS_WRITE) != 0U) ||
        !starstruck_pmm_page_is_allocated(
            space->pmm, mapping->physical_address))
        return 0;
    return 1;
}

int starstruck_address_space_validate(
    const struct starstruck_address_space *space)
{
    uint64_t pool_base, allocation_pages;
    size_t i, j;

    if (space == NULL || space->initialized != 1U ||
        space->kernel_vmm == NULL || !kernel_vmm_valid(space->kernel_vmm) ||
        space->pmm == NULL || space->pmm->frame_metadata == NULL ||
        !starstruck_pmm_validate(space->pmm) ||
        space->allocation_base == 0U ||
        (space->allocation_base & (STARSTRUCK_VMM_PAGE_SIZE - 1U)) != 0U ||
        space->allocation_base >= STARSTRUCK_ADDRESS_SPACE_USER_BASE ||
        space->table_pool_page_count == 0U ||
        space->table_pool_page_count > STARSTRUCK_VMM_MAX_TABLE_PAGES ||
        space->reference_count == 0U ||
        space->execution_bindings > space->reference_count ||
        space->mapping_count > STARSTRUCK_ADDRESS_SPACE_MAX_MAPPINGS)
        return 0;

    allocation_pages = (uint64_t)space->table_pool_page_count + 1U;
    if (allocation_pages > UINT64_MAX / STARSTRUCK_VMM_PAGE_SIZE)
        return 0;
    pool_base = space->allocation_base + STARSTRUCK_VMM_PAGE_SIZE;
    if (pool_base < space->allocation_base ||
        pool_base >= STARSTRUCK_ADDRESS_SPACE_USER_BASE ||
        allocation_pages * STARSTRUCK_VMM_PAGE_SIZE >
            STARSTRUCK_ADDRESS_SPACE_USER_BASE - space->allocation_base)
        return 0;

    if (space->vmm.root_physical_address != space->allocation_base ||
        space->vmm.root_table !=
            (uint64_t *)(uintptr_t)space->allocation_base ||
        space->vmm.table_pool_physical_address != pool_base ||
        space->vmm.table_pool != (uint8_t *)(uintptr_t)pool_base ||
        space->vmm.table_pool_page_count != space->table_pool_page_count ||
        space->vmm.table_pool_pages_used > space->table_pool_page_count)
        return 0;

    for (i = 0U; i < 512U; ++i) {
        if (i >= ADDRESS_SPACE_PML4_USER_FIRST &&
            i < ADDRESS_SPACE_PML4_USER_END) {
            if (space->kernel_vmm->root_table[i] != 0U)
                return 0;
        } else if ((space->vmm.root_table[i] &
                    ADDRESS_SPACE_PTE_USER) != 0U ||
                   (space->kernel_vmm->root_table[i] &
                    ADDRESS_SPACE_PTE_USER) != 0U ||
                   ((space->vmm.root_table[i] ^
                     space->kernel_vmm->root_table[i]) &
                    ~ADDRESS_SPACE_PTE_ACCESSED) != 0U) {
            return 0;
        }
    }

    for (i = 0U; i < space->mapping_count; ++i) {
        if (!address_space_mapping_valid(space, &space->mappings[i]))
            return 0;
        for (j = i + 1U; j < space->mapping_count; ++j) {
            if (mapping_va(&space->mappings[i]) ==
                mapping_va(&space->mappings[j]))
                return 0;
        }
    }
    return 1;
}

static void remove_mapping_record(
    struct starstruck_address_space *space,
    size_t index)
{
    size_t i;
    for (i = index + 1U; i < space->mapping_count; ++i)
        space->mappings[i - 1U] = space->mappings[i];
    --space->mapping_count;
    zero_bytes((volatile uint8_t *)&space->mappings[space->mapping_count],
        sizeof(space->mappings[0]));
}

static int cleanup_mapping(
    struct starstruck_address_space *space,
    size_t index)
{
    struct starstruck_address_space_mapping *mapping;

    if (space == NULL || index >= space->mapping_count)
        return 0;
    mapping = &space->mappings[index];
    {
        uint32_t references, pins;
        uint32_t expected_references =
            (uint32_t)mapping->kernel_mapped +
            (uint32_t)mapping->user_mapped;
        if (!starstruck_pmm_frame_metadata_get(
                space->pmm, mapping->physical_address, &references, &pins) ||
            references != expected_references || pins != 0U)
            return 0;
    }

    if (mapping->user_mapped != 0U) {
        if (!starstruck_vmm_unmap_user_page(
                &space->vmm,
                space->pmm,
                mapping->physical_address,
                mapping_va(mapping)))
            return 0;
        mapping->user_mapped = 0U;
    }

    if (mapping->kernel_mapped != 0U) {
        if (!starstruck_vmm_unmap_allocated_page(
                space->kernel_vmm,
                space->pmm,
                mapping->physical_address))
            return 0;
        mapping->kernel_mapped = 0U;
    }

    if (!starstruck_pmm_free_page(space->pmm, mapping->physical_address))
        return 0;

    remove_mapping_record(space, index);
    return 1;
}

static int rollback_root_allocation(
    struct starstruck_vmm *kernel_vmm,
    struct starstruck_pmm *pmm,
    uint64_t allocation_base,
    uint32_t total_pages,
    uint32_t mapped_pages)
{
    uint32_t i;

    for (i = 0U; i < mapped_pages; ++i) {
        uint64_t physical = allocation_base +
            (uint64_t)i * STARSTRUCK_VMM_PAGE_SIZE;
        if (!starstruck_vmm_unmap_allocated_page(
                kernel_vmm, pmm, physical))
            return 0;
    }
    return starstruck_pmm_free_contiguous(
        pmm, allocation_base, total_pages);
}

int starstruck_address_space_create(
    struct starstruck_address_space *space,
    struct starstruck_vmm *kernel_vmm,
    struct starstruck_pmm *pmm,
    uint32_t table_pool_page_count)
{
    uint64_t allocation_base, allocation_pages, allocation_bytes;
    uint64_t kernel_pool_bytes;
    uint64_t *root;
    uint32_t total_pages, mapped_pages = 0U;
    uint32_t i;

    if (space == NULL)
        return 0;
    if (space->initialized != 0U)
        return 0;
    zero_bytes((volatile uint8_t *)space, sizeof(*space));

    if (!kernel_vmm_valid(kernel_vmm) || pmm == NULL ||
        pmm->frame_metadata == NULL || !starstruck_pmm_validate(pmm) ||
        table_pool_page_count == 0U ||
        table_pool_page_count > STARSTRUCK_VMM_MAX_TABLE_PAGES)
        return 0;

    for (i = 0U; i < 512U; ++i) {
        if (i >= ADDRESS_SPACE_PML4_USER_FIRST &&
            i < ADDRESS_SPACE_PML4_USER_END) {
            if (kernel_vmm->root_table[i] != 0U)
                return 0;
        } else if ((kernel_vmm->root_table[i] &
                    ADDRESS_SPACE_PTE_USER) != 0U) {
            return 0;
        }
    }

    total_pages = table_pool_page_count + 1U;
    allocation_pages = total_pages;
    allocation_bytes = allocation_pages * STARSTRUCK_VMM_PAGE_SIZE;
    kernel_pool_bytes = (uint64_t)kernel_vmm->table_pool_page_count *
        STARSTRUCK_VMM_PAGE_SIZE;

    if (ranges_overlap(
            kernel_vmm->root_physical_address,
            STARSTRUCK_VMM_PAGE_SIZE,
            kernel_vmm->table_pool_physical_address,
            kernel_pool_bytes))
        return 0;

    if (!starstruck_pmm_alloc_contiguous(
            pmm, allocation_pages, &allocation_base))
        return 0;

    if (allocation_base == 0U ||
        allocation_base >= STARSTRUCK_ADDRESS_SPACE_USER_BASE ||
        allocation_bytes >
            STARSTRUCK_ADDRESS_SPACE_USER_BASE - allocation_base ||
        ranges_overlap(allocation_base, allocation_bytes,
            kernel_vmm->root_physical_address, STARSTRUCK_VMM_PAGE_SIZE) ||
        ranges_overlap(allocation_base, allocation_bytes,
            kernel_vmm->table_pool_physical_address, kernel_pool_bytes)) {
        (void)starstruck_pmm_free_contiguous(
            pmm, allocation_base, allocation_pages);
        return 0;
    }

    for (i = 0U; i < total_pages; ++i) {
        uint64_t physical = allocation_base +
            (uint64_t)i * STARSTRUCK_VMM_PAGE_SIZE;
        if (!starstruck_vmm_map_allocated_page(
                kernel_vmm, pmm, physical)) {
            (void)rollback_root_allocation(
                kernel_vmm, pmm, allocation_base, total_pages, mapped_pages);
            return 0;
        }
        ++mapped_pages;
    }

    zero_bytes((volatile uint8_t *)(uintptr_t)allocation_base,
        (size_t)allocation_bytes);
    root = (uint64_t *)(uintptr_t)allocation_base;
    for (i = 0U; i < 512U; ++i) {
        if (i < ADDRESS_SPACE_PML4_USER_FIRST ||
            i >= ADDRESS_SPACE_PML4_USER_END)
            root[i] = kernel_vmm->root_table[i];
    }

    if (!starstruck_vmm_init(
            &space->vmm,
            allocation_base,
            root,
            allocation_base + STARSTRUCK_VMM_PAGE_SIZE,
            (void *)(uintptr_t)(allocation_base + STARSTRUCK_VMM_PAGE_SIZE),
            table_pool_page_count)) {
        (void)rollback_root_allocation(
            kernel_vmm, pmm, allocation_base, total_pages, mapped_pages);
        zero_bytes((volatile uint8_t *)space, sizeof(*space));
        return 0;
    }

    space->kernel_vmm = kernel_vmm;
    space->pmm = pmm;
    space->allocation_base = allocation_base;
    space->table_pool_page_count = table_pool_page_count;
    space->reference_count = 1U;
    space->mapping_count = 0U;
    space->initialized = 1U;

    if (!starstruck_address_space_validate(space)) {
        (void)rollback_root_allocation(
            kernel_vmm, pmm, allocation_base, total_pages, mapped_pages);
        zero_bytes((volatile uint8_t *)space, sizeof(*space));
        return 0;
    }
    return 1;
}

int starstruck_address_space_retain(struct starstruck_address_space *space)
{
    if (!starstruck_address_space_validate(space) ||
        space->reference_count == UINT32_MAX)
        return 0;
    ++space->reference_count;
    return 1;
}

int starstruck_address_space_release(struct starstruck_address_space *space)
{
    if (!starstruck_address_space_validate(space) ||
        space->reference_count <= 1U ||
        space->reference_count <= space->execution_bindings)
        return 0;
    --space->reference_count;
    return 1;
}

int starstruck_address_space_bind_execution(struct starstruck_address_space *space)
{
    if (!starstruck_address_space_validate(space) ||
        space->execution_bindings == UINT32_MAX ||
        space->execution_bindings >= space->reference_count)
        return 0;
    ++space->execution_bindings;
    return 1;
}

int starstruck_address_space_unbind_execution(struct starstruck_address_space *space)
{
    if (!starstruck_address_space_validate(space) ||
        space->execution_bindings == 0U)
        return 0;
    --space->execution_bindings;
    return 1;
}

static int allocate_mapping(
    struct starstruck_address_space *space,
    uint64_t virtual_address,
    uint64_t *physical_address_out);

int starstruck_address_space_allocate_user_page(
    struct starstruck_address_space *space,
    uint64_t virtual_address,
    uint64_t *physical_address_out)
{
    if (physical_address_out == NULL)
        return 0;
    *physical_address_out = 0U;
    if (!starstruck_address_space_validate(space) ||
        space->execution_bindings != 0U)
        return 0;
    return allocate_mapping(space, virtual_address, physical_address_out);
}

/* The body of allocate_user_page without the execution-binding check. */
static int allocate_mapping(
    struct starstruck_address_space *space,
    uint64_t virtual_address,
    uint64_t *physical_address_out)
{
    uint64_t physical;
    size_t index;

    if (physical_address_out == NULL)
        return 0;
    *physical_address_out = 0U;

    if (!starstruck_address_space_validate(space) ||
        !valid_user_page_address(virtual_address) ||
        space->mapping_count >= STARSTRUCK_ADDRESS_SPACE_MAX_MAPPINGS)
        return 0;

    for (index = 0U; index < space->mapping_count; ++index) {
        if (mapping_va(&space->mappings[index]) == virtual_address)
            return 0;
    }

    if (!starstruck_pmm_alloc_page(space->pmm, &physical))
        return 0;
    if (physical == 0U ||
        physical >= STARSTRUCK_ADDRESS_SPACE_USER_BASE ||
        STARSTRUCK_VMM_PAGE_SIZE >
            STARSTRUCK_ADDRESS_SPACE_USER_BASE - physical) {
        (void)starstruck_pmm_free_page(space->pmm, physical);
        return 0;
    }
    {
        uint64_t pml4_index = (physical >> 39) & 0x1FFU;
        if (pml4_index >= ADDRESS_SPACE_PML4_USER_FIRST ||
            space->vmm.root_table[pml4_index] == 0U ||
            ((space->vmm.root_table[pml4_index] ^
              space->kernel_vmm->root_table[pml4_index]) &
             ~ADDRESS_SPACE_PTE_ACCESSED) != 0U) {
            (void)starstruck_pmm_free_page(space->pmm, physical);
            return 0;
        }
    }

    if (!starstruck_vmm_map_allocated_page(
            space->kernel_vmm, space->pmm, physical)) {
        (void)starstruck_pmm_free_page(space->pmm, physical);
        return 0;
    }

    index = space->mapping_count++;
    space->mappings[index].virtual_page =
        starstruck_address_space_user_page_index(virtual_address);
    space->mappings[index].physical_address = physical;
    space->mappings[index].kernel_mapped = 1U;
    space->mappings[index].user_mapped = 0U;
    space->mappings[index].user_access = (uint8_t)(
        STARSTRUCK_VMM_USER_ACCESS_READ | STARSTRUCK_VMM_USER_ACCESS_WRITE);
    space->mappings[index].kernel_access = (uint8_t)(
        STARSTRUCK_VMM_USER_ACCESS_READ | STARSTRUCK_VMM_USER_ACCESS_WRITE);

    zero_bytes((volatile uint8_t *)(uintptr_t)physical,
        (size_t)STARSTRUCK_VMM_PAGE_SIZE);

    if (!starstruck_vmm_map_user_page(
            &space->vmm, space->pmm, physical, virtual_address)) {
        (void)cleanup_mapping(space, index);
        return 0;
    }

    space->mappings[index].user_mapped = 1U;
    *physical_address_out = physical;
    return 1;
}

static int heap_page(uint64_t virtual_address)
{
    return virtual_address >= STARSTRUCK_ADDRESS_SPACE_HEAP_BASE &&
        virtual_address < STARSTRUCK_ADDRESS_SPACE_HEAP_BASE +
            (uint64_t)STARSTRUCK_ADDRESS_SPACE_HEAP_WINDOW_PAGES *
                STARSTRUCK_VMM_PAGE_SIZE;
}

uint32_t starstruck_address_space_heap_pages(
    const struct starstruck_address_space *space)
{
    uint32_t count = 0U;
    size_t i;

    if (!starstruck_address_space_validate(space))
        return 0U;
    for (i = 0U; i < space->mapping_count; ++i) {
        if (heap_page(mapping_va(&space->mappings[i])))
            ++count;
    }
    return count;
}

uint64_t starstruck_address_space_grow_heap(
    struct starstruck_address_space *space,
    uint32_t page_count)
{
    uint64_t first, physical = 0U;
    uint32_t held, added;

    if (!starstruck_address_space_validate(space) || page_count == 0U)
        return 0U;
    held = starstruck_address_space_heap_pages(space);
    if (page_count > STARSTRUCK_ADDRESS_SPACE_HEAP_WINDOW_PAGES - held ||
        page_count > STARSTRUCK_ADDRESS_SPACE_MAX_MAPPINGS - space->mapping_count)
        return 0U;
    first = STARSTRUCK_ADDRESS_SPACE_HEAP_BASE +
        (uint64_t)held * STARSTRUCK_VMM_PAGE_SIZE;
    /*
     * New pages in an empty part of the window only: nothing the running
     * program uses changes, so this is allowed while it is bound to
     * execution (unlike allocate_user_page). Non-present entries are never
     * cached, so no TLB flush is needed.
     */
    for (added = 0U; added < page_count; ++added) {
        if (!allocate_mapping(space,
                first + (uint64_t)added * STARSTRUCK_VMM_PAGE_SIZE, &physical))
            break;
    }
    if (added == page_count)
        return first;
    /* All or nothing: take back this call's pages; the program never saw them. */
    while (added > 0U) {
        uint64_t address = first + (uint64_t)(--added) * STARSTRUCK_VMM_PAGE_SIZE;
        size_t i;
        for (i = 0U; i < space->mapping_count; ++i) {
            if (mapping_va(&space->mappings[i]) == address) {
                (void)cleanup_mapping(space, i);
                break;
            }
        }
    }
    return 0U;
}

int starstruck_address_space_unmap_user_page(
    struct starstruck_address_space *space,
    uint64_t virtual_address)
{
    size_t i;

    if (!starstruck_address_space_validate(space) ||
        space->execution_bindings != 0U ||
        !valid_user_page_address(virtual_address))
        return 0;

    for (i = 0U; i < space->mapping_count; ++i) {
        if (mapping_va(&space->mappings[i]) == virtual_address)
            return cleanup_mapping(space, i);
    }
    return 0;
}


int starstruck_address_space_unmap_user_pages(
    struct starstruck_address_space *space,
    const uint64_t virtual_addresses[],
    size_t page_count)
{
    size_t i, j;

    if (!starstruck_address_space_validate(space) ||
        space->execution_bindings != 0U ||
        virtual_addresses == NULL || page_count == 0U ||
        page_count > space->mapping_count)
        return 0;

    /*
     * Preflight the complete set before mutation. This prevents a known pin,
     * alias, duplicate, or missing mapping from causing partial teardown.
     */
    for (i = 0U; i < page_count; ++i) {
        size_t mapping_index;
        const struct starstruck_address_space_mapping *mapping = NULL;
        uint32_t references, pins;
        uint32_t expected_references;

        if (!valid_user_page_address(virtual_addresses[i]))
            return 0;
        for (j = 0U; j < i; ++j) {
            if (virtual_addresses[j] == virtual_addresses[i])
                return 0;
        }
        for (mapping_index = 0U;
             mapping_index < space->mapping_count;
             ++mapping_index) {
            if (mapping_va(&space->mappings[mapping_index]) ==
                virtual_addresses[i]) {
                mapping = &space->mappings[mapping_index];
                break;
            }
        }
        if (mapping == NULL || mapping->kernel_mapped == 0U ||
            mapping->user_mapped == 0U)
            return 0;

        expected_references = (uint32_t)mapping->kernel_mapped +
            (uint32_t)mapping->user_mapped;
        if (!starstruck_pmm_frame_metadata_get(
                space->pmm, mapping->physical_address,
                &references, &pins) ||
            references != expected_references || pins != 0U)
            return 0;
    }

    /*
     * Reverse order keeps the teardown deterministic. Under the documented
     * single-CPU serialization contract, the preflighted mappings cannot be
     * concurrently pinned or rebound between validation and cleanup.
     */
    for (i = page_count; i > 0U; --i) {
        size_t mapping_index;
        for (mapping_index = 0U;
             mapping_index < space->mapping_count;
             ++mapping_index) {
            if (mapping_va(&space->mappings[mapping_index]) ==
                virtual_addresses[i - 1U])
                break;
        }
        if (mapping_index >= space->mapping_count ||
            !cleanup_mapping(space, mapping_index))
            return 0;
    }
    return 1;
}


int starstruck_address_space_seal_user_page(
    struct starstruck_address_space *space,
    uint64_t virtual_address,
    uint32_t access)
{
    size_t i;
    struct starstruck_address_space_mapping *mapping;
    uint32_t references, pins;
    const uint32_t read_only = STARSTRUCK_VMM_USER_ACCESS_READ;
    const uint32_t read_execute =
        STARSTRUCK_VMM_USER_ACCESS_READ | STARSTRUCK_VMM_USER_ACCESS_EXECUTE;
    const uint32_t read_write =
        STARSTRUCK_VMM_USER_ACCESS_READ | STARSTRUCK_VMM_USER_ACCESS_WRITE;

    if ((access != read_only && access != read_execute) ||
        !starstruck_address_space_validate(space) ||
        space->execution_bindings != 0U ||
        !valid_user_page_address(virtual_address))
        return 0;

    for (i = 0U; i < space->mapping_count; ++i) {
        if (mapping_va(&space->mappings[i]) != virtual_address)
            continue;

        mapping = &space->mappings[i];
        if (mapping->kernel_mapped == 0U || mapping->user_mapped == 0U ||
            mapping->user_access != read_write ||
            mapping->kernel_access != read_write ||
            !starstruck_pmm_frame_metadata_get(
                space->pmm, mapping->physical_address, &references, &pins) ||
            references != 2U || pins != 0U)
            return 0;

        /* First remove user write permission while the page remains NX. */
        if (!starstruck_vmm_protect_user_page(
                &space->vmm, space->pmm,
                mapping->physical_address, virtual_address, read_only))
            return 0;
        mapping->user_access = (uint8_t)read_only;

        /* Then remove the supervisor writable alias before enabling execution. */
        if (!starstruck_vmm_protect_page(
                space->kernel_vmm, space->pmm,
                mapping->physical_address, mapping->physical_address, read_only)) {
            if (starstruck_vmm_protect_user_page(
                    &space->vmm, space->pmm,
                    mapping->physical_address, virtual_address, read_write))
                mapping->user_access = (uint8_t)read_write;
            return 0;
        }
        mapping->kernel_access = (uint8_t)read_only;

        if (access == read_execute) {
            if (!starstruck_vmm_protect_user_page(
                    &space->vmm, space->pmm,
                    mapping->physical_address, virtual_address, read_execute))
                return 0;
            mapping->user_access = (uint8_t)read_execute;
        }
        return 1;
    }
    return 0;
}


int starstruck_address_space_user_range_accessible(
    struct starstruck_address_space *space,
    uint64_t virtual_address,
    size_t length,
    uint32_t access)
{
    if (!starstruck_address_space_validate(space) || length == 0U ||
        virtual_address < STARSTRUCK_ADDRESS_SPACE_USER_BASE ||
        virtual_address >= STARSTRUCK_ADDRESS_SPACE_USER_LIMIT ||
        (uint64_t)length >
            STARSTRUCK_ADDRESS_SPACE_USER_LIMIT - virtual_address)
        return 0;

    return starstruck_vmm_user_range_accessible(
        &space->vmm, virtual_address, length, access);
}


static int mapping_record_matches(
    const struct starstruck_address_space *space,
    uint64_t virtual_address,
    uint64_t physical_address,
    uint32_t required_access)
{
    size_t i;

    for (i = 0U; i < space->mapping_count; ++i) {
        const struct starstruck_address_space_mapping *mapping =
            &space->mappings[i];
        if (mapping_va(mapping) == virtual_address &&
            mapping->physical_address == physical_address &&
            mapping->kernel_mapped != 0U &&
            mapping->user_mapped != 0U &&
            (mapping->user_access & required_access) == required_access &&
            ((required_access & STARSTRUCK_VMM_USER_ACCESS_WRITE) == 0U ||
             (mapping->kernel_access & STARSTRUCK_VMM_USER_ACCESS_WRITE) != 0U))
            return 1;
    }
    return 0;
}

static const struct starstruck_address_space_mapping *find_user_mapping(
    const struct starstruck_address_space *space,
    uint64_t virtual_address)
{
    size_t i;

    for (i = 0U; i < space->mapping_count; ++i) {
        const struct starstruck_address_space_mapping *mapping =
            &space->mappings[i];
        if (mapping_va(mapping) == virtual_address &&
            mapping->kernel_mapped != 0U && mapping->user_mapped != 0U)
            return mapping;
    }
    return NULL;
}

int starstruck_address_space_pin_user_page(
    struct starstruck_address_space *space,
    uint64_t virtual_address,
    uint32_t access)
{
    uint64_t physical = 0U;
    size_t pinned_count = 0U;

    if (!starstruck_address_space_validate(space) ||
        !valid_user_page_address(virtual_address) ||
        access == 0U || !valid_user_access(access))
        return 0;

    /*
     * Walk the live page table, so the pin covers what the CPU will use. The
     * VMM pins by read/write access only; execute permission is checked
     * against the page table and the mapping record separately.
     */
    if (!starstruck_vmm_user_range_accessible(
            &space->vmm, virtual_address, 1U, access) ||
        !starstruck_vmm_pin_user_range(
            &space->vmm, space->pmm, virtual_address,
            (size_t)STARSTRUCK_VMM_PAGE_SIZE,
            access & (STARSTRUCK_VMM_USER_ACCESS_READ |
                STARSTRUCK_VMM_USER_ACCESS_WRITE),
            &physical, 1U, &pinned_count))
        return 0;

    /* The page table and this object's mapping record must agree. */
    if (pinned_count != 1U ||
        !mapping_record_matches(space, virtual_address, physical, access)) {
        if (pinned_count == 1U)
            (void)starstruck_vmm_unpin_user_range(space->pmm, &physical, 1U);
        return 0;
    }
    return 1;
}

int starstruck_address_space_unpin_user_page(
    struct starstruck_address_space *space,
    uint64_t virtual_address)
{
    const struct starstruck_address_space_mapping *mapping;

    if (!starstruck_address_space_validate(space) ||
        !valid_user_page_address(virtual_address))
        return 0;
    mapping = find_user_mapping(space, virtual_address);
    if (mapping == NULL)
        return 0;
    /* The PMM refuses to unpin a frame that holds no pins. */
    return starstruck_pmm_frame_unpin(space->pmm, mapping->physical_address);
}

int starstruck_address_space_user_page_pins(
    const struct starstruck_address_space *space,
    uint64_t virtual_address,
    uint32_t *pins_out)
{
    const struct starstruck_address_space_mapping *mapping;
    uint32_t references;

    if (pins_out == NULL)
        return 0;
    *pins_out = 0U;
    if (!starstruck_address_space_validate(space) ||
        !valid_user_page_address(virtual_address))
        return 0;
    mapping = find_user_mapping(space, virtual_address);
    if (mapping == NULL)
        return 0;
    return starstruck_pmm_frame_metadata_get(
        space->pmm, mapping->physical_address, &references, pins_out);
}

static int address_space_copy_cr3_compatible(
    const struct starstruck_address_space *space)
{
#if defined(STARSTRUCK_ADDRESS_SPACE_FREESTANDING)
    uint64_t active_cr3;
    uint64_t active_root;
    __asm__ __volatile__("mov %%cr3, %0" : "=r"(active_cr3));
    active_root = active_cr3 & ADDRESS_SPACE_PTE_ADDRESS;
    return active_root == space->kernel_vmm->root_physical_address ||
        active_root == space->vmm.root_physical_address;
#else
    (void)space;
    return 1;
#endif
}

static int copy_user_range(
    struct starstruck_address_space *space,
    void *kernel_destination,
    const void *kernel_source,
    uint64_t user_address,
    size_t length,
    uint32_t access,
    int copy_to_user)
{
    uint64_t pinned_pages[ADDRESS_SPACE_MAX_COPY_PAGES];
    uint64_t first_page, page_address;
    size_t pinned_count = 0U;
    size_t expected_count, first_offset;
    size_t page_index, copied = 0U;
    int copy_valid = 0;
    int unpin_valid, release_valid;

    if (length == 0U)
        return 1;
    if (length > STARSTRUCK_VMM_MAX_USER_COPY_BYTES ||
        (copy_to_user != 0 ? kernel_source == NULL :
            kernel_destination == NULL) ||
        !starstruck_address_space_validate(space) ||
        !address_space_copy_cr3_compatible(space) ||
        user_address < STARSTRUCK_ADDRESS_SPACE_USER_BASE ||
        user_address >= STARSTRUCK_ADDRESS_SPACE_USER_LIMIT ||
        (uint64_t)length >
            STARSTRUCK_ADDRESS_SPACE_USER_LIMIT - user_address ||
        !starstruck_address_space_retain(space))
        return 0;

    if (!starstruck_vmm_pin_user_range(
            &space->vmm,
            space->pmm,
            user_address,
            length,
            access,
            pinned_pages,
            ADDRESS_SPACE_MAX_COPY_PAGES,
            &pinned_count)) {
        (void)starstruck_address_space_release(space);
        return 0;
    }

    first_page = user_address & ~(STARSTRUCK_VMM_PAGE_SIZE - 1U);
    first_offset = (size_t)(user_address &
        (STARSTRUCK_VMM_PAGE_SIZE - 1U));
    expected_count = (first_offset + length +
        (size_t)STARSTRUCK_VMM_PAGE_SIZE - 1U) /
        (size_t)STARSTRUCK_VMM_PAGE_SIZE;

    if (pinned_count != expected_count)
        goto cleanup;

    for (page_index = 0U; page_index < pinned_count; ++page_index) {
        page_address = first_page +
            (uint64_t)page_index * STARSTRUCK_VMM_PAGE_SIZE;
        if (!mapping_record_matches(
                space, page_address, pinned_pages[page_index], access))
            goto cleanup;
        if ((access & STARSTRUCK_VMM_USER_ACCESS_WRITE) != 0U) {
            if (!starstruck_x64_identity_range_rw_nx(
                    space->kernel_vmm->root_table,
                    pinned_pages[page_index],
                    STARSTRUCK_VMM_PAGE_SIZE))
                goto cleanup;
        } else if (!starstruck_x64_identity_range_readable_nx(
                space->kernel_vmm->root_table,
                pinned_pages[page_index],
                STARSTRUCK_VMM_PAGE_SIZE)) {
            goto cleanup;
        }
    }

    page_index = 0U;
    while (copied < length) {
        uint64_t current_address = user_address + (uint64_t)copied;
        size_t page_offset = (size_t)(current_address &
            (STARSTRUCK_VMM_PAGE_SIZE - 1U));
        size_t chunk = (size_t)STARSTRUCK_VMM_PAGE_SIZE - page_offset;
        size_t i;
        volatile uint8_t *identity_page =
            (volatile uint8_t *)(uintptr_t)(
                pinned_pages[page_index] + page_offset);

        if (chunk > length - copied)
            chunk = length - copied;

        if (copy_to_user != 0) {
            const uint8_t *source = (const uint8_t *)kernel_source;
            for (i = 0U; i < chunk; ++i)
                identity_page[i] = source[copied + i];
        } else {
            uint8_t *destination = (uint8_t *)kernel_destination;
            for (i = 0U; i < chunk; ++i)
                destination[copied + i] = identity_page[i];
        }

        copied += chunk;
        ++page_index;
    }

    copy_valid = 1;

cleanup:
    unpin_valid = starstruck_vmm_unpin_user_range(
        space->pmm, pinned_pages, pinned_count);
    release_valid = starstruck_address_space_release(space);
    return copy_valid && unpin_valid && release_valid;
}

int starstruck_address_space_copy_from_user(
    struct starstruck_address_space *space,
    void *kernel_destination,
    uint64_t user_source,
    size_t length)
{
    return copy_user_range(
        space,
        kernel_destination,
        NULL,
        user_source,
        length,
        STARSTRUCK_VMM_USER_ACCESS_READ,
        0);
}

int starstruck_address_space_copy_to_user(
    struct starstruck_address_space *space,
    uint64_t user_destination,
    const void *kernel_source,
    size_t length)
{
    return copy_user_range(
        space,
        NULL,
        kernel_source,
        user_destination,
        length,
        STARSTRUCK_VMM_USER_ACCESS_WRITE,
        1);
}

static int address_space_cr3_is_active(
    const struct starstruck_address_space *space)
{
#if defined(STARSTRUCK_ADDRESS_SPACE_FREESTANDING)
    uint64_t active_cr3;
    __asm__ __volatile__("mov %%cr3, %0" : "=r"(active_cr3));
    return (active_cr3 & ADDRESS_SPACE_PTE_ADDRESS) ==
        space->vmm.root_physical_address;
#else
    (void)space;
    return 0;
#endif
}

int starstruck_address_space_destroy(struct starstruck_address_space *space)
{
    uint64_t allocation_pages, allocation_bytes;
    uint32_t i, unmapped = 0U;

    if (!starstruck_address_space_validate(space) ||
        space->reference_count != 1U ||
        space->execution_bindings != 0U ||
        address_space_cr3_is_active(space))
        return 0;

    while (space->mapping_count != 0U) {
        if (!cleanup_mapping(space, space->mapping_count - 1U))
            return 0;
    }

    allocation_pages = (uint64_t)space->table_pool_page_count + 1U;
    allocation_bytes = allocation_pages * STARSTRUCK_VMM_PAGE_SIZE;

    if (!starstruck_x64_identity_range_rw_nx(
            space->kernel_vmm->root_table,
            space->allocation_base,
            allocation_bytes))
        return 0;

    for (i = 0U; i < allocation_pages; ++i) {
        uint64_t physical = space->allocation_base +
            (uint64_t)i * STARSTRUCK_VMM_PAGE_SIZE;
        uint32_t references, pins;
        if (!starstruck_pmm_frame_metadata_get(
                space->pmm, physical, &references, &pins) ||
            references != 1U || pins != 0U)
            return 0;
    }

    for (i = 0U; i < allocation_pages; ++i) {
        uint64_t physical = space->allocation_base +
            (uint64_t)i * STARSTRUCK_VMM_PAGE_SIZE;
        if (!starstruck_vmm_unmap_allocated_page(
                space->kernel_vmm, space->pmm, physical)) {
            uint32_t restore;
            for (restore = 0U; restore < unmapped; ++restore) {
                uint64_t prior = space->allocation_base +
                    (uint64_t)restore * STARSTRUCK_VMM_PAGE_SIZE;
                if (!starstruck_vmm_map_allocated_page(
                        space->kernel_vmm, space->pmm, prior)) {
                    zero_bytes((volatile uint8_t *)space, sizeof(*space));
                    return 0;
                }
            }
            return 0;
        }
        ++unmapped;
    }

    if (!starstruck_pmm_free_contiguous(
            space->pmm, space->allocation_base, allocation_pages)) {
        for (i = 0U; i < allocation_pages; ++i) {
            uint64_t physical = space->allocation_base +
                (uint64_t)i * STARSTRUCK_VMM_PAGE_SIZE;
            if (!starstruck_vmm_map_allocated_page(
                    space->kernel_vmm, space->pmm, physical)) {
                zero_bytes((volatile uint8_t *)space, sizeof(*space));
                return 0;
            }
        }
        return 0;
    }

    zero_bytes((volatile uint8_t *)space, sizeof(*space));
    return 1;
}
