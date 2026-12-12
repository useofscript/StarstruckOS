#ifndef STARSTRUCK_BOOT_INFO_BUILDER_H
#define STARSTRUCK_BOOT_INFO_BUILDER_H

#include <stddef.h>
#include <stdint.h>
#include "../include/boot_info.h"

enum starstruck_boot_info_build_result {
    STARSTRUCK_BOOT_INFO_BUILD_OK = 0,
    STARSTRUCK_BOOT_INFO_BUILD_ARGUMENT = 1,
    STARSTRUCK_BOOT_INFO_BUILD_RANGE = 2,
    STARSTRUCK_BOOT_INFO_BUILD_LIMIT = 3
};

/*
 * Initialize the fixed-width UEFI handoff record.
 * memory_map_physical_address must refer to caller-owned, persistent storage
 * containing memory_map_count normalized entries. This function does not
 * allocate memory, copy the map, or transfer control to the kernel.
 */
enum starstruck_boot_info_build_result starstruck_boot_info_build_uefi(
    struct starstruck_boot_info *info,
    uint64_t kernel_physical_base,
    uint64_t kernel_size,
    uint64_t kernel_entry,
    uint64_t memory_map_physical_address,
    uint32_t memory_map_count,
    uint64_t frame_metadata_physical_base,
    uint64_t frame_metadata_size,
    uint64_t frame_metadata_capacity,
    uint64_t kernel_stack_physical_base,
    uint64_t kernel_stack_size);

#endif
