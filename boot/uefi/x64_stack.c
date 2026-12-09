#include "x64_stack.h"

enum starstruck_x64_stack_result starstruck_x64_stack_layout_build(
    uint64_t allocation_base,
    uint32_t allocation_page_count,
    struct starstruck_x64_stack_layout *layout)
{
    uint64_t allocation_size;
    uint64_t allocation_end;
    uint32_t usable_pages;

    if (layout == 0) return STARSTRUCK_X64_STACK_ARGUMENT;
    {
        unsigned char *bytes = (unsigned char *)layout;
        unsigned long i;
        for (i = 0; i < sizeof(*layout); ++i) bytes[i] = 0;
    }
    if (allocation_page_count <= STARSTRUCK_X64_STACK_GUARD_PAGES)
        return STARSTRUCK_X64_STACK_ARGUMENT;
    usable_pages = allocation_page_count - STARSTRUCK_X64_STACK_GUARD_PAGES;
    if (usable_pages < STARSTRUCK_X64_STACK_MIN_USABLE_PAGES)
        return STARSTRUCK_X64_STACK_LIMIT;
    if (usable_pages > STARSTRUCK_X64_STACK_MAX_USABLE_PAGES)
        return STARSTRUCK_X64_STACK_LIMIT;
    if ((allocation_base % STARSTRUCK_X64_STACK_PAGE_SIZE) != 0)
        return STARSTRUCK_X64_STACK_ALIGNMENT;
    if ((uint64_t)allocation_page_count >
        UINT64_MAX / STARSTRUCK_X64_STACK_PAGE_SIZE)
        return STARSTRUCK_X64_STACK_RANGE;

    allocation_size = (uint64_t)allocation_page_count *
                      STARSTRUCK_X64_STACK_PAGE_SIZE;
    if (allocation_base > UINT64_MAX - allocation_size)
        return STARSTRUCK_X64_STACK_RANGE;
    allocation_end = allocation_base + allocation_size;
    if (allocation_end >= STARSTRUCK_X64_CANONICAL_LOWER_LIMIT)
        return STARSTRUCK_X64_STACK_RANGE;

    layout->allocation_base = allocation_base;
    layout->allocation_size = allocation_size;
    layout->guard_base = allocation_base;
    layout->usable_base = allocation_base + STARSTRUCK_X64_STACK_PAGE_SIZE;
    layout->usable_size = (uint64_t)usable_pages *
                          STARSTRUCK_X64_STACK_PAGE_SIZE;
    layout->stack_top = allocation_end & ~0xFULL;
    layout->usable_page_count = usable_pages;
    return STARSTRUCK_X64_STACK_OK;
}
