#ifndef STARSTRUCK_X64_PMM_BOOT_H
#define STARSTRUCK_X64_PMM_BOOT_H

#include <stddef.h>
#include "pmm.h"

/*
 * Initialize the early allocator from an already validated boot handoff.
 * Only normalized USABLE ranges can become managed; all referenced handoff
 * artifacts are explicitly reserved before the allocator is made available.
 */
int starstruck_pmm_bootstrap(
    struct starstruck_pmm *pmm,
    const struct starstruck_boot_info *info,
    const struct starstruck_memory_map_entry *entries);

/* Host-test variant: metadata_buffer backs the physical range in boot info. */
int starstruck_pmm_bootstrap_with_metadata(
    struct starstruck_pmm *pmm,
    const struct starstruck_boot_info *info,
    const struct starstruck_memory_map_entry *entries,
    struct starstruck_pmm_frame_metadata *metadata_buffer);

#endif
