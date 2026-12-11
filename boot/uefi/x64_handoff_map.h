#ifndef STARSTRUCK_X64_HANDOFF_MAP_H
#define STARSTRUCK_X64_HANDOFF_MAP_H

#include <stddef.h>
#include <stdint.h>
#include "elf64.h"
#include "x64_paging.h"
#include "x64_stack.h"
#include "pe_sections.h"

#define STARSTRUCK_X64_HANDOFF_MAX_RANGES (STARSTRUCK_ELF64_MAX_SEGMENTS + STARSTRUCK_PE_MAX_SECTIONS + 6U)

struct starstruck_x64_handoff_region {
    uint64_t physical_base;
    uint64_t byte_size;
};

struct starstruck_x64_handoff_inputs {
    const struct starstruck_elf64_plan *kernel_plan;
    const struct starstruck_elf64_loaded_image *loaded_kernel;
    struct starstruck_x64_handoff_region boot_info;
    struct starstruck_x64_handoff_region memory_map;
    struct starstruck_x64_handoff_region frame_metadata;
    struct starstruck_x64_handoff_region page_table_pool;
    struct starstruck_x64_handoff_region framebuffer;
    int has_framebuffer;
    const struct starstruck_x64_map_range *loader_image_ranges;
    size_t loader_image_range_count;
    struct starstruck_x64_stack_layout stack;
};

enum starstruck_x64_handoff_map_status {
    STARSTRUCK_X64_HANDOFF_MAP_OK = 0,
    STARSTRUCK_X64_HANDOFF_MAP_ARGUMENT = 1,
    STARSTRUCK_X64_HANDOFF_MAP_CAPACITY = 2,
    STARSTRUCK_X64_HANDOFF_MAP_KERNEL = 3,
    STARSTRUCK_X64_HANDOFF_MAP_REGION = 4,
    STARSTRUCK_X64_HANDOFF_MAP_OVERLAP = 5
};

/*
 * Derive the exact identity-map ranges required by the initial kernel-entry
 * contract. The leading stack guard page is intentionally omitted.
 *
 * Loader code/data are explicit inputs: callers must obtain their real
 * physical ranges from the UEFI image/transition layout. This helper does not
 * guess linker symbols or assume the entire EFI image has uniform permissions.
 * Output ranges are validated for page alignment, canonical bounds, and overlap.
 */
enum starstruck_x64_handoff_map_status starstruck_x64_handoff_map_build(
    const struct starstruck_x64_handoff_inputs *inputs,
    struct starstruck_x64_map_range *ranges,
    size_t range_capacity,
    size_t *range_count);

#endif
