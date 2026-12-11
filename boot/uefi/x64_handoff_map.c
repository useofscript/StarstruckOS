#include "x64_handoff_map.h"

#define ELF_PF_X 1U
#define ELF_PF_W 2U
#define ELF_PF_R 4U
#define PAGE_SIZE STARSTRUCK_X64_PAGING_PAGE_SIZE

static int valid_region(struct starstruck_x64_handoff_region region)
{
    uint64_t end;
    if (region.physical_base == 0U || region.byte_size == 0U ||
        (region.physical_base % PAGE_SIZE) != 0U ||
        (region.byte_size % PAGE_SIZE) != 0U ||
        region.physical_base >= STARSTRUCK_X64_PAGING_LOWER_CANONICAL_LIMIT ||
        region.byte_size > UINT64_MAX - region.physical_base)
        return 0;
    end = region.physical_base + region.byte_size;
    return end <= STARSTRUCK_X64_PAGING_LOWER_CANONICAL_LIMIT;
}

static int valid_stack(const struct starstruck_x64_stack_layout *stack)
{
    uint64_t allocation_end, usable_end;
    if (stack == 0 || stack->allocation_base == 0U ||
        stack->allocation_size == 0U ||
        (stack->allocation_base % PAGE_SIZE) != 0U ||
        (stack->allocation_size % PAGE_SIZE) != 0U ||
        stack->allocation_base >= STARSTRUCK_X64_PAGING_LOWER_CANONICAL_LIMIT ||
        stack->allocation_size > UINT64_MAX - stack->allocation_base ||
        stack->guard_base > UINT64_MAX - PAGE_SIZE ||
        stack->guard_base != stack->allocation_base ||
        stack->allocation_size < 2U * PAGE_SIZE ||
        stack->usable_base != stack->guard_base + PAGE_SIZE ||
        stack->usable_size == 0U ||
        (stack->usable_size % PAGE_SIZE) != 0U ||
        stack->usable_size > UINT64_MAX - stack->usable_base)
        return 0;
    if (stack->allocation_size != PAGE_SIZE + stack->usable_size ||
        stack->usable_base > UINT64_MAX - stack->usable_size)
        return 0;
    allocation_end = stack->allocation_base + stack->allocation_size;
    usable_end = stack->usable_base + stack->usable_size;
    if (allocation_end != usable_end || stack->stack_top != usable_end ||
        (stack->stack_top & 0xfU) != 0U ||
        allocation_end > STARSTRUCK_X64_PAGING_LOWER_CANONICAL_LIMIT)
        return 0;
    return 1;
}

static int append_region(
    struct starstruck_x64_map_range *ranges,
    size_t capacity,
    size_t *count,
    struct starstruck_x64_handoff_region region,
    uint32_t flags)
{
    if (*count >= capacity || !valid_region(region)) return -1;
    ranges[*count].physical_base = region.physical_base;
    ranges[*count].byte_size = region.byte_size;
    ranges[*count].flags = flags;
    ++(*count);
    return 0;
}

static int append_loader_range(
    struct starstruck_x64_map_range *ranges,
    size_t capacity,
    size_t *count,
    const struct starstruck_x64_map_range *source)
{
    const uint32_t allowed = STARSTRUCK_X64_MAP_READ |
        STARSTRUCK_X64_MAP_WRITE | STARSTRUCK_X64_MAP_EXEC;
    struct starstruck_x64_handoff_region region;

    if (source == 0 || (source->flags & ~allowed) != 0U ||
        (source->flags & STARSTRUCK_X64_MAP_READ) == 0U ||
        (source->flags & (STARSTRUCK_X64_MAP_WRITE | STARSTRUCK_X64_MAP_EXEC)) ==
            (STARSTRUCK_X64_MAP_WRITE | STARSTRUCK_X64_MAP_EXEC))
        return -1;
    region.physical_base = source->physical_base;
    region.byte_size = source->byte_size;
    if (*count >= capacity || !valid_region(region)) return -1;
    ranges[*count] = *source;
    ++(*count);
    return 0;
}

static int ranges_overlap(
    const struct starstruck_x64_map_range *a,
    const struct starstruck_x64_map_range *b)
{
    uint64_t a_end = a->physical_base + a->byte_size;
    uint64_t b_end = b->physical_base + b->byte_size;
    return a->physical_base < b_end && b->physical_base < a_end;
}

