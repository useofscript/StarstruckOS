#include "x64_handoff_map.h"

#include <assert.h>
#include <stdio.h>

#define PAGE 4096ULL

static struct starstruck_x64_map_range test_loader_ranges[2];
static uint8_t test_table_pool[16U * PAGE] __attribute__((aligned(4096)));

static struct starstruck_x64_handoff_inputs valid_inputs(void)
{
    struct starstruck_x64_handoff_inputs in = {0};
    static struct starstruck_elf64_plan plan;
    static struct starstruck_elf64_loaded_image loaded;
    plan.segment_count = 2U;
    plan.segments[0].physical_address = 0x200000ULL;
    plan.segments[0].memory_size = 0x1800ULL;
    plan.segments[0].flags = 5U; /* PF_R | PF_X */
    plan.segments[1].physical_address = 0x203000ULL;
    plan.segments[1].memory_size = 0x1000ULL;
    plan.segments[1].flags = 6U; /* PF_R | PF_W */
    loaded.segment_count = 2U;
    loaded.segments[0].physical_address = 0x200000ULL;
    loaded.segments[0].page_count = 2U;
    loaded.segments[1].physical_address = 0x203000ULL;
    loaded.segments[1].page_count = 1U;
    in.kernel_plan = &plan;
    in.loaded_kernel = &loaded;
    in.boot_info = (struct starstruck_x64_handoff_region){0x300000ULL, PAGE};
    in.memory_map = (struct starstruck_x64_handoff_region){0x301000ULL, 2U * PAGE};
    in.frame_metadata = (struct starstruck_x64_handoff_region){0x303000ULL, 4U * PAGE};
    in.page_table_pool = (struct starstruck_x64_handoff_region){0x400000ULL, 16U * PAGE};
    test_loader_ranges[0] = (struct starstruck_x64_map_range){0x500000ULL, PAGE, STARSTRUCK_X64_MAP_READ | STARSTRUCK_X64_MAP_EXEC};
    test_loader_ranges[1] = (struct starstruck_x64_map_range){0x510000ULL, PAGE, STARSTRUCK_X64_MAP_READ | STARSTRUCK_X64_MAP_WRITE};
    in.loader_image_ranges = test_loader_ranges;
    in.loader_image_range_count = 2U;
    in.stack = (struct starstruck_x64_stack_layout){
        0x600000ULL, 17U * PAGE, 0x600000ULL, 0x601000ULL,
        16U * PAGE, 0x611000ULL, 16U
    };
    return in;
}

static void test_mapping_plan_and_guard_hole(void)
{
    struct starstruck_x64_handoff_inputs in = valid_inputs();
    struct starstruck_x64_map_range ranges[STARSTRUCK_X64_HANDOFF_MAX_RANGES];
    size_t count = 0U;
    test_loader_ranges[1].physical_base = 0x300000ULL;
    assert(starstruck_x64_handoff_map_build(&in, ranges,
        STARSTRUCK_X64_HANDOFF_MAX_RANGES, &count) ==
        STARSTRUCK_X64_HANDOFF_MAP_OVERLAP);
    test_loader_ranges[1].physical_base = 0x510000ULL;
    assert(starstruck_x64_handoff_map_build(&in, ranges,
        STARSTRUCK_X64_HANDOFF_MAX_RANGES, &count) ==
        STARSTRUCK_X64_HANDOFF_MAP_OK);
    assert(count == 9U);
    assert(ranges[0].physical_base == 0x200000ULL);
    assert(ranges[0].byte_size == 2U * PAGE);
    assert(ranges[0].flags == (STARSTRUCK_X64_MAP_READ | STARSTRUCK_X64_MAP_EXEC));
    assert(ranges[1].flags == (STARSTRUCK_X64_MAP_READ | STARSTRUCK_X64_MAP_WRITE));
    assert(ranges[4].physical_base == 0x303000ULL);
    assert(ranges[5].byte_size == 4U * PAGE);
    assert(ranges[5].flags == (STARSTRUCK_X64_MAP_READ | STARSTRUCK_X64_MAP_WRITE));
    assert(ranges[5].physical_base == 0x500000ULL);
    assert(ranges[5].flags == (STARSTRUCK_X64_MAP_READ | STARSTRUCK_X64_MAP_EXEC));
    assert(ranges[6].physical_base == 0x510000ULL);
    assert(ranges[6].flags == (STARSTRUCK_X64_MAP_READ | STARSTRUCK_X64_MAP_WRITE));
    assert(ranges[7].physical_base == 0x601000ULL);
    assert(ranges[7].byte_size == 16U * PAGE);
    {
        struct starstruck_x64_paging_result paging_result;
        assert(starstruck_x64_paging_build(test_table_pool,
            in.page_table_pool.physical_base,
            (uint32_t)(in.page_table_pool.byte_size / PAGE),
            ranges, count, &paging_result) == STARSTRUCK_X64_PAGING_OK);
        assert(paging_result.root_physical_address == in.page_table_pool.physical_base);
        assert(paging_result.pages_used > 0U);
        assert(paging_result.pages_used <= paging_result.pages_available);
    }
}

