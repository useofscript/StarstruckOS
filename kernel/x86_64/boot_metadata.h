#ifndef STARSTRUCK_X64_BOOT_METADATA_H
#define STARSTRUCK_X64_BOOT_METADATA_H

#include <stddef.h>
#include <stdint.h>

#include "boot_info.h"

/* Validates the v4 metadata and bootstrap-stack ranges, its reserved memory-map coverage, and aliases. */
int starstruck_boot_metadata_validate(
    const struct starstruck_boot_info *info,
    const struct starstruck_memory_map_entry *entries,
    size_t entry_count,
    uint64_t boot_info_physical_address);

#endif
