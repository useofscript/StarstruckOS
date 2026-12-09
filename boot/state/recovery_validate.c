#include "recovery_validate.h"

#include <stddef.h>
#include <stdint.h>

_Static_assert(sizeof(struct starstruck_recovery_info) == 56u,
               "recovery info ABI size changed");

static int add_u64_overflow(uint64_t a, uint64_t b, uint64_t *result)
{
    if (UINT64_MAX - a < b)
        return 1;
    *result = a + b;
    return 0;
}

int starstruck_memory_range_in_type(
    uint64_t base,
    uint64_t size,
    const struct starstruck_memory_map_entry *entries,
    uint32_t entry_count,
    uint32_t entry_size,
    uint32_t required_type)
{
    uint64_t range_end;
    uint32_t i;

    if (size == 0u || entries == NULL ||
        entry_size < sizeof(struct starstruck_memory_map_entry) ||
        (size_t)entry_count > SIZE_MAX / (size_t)entry_size ||
        add_u64_overflow(base, size, &range_end))
        return 0;

    for (i = 0; i < entry_count; ++i) {
        const struct starstruck_memory_map_entry *entry =
            (const struct starstruck_memory_map_entry *)
            ((const uint8_t *)entries + ((size_t)i * entry_size));
        uint64_t entry_bytes;
        uint64_t entry_end;

        if (entry->type != required_type || entry->page_count == 0u)
            continue;

        if (entry->page_count > UINT64_MAX / 4096u)
            continue;

        entry_bytes = entry->page_count * 4096u;
        if (add_u64_overflow(entry->physical_base, entry_bytes, &entry_end))
            continue;

        if (base >= entry->physical_base && range_end <= entry_end)
            return 1;
    }

    return 0;
}

int starstruck_recovery_info_validate(
    const struct starstruck_recovery_info *info,
    size_t available_size,
    const struct starstruck_memory_map_entry *entries,
    uint32_t entry_count,
    uint32_t entry_size)
{
    if (info == NULL || available_size < sizeof(*info))
        return 0;

    if (info->version != STARSTRUCK_RECOVERY_INFO_VERSION ||
        info->structure_size != sizeof(*info) ||
        info->reserved0 != 0u)
        return 0;

    if ((info->flags & ~(STARSTRUCK_RECOVERY_FLAG_CPU_INFERENCE |
                         STARSTRUCK_RECOVERY_FLAG_GPU_CANDIDATE |
                         STARSTRUCK_RECOVERY_FLAG_EXTERNAL_MEDIA |
                         STARSTRUCK_RECOVERY_FLAG_NETWORK_AVAILABLE |
                         STARSTRUCK_RECOVERY_FLAG_CRASH_DATA_VALID)) != 0u)
        return 0;

    if (info->crash_record_size == 0u) {
        if (info->crash_record_physical_address != 0u ||
            (info->flags & STARSTRUCK_RECOVERY_FLAG_CRASH_DATA_VALID) != 0u)
            return 0;
    } else {
        if ((info->flags & STARSTRUCK_RECOVERY_FLAG_CRASH_DATA_VALID) == 0u ||
            !starstruck_memory_range_in_type(
                info->crash_record_physical_address,
                info->crash_record_size,
                entries,
                entry_count,
                entry_size,
                STARSTRUCK_MEMORY_RESERVED))
            return 0;
    }

    if ((info->last_known_good_image_size == 0u) !=
        (info->last_known_good_image_physical_base == 0u))
        return 0;

    if (info->last_known_good_image_size != 0u &&
        (info->last_known_good_image_size > UINT64_MAX -
         info->last_known_good_image_physical_base))
        return 0;

    return 1;
}
