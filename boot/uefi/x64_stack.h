#ifndef STARSTRUCK_X64_STACK_H
#define STARSTRUCK_X64_STACK_H

#include <stdint.h>

#define STARSTRUCK_X64_STACK_PAGE_SIZE 4096ULL
#define STARSTRUCK_X64_STACK_GUARD_PAGES 1U
#define STARSTRUCK_X64_STACK_MIN_USABLE_PAGES 4U
#define STARSTRUCK_X64_STACK_MAX_USABLE_PAGES 64U
#define STARSTRUCK_X64_CANONICAL_LOWER_LIMIT 0x0000800000000000ULL

struct starstruck_x64_stack_layout {
    uint64_t allocation_base;
    uint64_t allocation_size;
    uint64_t guard_base;
    uint64_t usable_base;
    uint64_t usable_size;
    uint64_t stack_top;
    uint32_t usable_page_count;
};

enum starstruck_x64_stack_result {
    STARSTRUCK_X64_STACK_OK = 0,
    STARSTRUCK_X64_STACK_ARGUMENT = 1,
    STARSTRUCK_X64_STACK_ALIGNMENT = 2,
    STARSTRUCK_X64_STACK_RANGE = 3,
    STARSTRUCK_X64_STACK_LIMIT = 4
};

/*
 * Describe an identity-mapped x86-64 stack allocation.
 * The first page is reserved as an unmapped guard page; callers must ensure
 * the page-table builder does not map it. This helper performs no allocation.
 */
enum starstruck_x64_stack_result starstruck_x64_stack_layout_build(
    uint64_t allocation_base,
    uint32_t allocation_page_count,
    struct starstruck_x64_stack_layout *layout);

#endif
