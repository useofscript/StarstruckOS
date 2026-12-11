#include <stdint.h>

#include "pmm_boot.h"

#define STARSTRUCK_PMM_BOOT_CANONICAL_LIMIT 0x0000800000000000ULL

static int add_reservation(
    struct starstruck_pmm_reservation *reservations,
    size_t *count,
    uint64_t base,
    uint64_t size)
{
    if (size == 0U)
        return base == 0U;
    if (base == 0U || base >= STARSTRUCK_PMM_BOOT_CANONICAL_LIMIT ||
        size > UINT64_MAX - base ||
        base + size > STARSTRUCK_PMM_BOOT_CANONICAL_LIMIT ||
        *count >= STARSTRUCK_PMM_MAX_RESERVATIONS)
        return 0;

    reservations[*count].physical_base = base;
    reservations[*count].byte_size = size;
    ++(*count);
    return 1;
}

static int add_optional_reservation(
    struct starstruck_pmm_reservation *reservations,
    size_t *count,
    uint64_t base,
    uint64_t size)
{
    if (base == 0U && size == 0U)
        return 1;
    return add_reservation(reservations, count, base, size);
}

int starstruck_pmm_bootstrap_with_metadata(
    struct starstruck_pmm *pmm,
    const struct starstruck_boot_info *info,
    const struct starstruck_memory_map_entry *entries,
    struct starstruck_pmm_frame_metadata *metadata_buffer)
{
    struct starstruck_pmm_reservation reservations[STARSTRUCK_PMM_MAX_RESERVATIONS];
    uint64_t map_bytes;
    uint64_t usable_frames = 0U;
    size_t i;
    size_t reservation_count = 0U;

    if (pmm == NULL || info == NULL || entries == NULL || metadata_buffer == NULL ||
        info->version != STARSTRUCK_BOOT_INFO_VERSION ||
        info->structure_size < sizeof(*info) ||
        info->memory_map_entry_size != sizeof(*entries) ||
        info->memory_map_entry_count == 0U ||
        info->memory_map_entry_count > STARSTRUCK_PMM_MAX_MAP_ENTRIES ||
        info->memory_map_entry_count >
            UINT64_MAX / info->memory_map_entry_size ||
        info->frame_metadata_physical_base == 0U ||
        (info->frame_metadata_physical_base & 0xFFFU) != 0U ||
        info->frame_metadata_size == 0U ||
        (info->frame_metadata_size & 0xFFFU) != 0U ||
        info->frame_metadata_capacity == 0U ||
        info->frame_metadata_capacity > UINT64_MAX / 8U ||
        info->frame_metadata_capacity * 8U > info->frame_metadata_size)
        return 0;

    map_bytes = (uint64_t)info->memory_map_entry_count *
        info->memory_map_entry_size;
    for (i = 0U; i < info->memory_map_entry_count; ++i) {
        if (entries[i].type == STARSTRUCK_MEMORY_USABLE) {
            if (entries[i].page_count > UINT64_MAX - usable_frames)
                return 0;
            usable_frames += entries[i].page_count;
        }
    }
    if (usable_frames == 0U || info->frame_metadata_capacity < usable_frames)
        return 0;

    if (!add_reservation(reservations, &reservation_count,
            (uint64_t)(uintptr_t)info, sizeof(*info)) ||
        !add_reservation(reservations, &reservation_count,
            info->kernel_physical_base, info->kernel_size) ||
        !add_reservation(reservations, &reservation_count,
            info->memory_map_physical_address, map_bytes) ||
        !add_reservation(reservations, &reservation_count,
            info->frame_metadata_physical_base, info->frame_metadata_size))
        return 0;

    if ((info->flags & STARSTRUCK_BOOT_FLAG_FRAMEBUFFER) != 0U) {
        if (!add_reservation(reservations, &reservation_count,
                info->framebuffer.physical_base, info->framebuffer.byte_size))
            return 0;
    } else if (!add_optional_reservation(reservations, &reservation_count,
            info->framebuffer.physical_base, info->framebuffer.byte_size)) {
        return 0;
    }

    if ((info->flags & STARSTRUCK_BOOT_FLAG_INITRD) != 0U &&
        (info->initrd_physical_base == 0U || info->initrd_size == 0U))
        return 0;
    if (!add_optional_reservation(reservations, &reservation_count,
            info->initrd_physical_base, info->initrd_size) ||
        !add_optional_reservation(reservations, &reservation_count,
            info->command_line_physical_address, info->command_line_size) ||
        !add_optional_reservation(reservations, &reservation_count,
            info->bootloader_name_physical_address, info->bootloader_name_size))
        return 0;

    /*
     * Recovery metadata is not yet included in the UEFI identity-mapped
     * handoff ranges. Reject it until the bootloader maps and validates the
     * recovery record and all nested crash/image ranges as part of the ABI.
     */
    if ((info->recovery_info_physical_address != 0U) ||
        (info->recovery_info_size != 0U) ||
        ((info->flags & (STARSTRUCK_BOOT_FLAG_RECOVERY |
            STARSTRUCK_BOOT_FLAG_CRASH_RECORD)) != 0U))
        return 0;

    /*
     * The UEFI stack, page-table pool, raw firmware map, and loader image are
     * classified as reserved by the current UEFI normalizer. The PMM admits only
     * USABLE descriptors, so those live allocations cannot enter its pool.
     * They remain unreclaimed until a later, separately validated reclaim pass.
     */
    return starstruck_pmm_init_with_metadata(
        pmm, entries, info->memory_map_entry_count,
        reservations, reservation_count,
        metadata_buffer, info->frame_metadata_capacity);
}

int starstruck_pmm_bootstrap(
    struct starstruck_pmm *pmm,
    const struct starstruck_boot_info *info,
    const struct starstruck_memory_map_entry *entries)
{
    if (info == NULL)
        return 0;
    return starstruck_pmm_bootstrap_with_metadata(
        pmm, info, entries,
        (struct starstruck_pmm_frame_metadata *)(uintptr_t)
            info->frame_metadata_physical_base);
}
