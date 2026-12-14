#include "frame_metadata.h"

enum starstruck_frame_metadata_status starstruck_frame_metadata_size(
    const struct starstruck_memory_map_entry *entries,
    size_t entry_count,
    uint64_t *frame_capacity,
    uint64_t *metadata_bytes,
    uint64_t *metadata_pages)
{
    uint64_t frames = 0U;
    size_t i;

    if (entries == 0 || entry_count == 0U || frame_capacity == 0 ||
        metadata_bytes == 0 || metadata_pages == 0)
        return STARSTRUCK_FRAME_METADATA_ARGUMENT;

    *frame_capacity = 0U;
    *metadata_bytes = 0U;
    *metadata_pages = 0U;

    for (i = 0U; i < entry_count; ++i) {
        if (entries[i].type != STARSTRUCK_MEMORY_USABLE &&
            entries[i].type != STARSTRUCK_MEMORY_BOOTLOADER_RECLAIMABLE)
            continue;
        if (entries[i].page_count == 0U ||
            entries[i].page_count > UINT64_MAX - frames)
            return STARSTRUCK_FRAME_METADATA_OVERFLOW;
        frames += entries[i].page_count;
    }

    if (frames == 0U)
        return STARSTRUCK_FRAME_METADATA_EMPTY;
    if (frames > UINT64_MAX / STARSTRUCK_FRAME_METADATA_RECORD_SIZE)
        return STARSTRUCK_FRAME_METADATA_OVERFLOW;

    {
        uint64_t bytes = frames * STARSTRUCK_FRAME_METADATA_RECORD_SIZE;
        uint64_t rounded;
        if (bytes > UINT64_MAX - (STARSTRUCK_FRAME_METADATA_PAGE_SIZE - 1U))
            return STARSTRUCK_FRAME_METADATA_OVERFLOW;
        rounded = bytes + STARSTRUCK_FRAME_METADATA_PAGE_SIZE - 1U;
        *frame_capacity = frames;
        *metadata_bytes = bytes;
        *metadata_pages = rounded / STARSTRUCK_FRAME_METADATA_PAGE_SIZE;
    }
    return STARSTRUCK_FRAME_METADATA_OK;
}
