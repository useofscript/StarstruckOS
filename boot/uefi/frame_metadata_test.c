#include "frame_metadata.h"

#include <assert.h>
#include <stdio.h>

static void test_discontiguous_usable_ranges(void)
{
    const struct starstruck_memory_map_entry map[] = {
        { 0x100000ULL, 10U, STARSTRUCK_MEMORY_USABLE, 0U },
        { 0x200000ULL, 4U, STARSTRUCK_MEMORY_RESERVED, 0U },
        { 0x300000ULL, 7U, STARSTRUCK_MEMORY_USABLE, 0U }
    };
    uint64_t frames = 0U, bytes = 0U, pages = 0U;

    assert(starstruck_frame_metadata_size(map, 3U, &frames, &bytes, &pages) ==
        STARSTRUCK_FRAME_METADATA_OK);
    assert(frames == 17U);
    assert(bytes == 17U * STARSTRUCK_FRAME_METADATA_RECORD_SIZE);
    assert(pages == 1U);
}

static void test_page_rounding(void)
{
    struct starstruck_memory_map_entry map = {
        0x100000ULL, 1025U, STARSTRUCK_MEMORY_USABLE, 0U
    };
    uint64_t frames = 0U, bytes = 0U, pages = 0U;

    /* One record past a full page of 4-byte records needs a second page. */
    assert(starstruck_frame_metadata_size(&map, 1U, &frames, &bytes, &pages) ==
        STARSTRUCK_FRAME_METADATA_OK);
    assert(frames == 1025U);
    assert(bytes == 4100U);
    assert(pages == 2U);
}

static void test_empty_and_invalid_inputs(void)
{
    struct starstruck_memory_map_entry reserved = {
        0x100000ULL, 8U, STARSTRUCK_MEMORY_RESERVED, 0U
    };
    uint64_t frames = 99U, bytes = 99U, pages = 99U;

    assert(starstruck_frame_metadata_size(&reserved, 1U, &frames, &bytes, &pages) ==
        STARSTRUCK_FRAME_METADATA_EMPTY);
    assert(frames == 0U && bytes == 0U && pages == 0U);
    assert(starstruck_frame_metadata_size(0, 1U, &frames, &bytes, &pages) ==
        STARSTRUCK_FRAME_METADATA_ARGUMENT);
    assert(starstruck_frame_metadata_size(&reserved, 0U, &frames, &bytes, &pages) ==
        STARSTRUCK_FRAME_METADATA_ARGUMENT);
    assert(starstruck_frame_metadata_size(&reserved, 1U, 0, &bytes, &pages) ==
        STARSTRUCK_FRAME_METADATA_ARGUMENT);
}

static void test_rejects_sum_overflow(void)
{
    const struct starstruck_memory_map_entry map[] = {
        { 0x100000ULL, UINT64_MAX, STARSTRUCK_MEMORY_USABLE, 0U },
        { 0x200000ULL, 1U, STARSTRUCK_MEMORY_USABLE, 0U }
    };
    uint64_t frames = 0U, bytes = 0U, pages = 0U;

    assert(starstruck_frame_metadata_size(map, 2U, &frames, &bytes, &pages) ==
        STARSTRUCK_FRAME_METADATA_OVERFLOW);
    assert(frames == 0U && bytes == 0U && pages == 0U);
}

static void test_rejects_record_size_overflow(void)
{
    struct starstruck_memory_map_entry map = {
        0x100000ULL, UINT64_MAX / STARSTRUCK_FRAME_METADATA_RECORD_SIZE + 1U,
        STARSTRUCK_MEMORY_USABLE, 0U
    };
    uint64_t frames = 0U, bytes = 0U, pages = 0U;

    assert(starstruck_frame_metadata_size(&map, 1U, &frames, &bytes, &pages) ==
        STARSTRUCK_FRAME_METADATA_OVERFLOW);
}

static void test_counts_reclaimable_frames(void)
{
    struct starstruck_memory_map_entry map[] = {
        { 0x100000ULL, 10U, STARSTRUCK_MEMORY_USABLE, 0U },
        { 0x200000ULL, 6U, STARSTRUCK_MEMORY_BOOTLOADER_RECLAIMABLE, 0U },
        { 0x300000ULL, 4U, STARSTRUCK_MEMORY_RESERVED, 0U }
    };
    uint64_t frames = 0U, bytes = 0U, pages = 0U;

    assert(starstruck_frame_metadata_size(map, 3U, &frames, &bytes, &pages) ==
        STARSTRUCK_FRAME_METADATA_OK);
    assert(frames == 16U);
    assert(bytes == 16U * STARSTRUCK_FRAME_METADATA_RECORD_SIZE);
    assert(pages == 1U);

    /* Reclaimable memory alone is enough to manage. */
    assert(starstruck_frame_metadata_size(&map[1], 1U, &frames, &bytes, &pages) ==
        STARSTRUCK_FRAME_METADATA_OK);
    assert(frames == 6U);
}

int main(void)
{
    test_counts_reclaimable_frames();
    test_discontiguous_usable_ranges();
    test_page_rounding();
    test_empty_and_invalid_inputs();
    test_rejects_sum_overflow();
    test_rejects_record_size_overflow();
    puts("UEFI frame-metadata sizing tests passed.");
    return 0;
}
