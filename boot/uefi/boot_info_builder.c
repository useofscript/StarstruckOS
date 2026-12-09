#include "boot_info_builder.h"

#define STARSTRUCK_BOOT_INFO_MAX_MEMORY_MAP_ENTRIES 256U
#define STARSTRUCK_BOOT_INFO_PAGE_SIZE 4096ULL

enum starstruck_boot_info_build_result starstruck_boot_info_build_uefi(
    struct starstruck_boot_info *info,
    uint64_t kernel_physical_base,
    uint64_t kernel_size,
    uint64_t kernel_entry,
    uint64_t memory_map_physical_address,
    uint32_t memory_map_count)
{
    uint8_t *bytes;
    size_t i;
    uint64_t kernel_end;

    if (info == NULL) {
        return STARSTRUCK_BOOT_INFO_BUILD_ARGUMENT;
    }
    if (memory_map_count == 0U) {
        return STARSTRUCK_BOOT_INFO_BUILD_ARGUMENT;
    }
    if (memory_map_count > STARSTRUCK_BOOT_INFO_MAX_MEMORY_MAP_ENTRIES) {
        return STARSTRUCK_BOOT_INFO_BUILD_LIMIT;
    }
    if (kernel_size == 0U || memory_map_physical_address == 0U) {
        return STARSTRUCK_BOOT_INFO_BUILD_ARGUMENT;
    }
    if ((memory_map_physical_address % STARSTRUCK_BOOT_INFO_PAGE_SIZE) != 0U ||
        (kernel_physical_base % STARSTRUCK_BOOT_INFO_PAGE_SIZE) != 0U ||
        kernel_physical_base > UINT64_MAX - kernel_size) {
        return STARSTRUCK_BOOT_INFO_BUILD_RANGE;
    }

    kernel_end = kernel_physical_base + kernel_size;
    if (kernel_entry < kernel_physical_base || kernel_entry >= kernel_end) {
        return STARSTRUCK_BOOT_INFO_BUILD_RANGE;
    }

    bytes = (uint8_t *)info;
    for (i = 0U; i < sizeof(*info); ++i) {
        bytes[i] = 0U;
    }

    info->version = STARSTRUCK_BOOT_INFO_VERSION;
    info->structure_size = (uint32_t)sizeof(*info);
    info->flags = STARSTRUCK_BOOT_FLAG_UEFI;
    info->boot_mode = STARSTRUCK_BOOT_MODE_UEFI;
    info->kernel_physical_base = kernel_physical_base;
    info->kernel_size = kernel_size;
    info->kernel_entry = kernel_entry;
    info->memory_map_physical_address = memory_map_physical_address;
    info->memory_map_entry_size = (uint32_t)sizeof(struct starstruck_memory_map_entry);
    info->memory_map_entry_count = memory_map_count;

    return STARSTRUCK_BOOT_INFO_BUILD_OK;
}
