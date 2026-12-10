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

int starstruck_pmm_bootstrap(
    struct starstruck_pmm *pmm,
    const struct starstruck_boot_info *info,
    const struct starstruck_memory_map_entry *entries)
{
    struct starstruck_pmm_reservation reservations[STARSTRUCK_PMM_MAX_RESERVATIONS];
    uint64_t map_bytes;
    size_t reservation_count = 0U;

    if (pmm == NULL || info == NULL || entries == NULL ||
        info->version != STARSTRUCK_BOOT_INFO_VERSION ||
        info->structure_size < sizeof(*info) ||
        info->memory_map_entry_size != sizeof(*entries) ||
        info->memory_map_entry_count == 0U ||
        info->memory_map_entry_count > STARSTRUCK_PMM_MAX_MAP_ENTRIES ||
        info->memory_map_entry_count >
            UINT64_MAX / info->memory_map_entry_size)
        return 0;

    map_bytes = (uint64_t)info->memory_map_entry_count *
        info->memory_map_entry_size;

    if (!add_reservation(reservations, &reservation_count,
            (uint64_t)(uintptr_t)info, sizeof(*info)) ||
        !add_reservation(reservations, &reservation_count,
            info->kernel_physical_base, info->kernel_size) ||
        !add_reservation(reservations, &reservation_count,
            info->memory_map_physical_address, map_bytes))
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
        ((info->flags & (STARSTRUCK_BOOT_FLAG_RECOVERY |\n            STARSTRUCK_BOOT_FLAG_CRASH_RECORD)) != 0U))
        return 0;

    /*
     * The UEFI stack, page-table pool, raw firmware map, and loader image are
     * classified as reserved by the current UEFI normalizer. The PMM admits only
     * USABLE descriptors, so those live allocations cannot enter its pool.
     * They remain unreclaimed until a later, separately validated reclaim pass.
     */
    return starstruck_pmm_init(
        pmm, entries, info->memory_map_entry_count,
        reservations, reservation_count);
}
