#include "boot_info_builder.h"

#define STARSTRUCK_BOOT_INFO_MAX_MEMORY_MAP_ENTRIES 256U
#define STARSTRUCK_BOOT_INFO_PAGE_SIZE 4096ULL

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
    uint64_t kernel_stack_size)
{
    uint8_t *bytes;
    size_t i;
    uint64_t kernel_end, metadata_end, map_bytes, map_end, stack_end, guard_base;
    uint64_t metadata_required_bytes;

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
        frame_metadata_physical_base == 0U ||
        (frame_metadata_physical_base % STARSTRUCK_BOOT_INFO_PAGE_SIZE) != 0U ||
        frame_metadata_size == 0U ||
        (frame_metadata_size % STARSTRUCK_BOOT_INFO_PAGE_SIZE) != 0U ||
        frame_metadata_capacity == 0U ||
        frame_metadata_capacity > UINT64_MAX / 8U ||
        kernel_physical_base > UINT64_MAX - kernel_size ||
        kernel_stack_physical_base < STARSTRUCK_BOOT_INFO_PAGE_SIZE ||
        (kernel_stack_physical_base % STARSTRUCK_BOOT_INFO_PAGE_SIZE) != 0U ||
        kernel_stack_size < 4U * STARSTRUCK_BOOT_INFO_PAGE_SIZE ||
        (kernel_stack_size % STARSTRUCK_BOOT_INFO_PAGE_SIZE) != 0U ||
        kernel_stack_size > UINT64_MAX - kernel_stack_physical_base) {
        return STARSTRUCK_BOOT_INFO_BUILD_RANGE;
    }

    metadata_required_bytes = frame_metadata_capacity * 8U;
    if (metadata_required_bytes > frame_metadata_size ||
        frame_metadata_size > UINT64_MAX - frame_metadata_physical_base)
        return STARSTRUCK_BOOT_INFO_BUILD_RANGE;

    kernel_end = kernel_physical_base + kernel_size;
    metadata_end = frame_metadata_physical_base + frame_metadata_size;
    stack_end = kernel_stack_physical_base + kernel_stack_size;
    guard_base = kernel_stack_physical_base - STARSTRUCK_BOOT_INFO_PAGE_SIZE;
    if (memory_map_count > UINT64_MAX / sizeof(struct starstruck_memory_map_entry))
        return STARSTRUCK_BOOT_INFO_BUILD_RANGE;
    map_bytes = (uint64_t)memory_map_count * sizeof(struct starstruck_memory_map_entry);
    if (map_bytes > UINT64_MAX - memory_map_physical_address)
        return STARSTRUCK_BOOT_INFO_BUILD_RANGE;
    map_end = memory_map_physical_address + map_bytes;
    if (stack_end > 0x0000800000000000ULL ||
        (guard_base < kernel_end && kernel_physical_base < stack_end) ||
        (guard_base < metadata_end && frame_metadata_physical_base < stack_end) ||
        (guard_base < map_end && memory_map_physical_address < stack_end))
        return STARSTRUCK_BOOT_INFO_BUILD_RANGE;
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
    info->frame_metadata_physical_base = frame_metadata_physical_base;
    info->frame_metadata_size = frame_metadata_size;
    info->frame_metadata_capacity = frame_metadata_capacity;
    info->kernel_stack_physical_base = kernel_stack_physical_base;
    info->kernel_stack_size = kernel_stack_size;

    return STARSTRUCK_BOOT_INFO_BUILD_OK;
}
