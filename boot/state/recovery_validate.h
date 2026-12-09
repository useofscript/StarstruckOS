#ifndef STARSTRUCK_RECOVERY_VALIDATE_H
#define STARSTRUCK_RECOVERY_VALIDATE_H

#include <stddef.h>
#include <stdint.h>

#include "boot_info.h"

/*
 * Checks whether [base, base + size) is wholly contained in one memory-map
 * entry of the requested type. All arithmetic is overflow-checked.
 * The map itself must already have been range-checked by its caller.
 */
int starstruck_memory_range_in_type(
    uint64_t base,
    uint64_t size,
    const struct starstruck_memory_map_entry *entries,
    uint32_t entry_count,
    uint32_t entry_size,
    uint32_t required_type);

/*
 * Validates recovery metadata and ensures any crash record points wholly into
 * a reserved memory-map entry. A zero crash-record size means no record.
 * This validates metadata only; the caller must separately validate the
 * crash-record contents and ensure the physical range is mapped safely.
 */
int starstruck_recovery_info_validate(
    const struct starstruck_recovery_info *info,
    size_t available_size,
    const struct starstruck_memory_map_entry *entries,
    uint32_t entry_count,
    uint32_t entry_size);

#endif
