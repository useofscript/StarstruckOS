#ifndef STARSTRUCK_X64_KERNEL_STACK_H
#define STARSTRUCK_X64_KERNEL_STACK_H

#include <stdint.h>

#include "virtual_range.h"

#define STARSTRUCK_KERNEL_STACK_PAGE_SIZE 4096ULL
#define STARSTRUCK_KERNEL_STACK_MIN_PAGES 4ULL
#define STARSTRUCK_KERNEL_STACK_MAX_PAGES 64ULL
#define STARSTRUCK_KERNEL_STACK_GUARD_PAGES 2ULL
#define STARSTRUCK_KERNEL_STACK_LOWER_LIMIT 0x0000800000000000ULL

/*
 * Virtual reservation for a future kernel stack. The first and last pages
 * are guard reservations and must remain unmapped. Physical backing is
 * deliberately managed by a later layer.
 */
struct starstruck_kernel_stack {
    uint64_t reservation_base;
    uint64_t reservation_pages;
    uint64_t stack_base;
    uint64_t stack_size;
};

int starstruck_kernel_stack_reserve(
    struct starstruck_kernel_stack *stack,
    struct starstruck_vrange_allocator *ranges,
    uint64_t usable_stack_pages);

int starstruck_kernel_stack_release(
    struct starstruck_kernel_stack *stack,
    struct starstruck_vrange_allocator *ranges);

int starstruck_kernel_stack_validate(
    const struct starstruck_kernel_stack *stack,
    const struct starstruck_vrange_allocator *ranges);

#endif
