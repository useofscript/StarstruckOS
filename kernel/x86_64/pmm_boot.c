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

static int add_firmware_table_page(
    struct starstruck_pmm_reservation *reservations,
    size_t *count,
    uint64_t address)
{
    if (address == 0U)
        return 1;
    return add_reservation(reservations, count,
        address & ~(STARSTRUCK_PMM_PAGE_SIZE - 1U), STARSTRUCK_PMM_PAGE_SIZE);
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
        info->frame_metadata_capacity >
            UINT64_MAX / STARSTRUCK_BOOT_FRAME_METADATA_RECORD_SIZE ||
        info->frame_metadata_capacity *
            STARSTRUCK_BOOT_FRAME_METADATA_RECORD_SIZE > info->frame_metadata_size)
        return 0;

    map_bytes = (uint64_t)info->memory_map_entry_count *
        info->memory_map_entry_size;
    for (i = 0U; i < info->memory_map_entry_count; ++i) {
        uint64_t start;
        uint64_t end;
        uint64_t pages;

        if (!starstruck_pmm_entry_allocatable_range(&entries[i], &start, &end))
            continue;
        pages = (end - start) / STARSTRUCK_PMM_PAGE_SIZE;
        if (pages > UINT64_MAX - usable_frames)
            return 0;
        usable_frames += pages;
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
     * Firmware may leave the ACPI RSDP or SMBIOS entry point in boot-services
     * memory, which is now reclaimed. Keep the page that holds each one.
     */
    if (!add_firmware_table_page(reservations, &reservation_count,
            info->acpi_rsdp_physical_address) ||
        !add_firmware_table_page(reservations, &reservation_count,
            info->smbios_entry_physical_address))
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
     * loader allocations, which the UEFI normalizer keeps RESERVED, so those
     * live allocations cannot enter the pool. The PMM admits USABLE memory and
     * boot-services memory (BOOTLOADER_RECLAIMABLE) at or above 1 MiB; nothing
     * in boot-services memory is live after ExitBootServices except the
     * firmware table pointers reserved above.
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