static void test_optional_framebuffer_mapping(void)
{
    struct starstruck_x64_handoff_inputs in = valid_inputs();
    struct starstruck_x64_map_range ranges[STARSTRUCK_X64_HANDOFF_MAX_RANGES];
    size_t count = 0U;
    in.has_framebuffer = 1;
    in.framebuffer = (struct starstruck_x64_handoff_region){0x700000ULL, 4U * PAGE};
    assert(starstruck_x64_handoff_map_build(&in, ranges,
        STARSTRUCK_X64_HANDOFF_MAX_RANGES, &count) == STARSTRUCK_X64_HANDOFF_MAP_OK);
    assert(count == 8U);
    assert(ranges[5].physical_base == 0x700000ULL);
    assert(ranges[4].byte_size == 4U * PAGE);
    assert(ranges[4].flags == (STARSTRUCK_X64_MAP_READ | STARSTRUCK_X64_MAP_WRITE));

    in.framebuffer.physical_base = in.boot_info.physical_base;
    assert(starstruck_x64_handoff_map_build(&in, ranges,
        STARSTRUCK_X64_HANDOFF_MAX_RANGES, &count) ==
        STARSTRUCK_X64_HANDOFF_MAP_OVERLAP);
}

static void test_reject_bad_kernel_and_regions(void)
{
    struct starstruck_x64_handoff_inputs in = valid_inputs();
    struct starstruck_x64_map_range ranges[STARSTRUCK_X64_HANDOFF_MAX_RANGES];
    size_t count = 0U;
    struct starstruck_elf64_loaded_image loaded;
    struct starstruck_elf64_plan plan;

    loaded = *in.loaded_kernel;
    loaded.segments[0].page_count = 1U;
    in.loaded_kernel = &loaded;
    assert(starstruck_x64_handoff_map_build(&in, ranges,
        STARSTRUCK_X64_HANDOFF_MAX_RANGES, &count) ==
        STARSTRUCK_X64_HANDOFF_MAP_KERNEL);

    in = valid_inputs();

    plan = *in.kernel_plan;
    plan.segments[1].flags = 7U;
    in.kernel_plan = &plan;
    assert(starstruck_x64_handoff_map_build(&in, ranges,
        STARSTRUCK_X64_HANDOFF_MAX_RANGES, &count) ==
        STARSTRUCK_X64_HANDOFF_MAP_KERNEL);

    in = valid_inputs();
    in.boot_info.byte_size = 0U;
    assert(starstruck_x64_handoff_map_build(&in, ranges,
        STARSTRUCK_X64_HANDOFF_MAX_RANGES, &count) ==
        STARSTRUCK_X64_HANDOFF_MAP_REGION);

    in = valid_inputs();
    in.frame_metadata.physical_base = in.boot_info.physical_base;
    assert(starstruck_x64_handoff_map_build(&in, ranges,
        STARSTRUCK_X64_HANDOFF_MAX_RANGES, &count) ==
        STARSTRUCK_X64_HANDOFF_MAP_OVERLAP);

    in = valid_inputs();
    in.stack.usable_base = in.stack.guard_base;
    assert(starstruck_x64_handoff_map_build(&in, ranges,
        STARSTRUCK_X64_HANDOFF_MAX_RANGES, &count) ==
        STARSTRUCK_X64_HANDOFF_MAP_REGION);
}

static void test_capacity_and_arguments(void)
{
    struct starstruck_x64_handoff_inputs in = valid_inputs();
    struct starstruck_x64_map_range ranges[STARSTRUCK_X64_HANDOFF_MAX_RANGES];
    size_t count = 0U;
    assert(starstruck_x64_handoff_map_build(&in, ranges, 6U, &count) ==
        STARSTRUCK_X64_HANDOFF_MAP_CAPACITY);
    test_loader_ranges[0].flags |= STARSTRUCK_X64_MAP_WRITE;
    assert(starstruck_x64_handoff_map_build(&in, ranges,
        STARSTRUCK_X64_HANDOFF_MAX_RANGES, &count) ==
        STARSTRUCK_X64_HANDOFF_MAP_REGION);
    test_loader_ranges[0].flags = STARSTRUCK_X64_MAP_READ | STARSTRUCK_X64_MAP_EXEC;
    assert(starstruck_x64_handoff_map_build(&in, ranges,
        STARSTRUCK_X64_HANDOFF_MAX_RANGES, 0) ==
        STARSTRUCK_X64_HANDOFF_MAP_ARGUMENT);
}

int main(void)
{
    test_mapping_plan_and_guard_hole();
    test_optional_framebuffer_mapping();
    test_reject_bad_kernel_and_regions();
    test_capacity_and_arguments();
    puts("x86-64 handoff mapping plan tests passed.");
    return 0;
}
