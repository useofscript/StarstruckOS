#include "virtual_range.h"

extern uint32_t starstruck_rust_vrange_init(
    struct starstruck_vrange_allocator *allocator,
    uint64_t virtual_base,
    uint64_t byte_size);
extern uint32_t starstruck_rust_vrange_alloc(
    struct starstruck_vrange_allocator *allocator,
    uint64_t page_count,
    uint64_t *virtual_base_out);
extern uint32_t starstruck_rust_vrange_free(
    struct starstruck_vrange_allocator *allocator,
    uint64_t virtual_base,
    uint64_t page_count);
extern uint32_t starstruck_rust_vrange_validate(
    const struct starstruck_vrange_allocator *allocator);

int starstruck_vrange_init(
    struct starstruck_vrange_allocator *allocator,
    uint64_t virtual_base,
    uint64_t byte_size)
{
    return starstruck_rust_vrange_init(allocator, virtual_base, byte_size) != 0U;
}

int starstruck_vrange_alloc(
    struct starstruck_vrange_allocator *allocator,
    uint64_t page_count,
    uint64_t *virtual_base_out)
{
    return starstruck_rust_vrange_alloc(allocator, page_count, virtual_base_out) != 0U;
}

int starstruck_vrange_free(
    struct starstruck_vrange_allocator *allocator,
    uint64_t virtual_base,
    uint64_t page_count)
{
    return starstruck_rust_vrange_free(allocator, virtual_base, page_count) != 0U;
}

int starstruck_vrange_validate(
    const struct starstruck_vrange_allocator *allocator)
{
    return starstruck_rust_vrange_validate(allocator) != 0U;
}
