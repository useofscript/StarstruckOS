#include "kernel_stack_backing.h"

static void clear_backing(struct starstruck_kernel_stack_backing *backing)
{
    volatile uint8_t *bytes = (volatile uint8_t *)backing;
    uint64_t i;
    for (i = 0U; i < sizeof(*backing); ++i)
        bytes[i] = 0U;
}

void starstruck_kernel_stack_backing_init(
    struct starstruck_kernel_stack_backing *backing)
{
    if (backing != 0)
        clear_backing(backing);
}

static int page_state_valid(uint8_t state)
{
    return (state & ~(STARSTRUCK_KERNEL_STACK_PAGE_ALLOCATED |
                      STARSTRUCK_KERNEL_STACK_PAGE_MAPPED)) == 0U &&
        ((state & STARSTRUCK_KERNEL_STACK_PAGE_MAPPED) == 0U ||
         (state & STARSTRUCK_KERNEL_STACK_PAGE_ALLOCATED) != 0U);
}

int starstruck_kernel_stack_backing_validate(
    const struct starstruck_kernel_stack_backing *backing,
    const struct starstruck_vrange_allocator *ranges)
{
    uint64_t i;

    if (backing == 0 || backing->page_count >
            STARSTRUCK_KERNEL_STACK_BACKING_MAX_PAGES ||
        backing->reservation_active > 1U)
        return 0;

    if (backing->reservation_active == 0U) {
        if (backing->page_count != 0U)
            return 0;
        for (i = 0U; i < STARSTRUCK_KERNEL_STACK_BACKING_MAX_PAGES; ++i) {
            if (backing->page_state[i] != 0U ||
                backing->physical_pages[i] != 0U)
                return 0;
        }
        return 1;
    }

    if (ranges == 0 ||
        !starstruck_kernel_stack_validate(&backing->stack, ranges) ||
        backing->page_count != backing->stack.stack_size /
            STARSTRUCK_KERNEL_STACK_PAGE_SIZE)
        return 0;

    for (i = 0U; i < STARSTRUCK_KERNEL_STACK_BACKING_MAX_PAGES; ++i) {
        uint8_t state = backing->page_state[i];
        if (!page_state_valid(state))
            return 0;
        if (i < backing->page_count) {
            if ((state & STARSTRUCK_KERNEL_STACK_PAGE_ALLOCATED) != 0U) {
                uint64_t j;
                if (backing->physical_pages[i] == 0U ||
                    (backing->physical_pages[i] &
                     (STARSTRUCK_KERNEL_STACK_PAGE_SIZE - 1U)) != 0U)
                    return 0;
                for (j = 0U; j < i; ++j) {
                    if ((backing->page_state[j] &
                         STARSTRUCK_KERNEL_STACK_PAGE_ALLOCATED) != 0U &&
                        backing->physical_pages[j] == backing->physical_pages[i])
                        return 0;
                }
            } else if (backing->physical_pages[i] != 0U) {
                return 0;
            }
        } else if (state != 0U || backing->physical_pages[i] != 0U) {
            return 0;
        }
    }
    return 1;
}

int starstruck_kernel_stack_backing_release(
    struct starstruck_kernel_stack_backing *backing,
    struct starstruck_vrange_allocator *ranges,
    struct starstruck_pmm *pmm,
    struct starstruck_vmm *vmm)
{
    uint64_t i;

    if (backing == 0 || ranges == 0 || pmm == 0 || vmm == 0 ||
        !starstruck_kernel_stack_backing_validate(backing, ranges) ||
        backing->reservation_active == 0U)
        return 0;

    for (i = backing->page_count; i != 0U; --i) {
        uint64_t index = i - 1U;
        uint8_t *state = &backing->page_state[index];
        uint64_t virtual_address = backing->stack.stack_base +
            index * STARSTRUCK_KERNEL_STACK_PAGE_SIZE;
        uint64_t physical_address = backing->physical_pages[index];

        if ((*state & STARSTRUCK_KERNEL_STACK_PAGE_MAPPED) != 0U) {
            if (!starstruck_vmm_unmap_page(
                    vmm, pmm, physical_address, virtual_address))
                continue;
            *state &= (uint8_t)~STARSTRUCK_KERNEL_STACK_PAGE_MAPPED;
        }

        if ((*state & STARSTRUCK_KERNEL_STACK_PAGE_ALLOCATED) != 0U) {
            if (!starstruck_pmm_free_page(pmm, physical_address))
                continue;
            *state &= (uint8_t)~STARSTRUCK_KERNEL_STACK_PAGE_ALLOCATED;
            backing->physical_pages[index] = 0U;
        }
    }

    for (i = 0U; i < backing->page_count; ++i) {
        if (backing->page_state[i] != 0U)
            return 0;
    }

    if (!starstruck_kernel_stack_release(&backing->stack, ranges))
        return 0;
    clear_backing(backing);
    return 1;
}

int starstruck_kernel_stack_backing_reserve(
    struct starstruck_kernel_stack_backing *backing,
    struct starstruck_vrange_allocator *ranges,
    struct starstruck_pmm *pmm,
    struct starstruck_vmm *vmm,
    uint64_t usable_stack_pages)
{
    uint64_t i;

    if (backing == 0 || ranges == 0 || pmm == 0 || vmm == 0 ||
        usable_stack_pages < STARSTRUCK_KERNEL_STACK_MIN_PAGES ||
        usable_stack_pages > STARSTRUCK_KERNEL_STACK_MAX_PAGES)
        return 0;

    if (!starstruck_kernel_stack_backing_validate(backing, ranges) ||
        backing->reservation_active != 0U)
        return 0;
    if (!starstruck_kernel_stack_reserve(
            &backing->stack, ranges, usable_stack_pages))
        return 0;

    backing->reservation_active = 1U;
    backing->page_count = usable_stack_pages;

    for (i = 0U; i < usable_stack_pages; ++i) {
        uint64_t physical_address;
        uint64_t virtual_address = backing->stack.stack_base +
            i * STARSTRUCK_KERNEL_STACK_PAGE_SIZE;

        if (!starstruck_pmm_alloc_page(pmm, &physical_address))
            goto rollback;
        backing->physical_pages[i] = physical_address;
        backing->page_state[i] = STARSTRUCK_KERNEL_STACK_PAGE_ALLOCATED;

        if (!starstruck_vmm_map_page(
                vmm, pmm, physical_address, virtual_address))
            goto rollback;
        backing->page_state[i] |= STARSTRUCK_KERNEL_STACK_PAGE_MAPPED;

        /* The VMM root must be active before this virtual address is touched. */
        {
            volatile uint8_t *bytes = (volatile uint8_t *)(uintptr_t)virtual_address;
            size_t offset;
            for (offset = 0U; offset < STARSTRUCK_KERNEL_STACK_PAGE_SIZE; ++offset)
                bytes[offset] = 0U;
        }
    }

    if (!starstruck_kernel_stack_backing_validate(backing, ranges))
        goto rollback;
    return 1;

rollback:
    (void)starstruck_kernel_stack_backing_release(backing, ranges, pmm, vmm);
    return 0;
}
