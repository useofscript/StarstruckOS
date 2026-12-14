#include "kernel_stack_backing.h"

extern void starstruck_rust_kernel_stack_backing_init(
    struct starstruck_kernel_stack_backing *backing);
extern uint32_t starstruck_rust_kernel_stack_backing_validate(
    const struct starstruck_kernel_stack_backing *backing,
    const struct starstruck_vrange_allocator *ranges);
extern uint32_t starstruck_rust_kernel_stack_backing_reserve(
    struct starstruck_kernel_stack_backing *backing,
    struct starstruck_vrange_allocator *ranges,
    struct starstruck_pmm *pmm,
    struct starstruck_vmm *vmm,
    uint64_t usable_stack_pages);
extern uint32_t starstruck_rust_kernel_stack_backing_release(
    struct starstruck_kernel_stack_backing *backing,
    struct starstruck_vrange_allocator *ranges,
    struct starstruck_pmm *pmm,
    struct starstruck_vmm *vmm);

void starstruck_kernel_stack_backing_init(
    struct starstruck_kernel_stack_backing *backing)
{
    starstruck_rust_kernel_stack_backing_init(backing);
}

int starstruck_kernel_stack_backing_validate(
    const struct starstruck_kernel_stack_backing *backing,
    const struct starstruck_vrange_allocator *ranges)
{
    return starstruck_rust_kernel_stack_backing_validate(backing, ranges) != 0U;
}

int starstruck_kernel_stack_backing_reserve(
    struct starstruck_kernel_stack_backing *backing,
    struct starstruck_vrange_allocator *ranges,
    struct starstruck_pmm *pmm,
    struct starstruck_vmm *vmm,
    uint64_t usable_stack_pages)
{
    return starstruck_rust_kernel_stack_backing_reserve(
        backing, ranges, pmm, vmm, usable_stack_pages) != 0U;
}

int starstruck_kernel_stack_backing_release(
    struct starstruck_kernel_stack_backing *backing,
    struct starstruck_vrange_allocator *ranges,
    struct starstruck_pmm *pmm,
    struct starstruck_vmm *vmm)
{
    return starstruck_rust_kernel_stack_backing_release(
        backing, ranges, pmm, vmm) != 0U;
}
