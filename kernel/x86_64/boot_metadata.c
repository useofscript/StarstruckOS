#include "boot_metadata.h"

#define BOOT_METADATA_PAGE_SIZE 4096ULL
#define BOOT_METADATA_CANONICAL_LIMIT 0x0000800000000000ULL

static int checked_range(
    uint64_t base,
    uint64_t size,
    uint64_t *end_out)
{
    if (end_out == NULL || base < BOOT_METADATA_PAGE_SIZE || size == 0U ||
        base >= BOOT_METADATA_CANONICAL_LIMIT ||
        size > UINT64_MAX - base)
        return 0;
    *end_out = base + size;
    return *end_out <= BOOT_METADATA_CANONICAL_LIMIT;
}

static int ranges_overlap(
    uint64_t left_base,
    uint64_t left_end,
    uint64_t right_base,
    uint64_t right_end)
{
    return left_base < right_end && right_base < left_end;
}

static int reserved_range_covered(
    const struct starstruck_memory_map_entry *entries,
    size_t entry_count,
    uint64_t base,
    uint64_t end)
{
    uint64_t cursor = base, previous_end = 0U;
    size_t i;
    for (i = 0U; i < entry_count && cursor < end; ++i) {
        uint64_t bytes, entry_end;
        if (entries[i].page_count > UINT64_MAX / BOOT_METADATA_PAGE_SIZE)
            return 0;
        bytes = entries[i].page_count * BOOT_METADATA_PAGE_SIZE;
        if (bytes > UINT64_MAX - entries[i].physical_base)
            return 0;
        entry_end = entries[i].physical_base + bytes;
        if (i != 0U && entries[i].physical_base < previous_end)
            return 0;
        previous_end = entry_end;
        if (entry_end <= cursor)
            continue;
        if (entries[i].physical_base > cursor ||
            entries[i].type != STARSTRUCK_MEMORY_RESERVED)
            return 0;
        cursor = entry_end < end ? entry_end : end;
    }
    return cursor == end;
}

static int optional_range_valid(uint64_t base, uint64_t size, uint64_t *end_out)
{
    if (base == 0U && size == 0U) {
        *end_out = 0U;
        return 1;
    }
    return checked_range(base, size, end_out);
}

