#ifndef STARSTRUCK_FRAME_METADATA_H
#define STARSTRUCK_FRAME_METADATA_H

#include <stddef.h>
#include <stdint.h>
#include "memory_map.h"

#define STARSTRUCK_FRAME_METADATA_RECORD_SIZE \
    ((uint64_t)STARSTRUCK_BOOT_FRAME_METADATA_RECORD_SIZE)
#define STARSTRUCK_FRAME_METADATA_PAGE_SIZE 4096ULL

enum starstruck_frame_metadata_status {
    STARSTRUCK_FRAME_METADATA_OK = 0,
    STARSTRUCK_FRAME_METADATA_ARGUMENT = 1,
    STARSTRUCK_FRAME_METADATA_EMPTY = 2,
    STARSTRUCK_FRAME_METADATA_OVERFLOW = 3
};

/*
 * Count usable 4 KiB frames in the normalized map and calculate the page
 * allocation needed for one 4-byte metadata record per frame.
 */
enum starstruck_frame_metadata_status starstruck_frame_metadata_size(
    const struct starstruck_memory_map_entry *entries,
    size_t entry_count,
    uint64_t *frame_capacity,
    uint64_t *metadata_bytes,
    uint64_t *metadata_pages);

#endif