enum starstruck_x64_handoff_map_status starstruck_x64_handoff_map_build(
    const struct starstruck_x64_handoff_inputs *inputs,
    struct starstruck_x64_map_range *ranges,
    size_t range_capacity,
    size_t *range_count)
{
    size_t count = 0U, i, j;
    const struct starstruck_elf64_plan *plan;
    const struct starstruck_elf64_loaded_image *loaded;
    struct starstruck_x64_handoff_region region;
    uint32_t flags;
    size_t loader_index;

    if (range_count == 0 || inputs == 0 || ranges == 0 ||
        inputs->kernel_plan == 0 || inputs->loaded_kernel == 0)
        return STARSTRUCK_X64_HANDOFF_MAP_ARGUMENT;
    *range_count = 0U;
    plan = inputs->kernel_plan;
    loaded = inputs->loaded_kernel;
    if (plan->segment_count == 0U ||
        plan->segment_count > STARSTRUCK_ELF64_MAX_SEGMENTS ||
        loaded->segment_count != plan->segment_count)
        return STARSTRUCK_X64_HANDOFF_MAP_KERNEL;
    if (inputs->loader_image_ranges == 0 ||
        inputs->loader_image_range_count == 0U ||
        inputs->loader_image_range_count > STARSTRUCK_PE_MAX_SECTIONS)
        return STARSTRUCK_X64_HANDOFF_MAP_ARGUMENT;
    if (range_capacity < (size_t)plan->segment_count +
            inputs->loader_image_range_count + 4U +
            (inputs->has_framebuffer ? 1U : 0U))
        return STARSTRUCK_X64_HANDOFF_MAP_CAPACITY;

    for (i = 0U; i < plan->segment_count; ++i) {
        const struct starstruck_elf64_segment *source = &plan->segments[i];
        const struct starstruck_elf64_loaded_segment *target = &loaded->segments[i];
        uint64_t pages, bytes;
        if (source->memory_size == 0U ||
            source->memory_size > UINT64_MAX - (PAGE_SIZE - 1U))
            return STARSTRUCK_X64_HANDOFF_MAP_KERNEL;
        pages = (source->memory_size + PAGE_SIZE - 1U) / PAGE_SIZE;
        if (target->physical_address != source->physical_address ||
            target->page_count != pages ||
            (source->flags & ELF_PF_R) == 0U ||
            (source->flags & ~(ELF_PF_R | ELF_PF_W | ELF_PF_X)) != 0U ||
            (source->flags & (ELF_PF_W | ELF_PF_X)) == (ELF_PF_W | ELF_PF_X) ||
            pages > UINT64_MAX / PAGE_SIZE)
            return STARSTRUCK_X64_HANDOFF_MAP_KERNEL;
        bytes = pages * PAGE_SIZE;
        region.physical_base = target->physical_address;
        region.byte_size = bytes;
        flags = STARSTRUCK_X64_MAP_READ;
        if ((source->flags & ELF_PF_W) != 0U) flags |= STARSTRUCK_X64_MAP_WRITE;
        if ((source->flags & ELF_PF_X) != 0U) flags |= STARSTRUCK_X64_MAP_EXEC;
        if (append_region(ranges, range_capacity, &count, region, flags) != 0)
            return STARSTRUCK_X64_HANDOFF_MAP_REGION;
    }

    if (append_region(ranges, range_capacity, &count, inputs->boot_info,
            STARSTRUCK_X64_MAP_READ) != 0 ||
        append_region(ranges, range_capacity, &count, inputs->memory_map,
            STARSTRUCK_X64_MAP_READ) != 0 ||
        append_region(ranges, range_capacity, &count, inputs->frame_metadata,
            STARSTRUCK_X64_MAP_READ | STARSTRUCK_X64_MAP_WRITE) != 0 ||
        !valid_region(inputs->page_table_pool))
        return STARSTRUCK_X64_HANDOFF_MAP_REGION;

    if (inputs->has_framebuffer) {
        if (append_region(ranges, range_capacity, &count, inputs->framebuffer,
                STARSTRUCK_X64_MAP_READ | STARSTRUCK_X64_MAP_WRITE) != 0)
            return STARSTRUCK_X64_HANDOFF_MAP_REGION;
    }

    for (loader_index = 0U;
         loader_index < inputs->loader_image_range_count; ++loader_index) {
        if (append_loader_range(ranges, range_capacity, &count,
                &inputs->loader_image_ranges[loader_index]) != 0)
            return STARSTRUCK_X64_HANDOFF_MAP_REGION;
    }

    if (!valid_stack(&inputs->stack))
        return STARSTRUCK_X64_HANDOFF_MAP_REGION;
    region.physical_base = inputs->stack.usable_base;
    region.byte_size = inputs->stack.usable_size;
    if (append_region(ranges, range_capacity, &count, region,
            STARSTRUCK_X64_MAP_READ | STARSTRUCK_X64_MAP_WRITE) != 0)
        return STARSTRUCK_X64_HANDOFF_MAP_REGION;

    for (i = 0U; i < count; ++i) {
        struct starstruck_x64_map_range pool_range;
        pool_range.physical_base = inputs->page_table_pool.physical_base;
        pool_range.byte_size = inputs->page_table_pool.byte_size;
        pool_range.flags = STARSTRUCK_X64_MAP_READ | STARSTRUCK_X64_MAP_WRITE;
        if (ranges_overlap(&ranges[i], &pool_range))
            return STARSTRUCK_X64_HANDOFF_MAP_OVERLAP;
        for (j = 0U; j < i; ++j) {
            if (ranges_overlap(&ranges[i], &ranges[j]))
                return STARSTRUCK_X64_HANDOFF_MAP_OVERLAP;
        }
    }
    *range_count = count;
    return STARSTRUCK_X64_HANDOFF_MAP_OK;
}