int starstruck_boot_metadata_validate(
    const struct starstruck_boot_info *info,
    const struct starstruck_memory_map_entry *entries,
    size_t entry_count,
    uint64_t boot_info_physical_address)
{
    uint64_t metadata_end, kernel_end, map_bytes, map_end, info_end;
    uint64_t framebuffer_end = 0U, initrd_end, command_line_end;
    uint64_t stack_end, guard_base;
    uint64_t bootloader_name_end, recovery_end;
    uint64_t usable_frames = 0U;
    uint64_t cursor;
    size_t i;

    if (info == NULL || entries == NULL || entry_count == 0U ||
        entry_count != info->memory_map_entry_count ||
        info->structure_size < sizeof(*info) ||
        info->structure_size > BOOT_METADATA_PAGE_SIZE ||
        info->memory_map_entry_size != sizeof(*entries) ||
        boot_info_physical_address < BOOT_METADATA_PAGE_SIZE ||
        boot_info_physical_address >= BOOT_METADATA_CANONICAL_LIMIT ||
        (boot_info_physical_address & (BOOT_METADATA_PAGE_SIZE - 1U)) != 0U ||
        info->structure_size > UINT64_MAX - boot_info_physical_address)
        return 0;

    if (info->frame_metadata_physical_base == 0U ||
        (info->frame_metadata_physical_base &
            (BOOT_METADATA_PAGE_SIZE - 1U)) != 0U ||
        info->frame_metadata_size == 0U ||
        (info->frame_metadata_size & (BOOT_METADATA_PAGE_SIZE - 1U)) != 0U ||
        info->frame_metadata_capacity == 0U ||
        info->frame_metadata_capacity >
            UINT64_MAX / STARSTRUCK_BOOT_FRAME_METADATA_RECORD_SIZE ||
        info->frame_metadata_capacity *
            STARSTRUCK_BOOT_FRAME_METADATA_RECORD_SIZE > info->frame_metadata_size ||
        !checked_range(info->frame_metadata_physical_base,
            info->frame_metadata_size, &metadata_end))
        return 0;

    if (info->kernel_stack_physical_base < BOOT_METADATA_PAGE_SIZE ||
        (info->kernel_stack_physical_base & (BOOT_METADATA_PAGE_SIZE - 1U)) != 0U ||
        info->kernel_stack_size < 4U * BOOT_METADATA_PAGE_SIZE ||
        (info->kernel_stack_size & (BOOT_METADATA_PAGE_SIZE - 1U)) != 0U ||
        !checked_range(info->kernel_stack_physical_base,
            info->kernel_stack_size, &stack_end))
        return 0;
    guard_base = info->kernel_stack_physical_base - BOOT_METADATA_PAGE_SIZE;

    if (info->kernel_physical_base == 0U ||
        (info->kernel_physical_base & (BOOT_METADATA_PAGE_SIZE - 1U)) != 0U ||
        info->kernel_size == 0U ||
        (info->kernel_size & (BOOT_METADATA_PAGE_SIZE - 1U)) != 0U ||
        !checked_range(info->kernel_physical_base, info->kernel_size, &kernel_end))
        return 0;

    if (entry_count > UINT64_MAX / info->memory_map_entry_size)
        return 0;
    map_bytes = (uint64_t)entry_count * info->memory_map_entry_size;
    if (!checked_range(info->memory_map_physical_address, map_bytes, &map_end))
        return 0;
    info_end = boot_info_physical_address + info->structure_size;
    if (info_end > BOOT_METADATA_CANONICAL_LIMIT)
        return 0;

    if ((info->flags & STARSTRUCK_BOOT_FLAG_FRAMEBUFFER) != 0U) {
        if (!checked_range(info->framebuffer.physical_base,
                info->framebuffer.byte_size, &framebuffer_end))
            return 0;
    }

    if (!optional_range_valid(info->initrd_physical_base,
            info->initrd_size, &initrd_end) ||
        !optional_range_valid(info->command_line_physical_address,
            info->command_line_size, &command_line_end) ||
        !optional_range_valid(info->bootloader_name_physical_address,
            info->bootloader_name_size, &bootloader_name_end) ||
        !optional_range_valid(info->recovery_info_physical_address,
            info->recovery_info_size, &recovery_end))
        return 0;

    if (!reserved_range_covered(entries, entry_count, guard_base, stack_end))
        return 0;

    if (ranges_overlap(guard_base, stack_end,
            info->kernel_physical_base, kernel_end) ||
        ranges_overlap(guard_base, stack_end,
            info->frame_metadata_physical_base, metadata_end) ||
        ranges_overlap(guard_base, stack_end,
            info->memory_map_physical_address, map_end) ||
        ranges_overlap(guard_base, stack_end,
            boot_info_physical_address, info_end) ||
        (framebuffer_end != 0U &&
         ranges_overlap(guard_base, stack_end,
            info->framebuffer.physical_base, framebuffer_end)) ||
        (initrd_end != 0U &&
         ranges_overlap(guard_base, stack_end,
            info->initrd_physical_base, initrd_end)) ||
        (command_line_end != 0U &&
         ranges_overlap(guard_base, stack_end,
            info->command_line_physical_address, command_line_end)) ||
        (bootloader_name_end != 0U &&
         ranges_overlap(guard_base, stack_end,
            info->bootloader_name_physical_address, bootloader_name_end)) ||
        (recovery_end != 0U &&
         ranges_overlap(guard_base, stack_end,
            info->recovery_info_physical_address, recovery_end)))
        return 0;

    if (ranges_overlap(info->frame_metadata_physical_base, metadata_end,
            info->kernel_physical_base, kernel_end) ||
        ranges_overlap(info->frame_metadata_physical_base, metadata_end,
            info->memory_map_physical_address, map_end) ||
        ranges_overlap(info->frame_metadata_physical_base, metadata_end,
            boot_info_physical_address, info_end) ||
        (framebuffer_end != 0U &&
         ranges_overlap(info->frame_metadata_physical_base, metadata_end,
            info->framebuffer.physical_base, framebuffer_end)) ||
        (initrd_end != 0U &&
         ranges_overlap(info->frame_metadata_physical_base, metadata_end,
            info->initrd_physical_base, initrd_end)) ||
        (command_line_end != 0U &&
         ranges_overlap(info->frame_metadata_physical_base, metadata_end,
            info->command_line_physical_address, command_line_end)) ||
        (bootloader_name_end != 0U &&
         ranges_overlap(info->frame_metadata_physical_base, metadata_end,
            info->bootloader_name_physical_address, bootloader_name_end)) ||
        (recovery_end != 0U &&
         ranges_overlap(info->frame_metadata_physical_base, metadata_end,
            info->recovery_info_physical_address, recovery_end)))
        return 0;

    cursor = info->frame_metadata_physical_base;
    for (i = 0U; i < entry_count; ++i) {
        const struct starstruck_memory_map_entry *entry = &entries[i];
        uint64_t bytes, end;

        if (entry->physical_base >= BOOT_METADATA_CANONICAL_LIMIT ||
            (entry->physical_base & (BOOT_METADATA_PAGE_SIZE - 1U)) != 0U ||
            entry->page_count == 0U ||
            entry->page_count > UINT64_MAX / BOOT_METADATA_PAGE_SIZE)
            return 0;
        bytes = entry->page_count * BOOT_METADATA_PAGE_SIZE;
        if (bytes > UINT64_MAX - entry->physical_base)
            return 0;
        end = entry->physical_base + bytes;
        if (end > BOOT_METADATA_CANONICAL_LIMIT)
            return 0;

        if (entry->type == STARSTRUCK_MEMORY_USABLE ||
            entry->type == STARSTRUCK_MEMORY_BOOTLOADER_RECLAIMABLE) {
            if (entry->page_count > UINT64_MAX - usable_frames)
                return 0;
            usable_frames += entry->page_count;
        }

        if (end <= cursor || entry->physical_base >= metadata_end)
            continue;
        if (entry->physical_base > cursor ||
            entry->type == STARSTRUCK_MEMORY_USABLE ||
            entry->type == STARSTRUCK_MEMORY_BOOTLOADER_RECLAIMABLE)
            return 0;
        cursor = end < metadata_end ? end : metadata_end;
    }

    return cursor == metadata_end &&
        info->frame_metadata_capacity >= usable_frames;
}
