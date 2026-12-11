#ifndef STARSTRUCK_X64_KERNEL_STACK_BACKING_H
#define STARSTRUCK_X64_KERNEL_STACK_BACKING_H

#include <stdint.h>

#include "kernel_stack.h"
#include "pmm.h"
#include "vmm.h"

#define STARSTRUCK_KERNEL_STACK_BACKING_MAX_PAGES STARSTRUCK_KERNEL_STACK_MAX_PAGES
#define STARSTRUCK_KERNEL_STACK_PAGE_ALLOCATED 0x01U
#define STARSTRUCK_KERNEL_STACK_PAGE_MAPPED 0x02U

/*
 * Owns a virtual stack reservation and the PMM frames mapped into its usable
 * pages. A mapped stack is usable only when the supplied VMM root is active.
 */
struct starstruck_kernel_stack_backing {
    struct starstruck_kernel_stack stack;
    uint64_t physical_pages[STARSTRUCK_KERNEL_STACK_BACKING_MAX_PAGES];
    uint8_t page_state[STARSTRUCK_KERNEL_STACK_BACKING_MAX_PAGES];
    uint64_t page_count;
    uint8_t reservation_active;
};

void starstruck_kernel_stack_backing_init(\n    struct starstruck_kernel_stack_backing *backing);\n\nint starstruck_kernel_stack_backing_validate(
    const struct starstruck_kernel_stack_backing *backing,
    const struct starstruck_vrange_allocator *ranges);

int starstruck_kernel_stack_backing_reserve(
    struct starstruck_kernel_stack_backing *backing,
    struct starstruck_vrange_allocator *ranges,
    struct starstruck_pmm *pmm,
    struct starstruck_vmm *vmm,
    uint64_t usable_stack_pages);

/*
 * Release only after execution has switched off this stack. On a cleanup
 * failure, ownership state is retained so the caller can safely retry.
 */
int starstruck_kernel_stack_backing_release(
    struct starstruck_kernel_stack_backing *backing,
    struct starstruck_vrange_allocator *ranges,
    struct starstruck_pmm *pmm,
    struct starstruck_vmm *vmm);

#endif
