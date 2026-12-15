#include <stdint.h>

#include "pmm.h"

struct normalized_reservation {
    uint64_t start;
    uint64_t end;
};

/* Volatile byte loops keep this freestanding subsystem independent of libc. */
static void zero_bytes(void *destination, size_t size)
{
    volatile uint8_t *out = (volatile uint8_t *)destination;
    size_t i;
    for (i = 0U; i < size; ++i)
        out[i] = 0U;
}

static void copy_bytes(void *destination, const void *source, size_t size)
{
    volatile uint8_t *out = (volatile uint8_t *)destination;
    const volatile uint8_t *in = (const volatile uint8_t *)source;
    size_t i;
    for (i = 0U; i < size; ++i)
        out[i] = in[i];
}

static int checked_range_end(uint64_t base, uint64_t pages, uint64_t *end_out)
{
    uint64_t bytes;

    if (end_out == NULL || pages == 0U ||
        pages > UINT64_MAX / STARSTRUCK_PMM_PAGE_SIZE)
        return 0;
    bytes = pages * STARSTRUCK_PMM_PAGE_SIZE;
    if (base > UINT64_MAX - bytes)
        return 0;
    *end_out = base + bytes;
    return 1;
}

int starstruck_pmm_entry_allocatable_range(
    const struct starstruck_memory_map_entry *entry,
    uint64_t *start_out,
    uint64_t *end_out)
{
    uint64_t start;
    uint64_t end;

    if (entry == NULL || start_out == NULL || end_out == NULL ||
        !checked_range_end(entry->physical_base, entry->page_count, &end))
        return 0;
    start = entry->physical_base;
    if (entry->type == (uint32_t)STARSTRUCK_MEMORY_BOOTLOADER_RECLAIMABLE) {
        if (end <= STARSTRUCK_PMM_RECLAIM_FLOOR)
            return 0;
        if (start < STARSTRUCK_PMM_RECLAIM_FLOOR)
            start = STARSTRUCK_PMM_RECLAIM_FLOOR;
    } else if (entry->type != (uint32_t)STARSTRUCK_MEMORY_USABLE) {
        return 0;
    }
    *start_out = start;
    *end_out = end;
    return 1;
}

static int add_range(
    struct starstruck_pmm_range *ranges,
    size_t *range_count,
    uint64_t *page_total,
    uint64_t base,
    uint64_t end)
{
    uint64_t pages;
    uint64_t previous_end;

    if (ranges == NULL || range_count == NULL || page_total == NULL ||
        base >= end || (base & (STARSTRUCK_PMM_PAGE_SIZE - 1U)) != 0U ||
        (end & (STARSTRUCK_PMM_PAGE_SIZE - 1U)) != 0U)
        return 0;

    pages = (end - base) / STARSTRUCK_PMM_PAGE_SIZE;
    if (pages == 0U || pages > UINT64_MAX - *page_total)
        return 0;

    if (*range_count != 0U) {
        struct starstruck_pmm_range *previous = &ranges[*range_count - 1U];
        if (!checked_range_end(previous->physical_base, previous->page_count,
                               &previous_end))
            return 0;
        if (base < previous_end)
            return 0;
        if (base == previous_end) {
            if (pages > UINT64_MAX - previous->page_count)
                return 0;
            previous->page_count += pages;
            *page_total += pages;
            return 1;
        }
    }

    if (*range_count >= STARSTRUCK_PMM_MAX_RANGES)
        return 0;

    ranges[*range_count].physical_base = base;
    ranges[*range_count].page_count = pages;
    ++(*range_count);
    *page_total += pages;
    return 1;
}


static int insert_single_page(
    struct starstruck_pmm_range *ranges,
    size_t *range_count,
    uint64_t *page_total,
    uint64_t address)
{
    uint64_t end = address + STARSTRUCK_PMM_PAGE_SIZE;
    size_t at = 0U;
    int previous;
    int next;

    while (at < *range_count && ranges[at].physical_base < address)
        ++at;

    if (at > 0U) {
        uint64_t previous_end;
        if (!checked_range_end(ranges[at - 1U].physical_base,
                               ranges[at - 1U].page_count, &previous_end) ||
            previous_end > address)
            return 0;
    }
    if (at < *range_count && ranges[at].physical_base < end)
        return 0;

    previous = at > 0U &&
        ranges[at - 1U].physical_base +
        ranges[at - 1U].page_count * STARSTRUCK_PMM_PAGE_SIZE == address;
    next = at < *range_count && end == ranges[at].physical_base;

    if (previous && next) {
        ranges[at - 1U].page_count += 1U + ranges[at].page_count;
        for (size_t i = at + 1U; i < *range_count; ++i)
            ranges[i - 1U] = ranges[i];
        --(*range_count);
    } else if (previous) {
        ++ranges[at - 1U].page_count;
    } else if (next) {
        ranges[at].physical_base = address;
        ++ranges[at].page_count;
    } else {
        if (*range_count >= STARSTRUCK_PMM_MAX_RANGES)
            return 0;
        for (size_t i = *range_count; i > at; --i)
            ranges[i] = ranges[i - 1U];
        ranges[at].physical_base = address;
        ranges[at].page_count = 1U;
        ++(*range_count);
    }

    ++(*page_total);
    return 1;
}


static int insert_range(
    struct starstruck_pmm_range *ranges,
    size_t *range_count,
    uint64_t *page_total,
    uint64_t base,
    uint64_t page_count)
{
    uint64_t end, previous_end = 0U;
    size_t at = 0U;
    int merge_previous, merge_next;

    if (ranges == NULL || range_count == NULL || page_total == NULL ||
        page_count == 0U || page_count > UINT64_MAX - *page_total ||
        !checked_range_end(base, page_count, &end))
        return 0;

    while (at < *range_count && ranges[at].physical_base < base)
        ++at;

    if (at > 0U) {
        if (!checked_range_end(ranges[at - 1U].physical_base,
                ranges[at - 1U].page_count, &previous_end) ||
            previous_end > base)
            return 0;
    }
    if (at < *range_count && ranges[at].physical_base < end)
        return 0;

    merge_previous = at > 0U && previous_end == base;
    merge_next = at < *range_count && end == ranges[at].physical_base;

    if (merge_previous && merge_next) {
        uint64_t combined = ranges[at - 1U].page_count;
        if (page_count > UINT64_MAX - combined ||
            ranges[at].page_count > UINT64_MAX - combined - page_count)
            return 0;
        ranges[at - 1U].page_count = combined + page_count +
            ranges[at].page_count;
        for (size_t i = at + 1U; i < *range_count; ++i)
            ranges[i - 1U] = ranges[i];
        --(*range_count);
    } else if (merge_previous) {
        if (page_count > UINT64_MAX - ranges[at - 1U].page_count)
            return 0;
        ranges[at - 1U].page_count += page_count;
    } else if (merge_next) {
        if (page_count > UINT64_MAX - ranges[at].page_count)
            return 0;
        ranges[at].physical_base = base;
        ranges[at].page_count += page_count;
    } else {
        if (*range_count >= STARSTRUCK_PMM_MAX_RANGES)
            return 0;
        for (size_t i = *range_count; i > at; --i)
            ranges[i] = ranges[i - 1U];
        ranges[at].physical_base = base;
        ranges[at].page_count = page_count;
        ++(*range_count);
    }

    *page_total += page_count;
    return 1;
}

static int remove_single_page(
    struct starstruck_pmm_range *ranges,
    size_t *range_count,
    uint64_t *page_total,
    uint64_t address)
{
    size_t i;

    for (i = 0U; i < *range_count; ++i) {
        uint64_t end;
        uint64_t last;
        if (!checked_range_end(ranges[i].physical_base,
                               ranges[i].page_count, &end))
            return 0;
        if (address < ranges[i].physical_base || address >= end)
            continue;

        last = end - STARSTRUCK_PMM_PAGE_SIZE;
        if (ranges[i].page_count == 1U) {
            for (size_t j = i + 1U; j < *range_count; ++j)
                ranges[j - 1U] = ranges[j];
            --(*range_count);
        } else if (address == ranges[i].physical_base) {
            ranges[i].physical_base += STARSTRUCK_PMM_PAGE_SIZE;
            --ranges[i].page_count;
        } else if (address == last) {
            --ranges[i].page_count;
        } else {
            if (*range_count >= STARSTRUCK_PMM_MAX_RANGES)
                return 0;
            for (size_t j = *range_count; j > i + 1U; --j)
                ranges[j] = ranges[j - 1U];
            ranges[i + 1U].physical_base = address + STARSTRUCK_PMM_PAGE_SIZE;
            ranges[i + 1U].page_count =
                (end - (address + STARSTRUCK_PMM_PAGE_SIZE)) /
                STARSTRUCK_PMM_PAGE_SIZE;
            ranges[i].page_count =
                (address - ranges[i].physical_base) /
                STARSTRUCK_PMM_PAGE_SIZE;
            ++(*range_count);
        }

        --(*page_total);
        return 1;
    }

    return 0;
}


static int remove_range(
    struct starstruck_pmm_range *ranges,
    size_t *range_count,
    uint64_t *page_total,
    uint64_t base,
    uint64_t page_count)
{
    uint64_t end;
    size_t i;

    if (ranges == NULL || range_count == NULL || page_total == NULL ||
        page_count == 0U || page_count > *page_total ||
        (base & (STARSTRUCK_PMM_PAGE_SIZE - 1U)) != 0U ||
        !checked_range_end(base, page_count, &end) ||
        *range_count > STARSTRUCK_PMM_MAX_RANGES)
        return 0;

    for (i = 0U; i < *range_count; ++i) {
        uint64_t range_end;
        uint64_t prefix_pages, suffix_pages;

        if (!checked_range_end(ranges[i].physical_base,
                ranges[i].page_count, &range_end))
            return 0;
        if (base < ranges[i].physical_base || end > range_end)
            continue;

        prefix_pages = (base - ranges[i].physical_base) /
            STARSTRUCK_PMM_PAGE_SIZE;
        suffix_pages = (range_end - end) / STARSTRUCK_PMM_PAGE_SIZE;
        if (prefix_pages != 0U && suffix_pages != 0U &&
            *range_count >= STARSTRUCK_PMM_MAX_RANGES)
            return 0;

        if (prefix_pages == 0U && suffix_pages == 0U) {
            for (size_t j = i + 1U; j < *range_count; ++j)
                ranges[j - 1U] = ranges[j];
            --(*range_count);
        } else if (prefix_pages == 0U) {
            ranges[i].physical_base = end;
            ranges[i].page_count = suffix_pages;
        } else if (suffix_pages == 0U) {
            ranges[i].page_count = prefix_pages;
        } else {
            for (size_t j = *range_count; j > i + 1U; --j)
                ranges[j] = ranges[j - 1U];
            ranges[i].page_count = prefix_pages;
            ranges[i + 1U].physical_base = end;
            ranges[i + 1U].page_count = suffix_pages;
            ++(*range_count);
        }

        *page_total -= page_count;
        return 1;
    }

    return 0;
}

static int pmm_init_internal(
    struct starstruck_pmm *pmm,
    const struct starstruck_memory_map_entry *entries,
    size_t entry_count,
    const struct starstruck_pmm_reservation *reservations,
    size_t reservation_count,
    struct starstruck_pmm_frame_metadata *frame_metadata,
    uint64_t frame_metadata_capacity)
{
    struct normalized_reservation normalized[STARSTRUCK_PMM_MAX_RESERVATIONS];
    struct starstruck_pmm candidate;
    uint64_t previous_map_end = 0U;
    size_t normalized_count = 0U;
    size_t i;

    zero_bytes(&candidate, sizeof(candidate));

    if (pmm == NULL || entries == NULL || entry_count == 0U ||
        entry_count > STARSTRUCK_PMM_MAX_MAP_ENTRIES ||
        reservation_count > STARSTRUCK_PMM_MAX_RESERVATIONS ||
        (reservation_count != 0U && reservations == NULL))
        return 0;

    for (i = 0U; i < reservation_count; ++i) {
        uint64_t end;
        uint64_t aligned_end;
        uint64_t start;

        if (reservations[i].byte_size == 0U)
            continue;
        if (reservations[i].byte_size >
            UINT64_MAX - reservations[i].physical_base)
            return 0;
        end = reservations[i].physical_base + reservations[i].byte_size;
        if (end > UINT64_MAX - (STARSTRUCK_PMM_PAGE_SIZE - 1U))
            return 0;

        start = reservations[i].physical_base &
            ~(STARSTRUCK_PMM_PAGE_SIZE - 1U);
        aligned_end = (end + STARSTRUCK_PMM_PAGE_SIZE - 1U) &
            ~(STARSTRUCK_PMM_PAGE_SIZE - 1U);
        if (start >= aligned_end)
            return 0;

        normalized[normalized_count].start = start;
        normalized[normalized_count].end = aligned_end;
        ++normalized_count;
    }

    for (i = 0U; i < entry_count; ++i) {
        const struct starstruck_memory_map_entry *entry = &entries[i];
        uint64_t map_end;
        uint64_t cursor;

        if (entry->physical_base % STARSTRUCK_PMM_PAGE_SIZE != 0U ||
            !checked_range_end(entry->physical_base, entry->page_count, &map_end) ||
            entry->type < (uint32_t)STARSTRUCK_MEMORY_USABLE ||
            entry->type > (uint32_t)STARSTRUCK_MEMORY_FRAMEBUFFER ||
            (i != 0U && entry->physical_base < previous_map_end))
            return 0;
        previous_map_end = map_end;

        if (!starstruck_pmm_entry_allocatable_range(entry, &cursor, &map_end))
            continue;

        while (cursor < map_end) {
            uint64_t next_start = map_end;
            uint64_t next_end = map_end;
            size_t r;
            int found = 0;

            for (r = 0U; r < normalized_count; ++r) {
                if (normalized[r].end > cursor &&
                    normalized[r].start < map_end &&
                    (!found || normalized[r].start < next_start)) {
                    next_start = normalized[r].start;
                    next_end = normalized[r].end;
                    found = 1;
                }
            }

            if (!found) {
                if (!add_range(candidate.managed_ranges,
                               &candidate.managed_range_count,
                               &candidate.managed_pages, cursor, map_end) ||
                    !add_range(candidate.free_ranges,
                               &candidate.free_range_count,
                               &candidate.free_pages, cursor, map_end))
                    return 0;
                break;
            }

            if (next_start > cursor) {
                uint64_t free_end = next_start < map_end ? next_start : map_end;
                if (!add_range(candidate.managed_ranges,
                               &candidate.managed_range_count,
                               &candidate.managed_pages, cursor, free_end) ||
                    !add_range(candidate.free_ranges,
                               &candidate.free_range_count,
                               &candidate.free_pages, cursor, free_end))
                    return 0;
            }

            if (next_end <= cursor)
                return 0;
            cursor = next_end < map_end ? next_end : map_end;
        }
    }

    if (frame_metadata == NULL) {
        if (frame_metadata_capacity != 0U)
            return 0;
    } else {
        uintptr_t metadata_start = (uintptr_t)frame_metadata;
        uintptr_t pmm_start = (uintptr_t)pmm;
        uintptr_t candidate_start = (uintptr_t)&candidate;
        size_t metadata_bytes;
        uintptr_t metadata_end, pmm_end, candidate_end;

        if ((metadata_start &
                (_Alignof(struct starstruck_pmm_frame_metadata) - 1U)) != 0U ||
            frame_metadata_capacity < candidate.managed_pages ||
            frame_metadata_capacity > SIZE_MAX /
                sizeof(struct starstruck_pmm_frame_metadata))
            return 0;
        metadata_bytes = (size_t)frame_metadata_capacity *
            sizeof(struct starstruck_pmm_frame_metadata);
        if (metadata_start > UINTPTR_MAX - metadata_bytes ||
            pmm_start > UINTPTR_MAX - sizeof(*pmm) ||
            candidate_start > UINTPTR_MAX - sizeof(candidate))
            return 0;
        metadata_end = metadata_start + metadata_bytes;
        pmm_end = pmm_start + sizeof(*pmm);
        candidate_end = candidate_start + sizeof(candidate);
        if ((metadata_start < pmm_end && pmm_start < metadata_end) ||
            (metadata_start < candidate_end && candidate_start < metadata_end))
            return 0;

        candidate.frame_metadata = frame_metadata;
        candidate.frame_metadata_capacity = frame_metadata_capacity;
        zero_bytes(frame_metadata, metadata_bytes);
    }

    copy_bytes(pmm, &candidate, sizeof(candidate));
    return 1;
}

int starstruck_pmm_init(
    struct starstruck_pmm *pmm,
    const struct starstruck_memory_map_entry *entries,
    size_t entry_count,
    const struct starstruck_pmm_reservation *reservations,
    size_t reservation_count)
{
    return pmm_init_internal(pmm, entries, entry_count, reservations,
        reservation_count, NULL, 0U);
}

int starstruck_pmm_init_with_metadata(
    struct starstruck_pmm *pmm,
    const struct starstruck_memory_map_entry *entries,
    size_t entry_count,
    const struct starstruck_pmm_reservation *reservations,
    size_t reservation_count,
    struct starstruck_pmm_frame_metadata *frame_metadata,
    uint64_t frame_metadata_capacity)
{
    if (frame_metadata == NULL || frame_metadata_capacity == 0U)
        return 0;
    return pmm_init_internal(pmm, entries, entry_count, reservations,
        reservation_count, frame_metadata, frame_metadata_capacity);
}


static int range_array_valid(
    const struct starstruck_pmm_range *ranges,
    size_t count,
    uint64_t expected_pages)
{
    uint64_t total = 0U;
    uint64_t previous_end = 0U;
    size_t i;

    if (count > STARSTRUCK_PMM_MAX_RANGES ||
        (count != 0U && ranges == NULL))
        return 0;

    for (i = 0U; i < count; ++i) {
        uint64_t end;
        if (ranges[i].physical_base % STARSTRUCK_PMM_PAGE_SIZE != 0U ||
            !checked_range_end(ranges[i].physical_base,
                               ranges[i].page_count, &end) ||
            (i != 0U && ranges[i].physical_base < previous_end) ||
            ranges[i].page_count > UINT64_MAX - total)
            return 0;
        total += ranges[i].page_count;
        previous_end = end;
    }
    return total == expected_pages;
}

static int ranges_within_managed(
    const struct starstruck_pmm_range *ranges,
    size_t count,
    const struct starstruck_pmm_range *managed,
    size_t managed_count)
{
    size_t i;
    size_t m = 0U;

    for (i = 0U; i < count; ++i) {
        uint64_t end;
        int contained = 0;
        if (!checked_range_end(ranges[i].physical_base,
                               ranges[i].page_count, &end))
            return 0;
        while (m < managed_count) {
            uint64_t managed_end;
            if (!checked_range_end(managed[m].physical_base,
                                   managed[m].page_count, &managed_end))
                return 0;
            if (managed_end <= ranges[i].physical_base) {
                ++m;
                continue;
            }
            if (managed[m].physical_base <= ranges[i].physical_base &&
                end <= managed_end)
                contained = 1;
            break;
        }
        if (!contained)
            return 0;
    }
    return 1;
}

static int range_sets_disjoint(
    const struct starstruck_pmm_range *left,
    size_t left_count,
    const struct starstruck_pmm_range *right,
    size_t right_count)
{
    size_t i = 0U;
    size_t j = 0U;

    while (i < left_count && j < right_count) {
        uint64_t left_end;
        uint64_t right_end;
        if (!checked_range_end(left[i].physical_base, left[i].page_count,
                               &left_end) ||
            !checked_range_end(right[j].physical_base, right[j].page_count,
                               &right_end))
            return 0;
        if (left_end <= right[j].physical_base) {
            ++i;
        } else if (right_end <= left[i].physical_base) {
            ++j;
        } else {
            return 0;
        }
    }
    return 1;
}

int starstruck_pmm_validate(const struct starstruck_pmm *pmm)
{
    if (pmm == NULL ||
        (pmm->frame_metadata == NULL && pmm->frame_metadata_capacity != 0U) ||
        (pmm->frame_metadata != NULL &&
            (((uintptr_t)pmm->frame_metadata &
                (_Alignof(struct starstruck_pmm_frame_metadata) - 1U)) != 0U ||
             pmm->frame_metadata_capacity < pmm->managed_pages ||
             pmm->frame_metadata_capacity > SIZE_MAX /
                sizeof(struct starstruck_pmm_frame_metadata))) ||
        pmm->free_pages > UINT64_MAX - pmm->allocated_pages ||
        pmm->free_pages + pmm->allocated_pages != pmm->managed_pages ||
        !range_array_valid(pmm->managed_ranges, pmm->managed_range_count,
                           pmm->managed_pages) ||
        !range_array_valid(pmm->free_ranges, pmm->free_range_count,
                           pmm->free_pages) ||
        !range_array_valid(pmm->allocated_ranges, pmm->allocated_range_count,
                           pmm->allocated_pages) ||
        !ranges_within_managed(pmm->free_ranges, pmm->free_range_count,
                               pmm->managed_ranges, pmm->managed_range_count) ||
        !ranges_within_managed(pmm->allocated_ranges,
                               pmm->allocated_range_count,
                               pmm->managed_ranges,
                               pmm->managed_range_count) ||
        !range_sets_disjoint(pmm->free_ranges, pmm->free_range_count,
                             pmm->allocated_ranges,
                             pmm->allocated_range_count))
        return 0;
    return 1;
}

int starstruck_pmm_frame_metadata_index(
    const struct starstruck_pmm *pmm,
    uint64_t physical_address,
    uint64_t *index_out)
{
    uint64_t index = 0U;
    size_t i;

    if (pmm == NULL || index_out == NULL || pmm->frame_metadata == NULL ||
        (physical_address & (STARSTRUCK_PMM_PAGE_SIZE - 1U)) != 0U ||
        !starstruck_pmm_validate(pmm))
        return 0;

    for (i = 0U; i < pmm->managed_range_count; ++i) {
        uint64_t end;
        const struct starstruck_pmm_range *range = &pmm->managed_ranges[i];
        if (!checked_range_end(range->physical_base, range->page_count, &end))
            return 0;
        if (physical_address >= range->physical_base && physical_address < end) {
            uint64_t offset = (physical_address - range->physical_base) /
                STARSTRUCK_PMM_PAGE_SIZE;
            if (offset > UINT64_MAX - index ||
                index + offset >= pmm->frame_metadata_capacity)
                return 0;
            *index_out = index + offset;
            return 1;
        }
        if (range->page_count > UINT64_MAX - index)
            return 0;
        index += range->page_count;
    }
    return 0;
}

int starstruck_pmm_frame_metadata_get(
    const struct starstruck_pmm *pmm,
    uint64_t physical_address,
    uint32_t *mapping_references_out,
    uint32_t *transient_pins_out)
{
    uint64_t index;
    const struct starstruck_pmm_frame_metadata *record;
    if (mapping_references_out == NULL || transient_pins_out == NULL ||
        !starstruck_pmm_frame_metadata_index(pmm, physical_address, &index))
        return 0;
    record = &pmm->frame_metadata[index];
    *mapping_references_out = record->mapping_references;
    *transient_pins_out = record->transient_pins;
    return 1;
}

static int update_frame_counter(
    struct starstruck_pmm *pmm,
    uint64_t physical_address,
    int mapping_reference,
    int increment)
{
    uint64_t index;
    struct starstruck_pmm_frame_metadata *record;

    if (pmm == NULL || pmm->frame_metadata == NULL ||
        !starstruck_pmm_page_is_allocated(pmm, physical_address) ||
        !starstruck_pmm_frame_metadata_index(pmm, physical_address, &index))
        return 0;

    record = &pmm->frame_metadata[index];
    if (mapping_reference) {
        if (increment) {
            if (record->mapping_references ==
                    STARSTRUCK_PMM_FRAME_COUNTER_MAX) return 0;
            ++record->mapping_references;
        } else {
            if (record->mapping_references == 0U) return 0;
            --record->mapping_references;
        }
    } else {
        if (increment) {
            if (record->transient_pins ==
                    STARSTRUCK_PMM_FRAME_COUNTER_MAX) return 0;
            ++record->transient_pins;
        } else {
            if (record->transient_pins == 0U) return 0;
            --record->transient_pins;
        }
    }
    return 1;
}

int starstruck_pmm_mapping_reference_acquire(
    struct starstruck_pmm *pmm, uint64_t physical_address)
{
    return update_frame_counter(pmm, physical_address, 1, 1);
}

int starstruck_pmm_mapping_reference_release(
    struct starstruck_pmm *pmm, uint64_t physical_address)
{
    return update_frame_counter(pmm, physical_address, 1, 0);
}

int starstruck_pmm_frame_pin(
    struct starstruck_pmm *pmm, uint64_t physical_address)
{
    return update_frame_counter(pmm, physical_address, 0, 1);
}

int starstruck_pmm_frame_unpin(
    struct starstruck_pmm *pmm, uint64_t physical_address)
{
    return update_frame_counter(pmm, physical_address, 0, 0);
}

int starstruck_pmm_page_is_allocated(
    const struct starstruck_pmm *pmm,
    uint64_t physical_address)
{
    size_t i;
    if (pmm == NULL || !starstruck_pmm_validate(pmm) ||
        (physical_address & (STARSTRUCK_PMM_PAGE_SIZE - 1U)) != 0U)
        return 0;
    for (i = 0U; i < pmm->allocated_range_count; ++i) {
        uint64_t end;
        if (!checked_range_end(pmm->allocated_ranges[i].physical_base,
                               pmm->allocated_ranges[i].page_count, &end))
            return 0;
        if (physical_address >= pmm->allocated_ranges[i].physical_base &&
            physical_address < end)
            return 1;
    }
    return 0;
}

int starstruck_pmm_alloc_page(
    struct starstruck_pmm *pmm,
    uint64_t *physical_address_out)
{
    struct starstruck_pmm_range *range;
    uint64_t address;

    if (pmm == NULL || physical_address_out == NULL ||
        pmm->free_range_count == 0U || pmm->free_pages == 0U)
        return 0;

    range = &pmm->free_ranges[0];
    address = range->physical_base;
    if (pmm->frame_metadata != NULL) {
        uint64_t metadata_index;
        const struct starstruck_pmm_frame_metadata *record;
        if (!starstruck_pmm_frame_metadata_index(pmm, address, &metadata_index))
            return 0;
        record = &pmm->frame_metadata[metadata_index];
        if (record->mapping_references != 0U || record->transient_pins != 0U)
            return 0;
    }
    if (!insert_single_page(pmm->allocated_ranges,
                            &pmm->allocated_range_count,
                            &pmm->allocated_pages, address))
        return 0;

    range->physical_base += STARSTRUCK_PMM_PAGE_SIZE;
    --range->page_count;
    --pmm->free_pages;

    if (range->page_count == 0U) {
        size_t i;
        for (i = 1U; i < pmm->free_range_count; ++i)
            pmm->free_ranges[i - 1U] = pmm->free_ranges[i];
        --pmm->free_range_count;
    }

    *physical_address_out = address;
    return 1;
}


int starstruck_pmm_alloc_contiguous(
    struct starstruck_pmm *pmm,
    uint64_t page_count,
    uint64_t *physical_base_out)
{
    size_t i;

    if (physical_base_out == NULL)
        return 0;
    *physical_base_out = 0U;
    if (pmm == NULL || page_count == 0U ||
        page_count > UINT64_MAX / STARSTRUCK_PMM_PAGE_SIZE ||
        !starstruck_pmm_validate(pmm) || page_count > pmm->free_pages)
        return 0;

    for (i = 0U; i < pmm->free_range_count; ++i) {
        struct starstruck_pmm_range *range = &pmm->free_ranges[i];
        uint64_t base, bytes;
        uint64_t metadata_index = 0U;
        uint64_t page;

        if (range->page_count < page_count)
            continue;
        base = range->physical_base;
        bytes = page_count * STARSTRUCK_PMM_PAGE_SIZE;

        if (pmm->frame_metadata != NULL) {
            if (!starstruck_pmm_frame_metadata_index(
                    pmm, base, &metadata_index) ||
                page_count > pmm->frame_metadata_capacity - metadata_index)
                return 0;
            for (page = 0U; page < page_count; ++page) {
                const struct starstruck_pmm_frame_metadata *record =
                    &pmm->frame_metadata[metadata_index + page];
                if (record->mapping_references != 0U ||
                    record->transient_pins != 0U)
                    return 0;
            }
        }

        /* Insert ownership before changing the free-range ledger. */
        if (!insert_range(
                pmm->allocated_ranges,
                &pmm->allocated_range_count,
                &pmm->allocated_pages,
                base,
                page_count))
            return 0;

        range->physical_base += bytes;
        range->page_count -= page_count;
        pmm->free_pages -= page_count;
        if (range->page_count == 0U) {
            for (size_t j = i + 1U; j < pmm->free_range_count; ++j)
                pmm->free_ranges[j - 1U] = pmm->free_ranges[j];
            --pmm->free_range_count;
        }

        *physical_base_out = base;
        return 1;
    }

    return 0;
}


int starstruck_pmm_free_contiguous(
    struct starstruck_pmm *pmm,
    uint64_t physical_base,
    uint64_t page_count)
{
    uint64_t metadata_index = 0U;
    uint64_t page;

    if (pmm == NULL || page_count == 0U ||
        (physical_base & (STARSTRUCK_PMM_PAGE_SIZE - 1U)) != 0U ||
        page_count > UINT64_MAX / STARSTRUCK_PMM_PAGE_SIZE ||
        !starstruck_pmm_validate(pmm) ||
        page_count > pmm->allocated_pages)
        return 0;

    if (pmm->frame_metadata != NULL) {
        if (!starstruck_pmm_frame_metadata_index(
                pmm, physical_base, &metadata_index) ||
            page_count > pmm->frame_metadata_capacity - metadata_index)
            return 0;
        for (page = 0U; page < page_count; ++page) {
            const struct starstruck_pmm_frame_metadata *record =
                &pmm->frame_metadata[metadata_index + page];
            if (record->mapping_references != 0U ||
                record->transient_pins != 0U)
                return 0;
        }
    }

    /*
     * Insert into the free ledger first. If the allocated ledger cannot
     * release the exact run, remove this insertion to preserve both ledgers.
     */
    if (!insert_range(
            pmm->free_ranges,
            &pmm->free_range_count,
            &pmm->free_pages,
            physical_base,
            page_count))
        return 0;

    if (!remove_range(
            pmm->allocated_ranges,
            &pmm->allocated_range_count,
            &pmm->allocated_pages,
            physical_base,
            page_count)) {
        (void)remove_range(
            pmm->free_ranges,
            &pmm->free_range_count,
            &pmm->free_pages,
            physical_base,
            page_count);
        return 0;
    }

    return 1;
}

int starstruck_pmm_free_page(
    struct starstruck_pmm *pmm,
    uint64_t physical_address)
{
    uint64_t page_end;
    size_t insert_at = 0U;
    int merge_previous;
    int merge_next;
    size_t i;

    if (pmm == NULL ||
        (physical_address & (STARSTRUCK_PMM_PAGE_SIZE - 1U)) != 0U ||
        physical_address > UINT64_MAX - STARSTRUCK_PMM_PAGE_SIZE ||
        pmm->allocated_pages == 0U)
        return 0;
    page_end = physical_address + STARSTRUCK_PMM_PAGE_SIZE;

    if (pmm->frame_metadata != NULL) {
        uint64_t metadata_index;
        const struct starstruck_pmm_frame_metadata *record;
        if (!starstruck_pmm_frame_metadata_index(
                pmm, physical_address, &metadata_index))
            return 0;
        record = &pmm->frame_metadata[metadata_index];
        if (record->mapping_references != 0U || record->transient_pins != 0U)
            return 0;
    }

    for (i = 0U; i < pmm->free_range_count; ++i) {
        uint64_t free_end;
        if (!checked_range_end(pmm->free_ranges[i].physical_base,
                               pmm->free_ranges[i].page_count, &free_end))
            return 0;
        if (physical_address < free_end &&
            page_end > pmm->free_ranges[i].physical_base)
            return 0;
        if (pmm->free_ranges[i].physical_base < physical_address)
            insert_at = i + 1U;
    }

    merge_previous = insert_at > 0U &&
        pmm->free_ranges[insert_at - 1U].physical_base +
        pmm->free_ranges[insert_at - 1U].page_count *
        STARSTRUCK_PMM_PAGE_SIZE == physical_address;
    merge_next = insert_at < pmm->free_range_count &&
        page_end == pmm->free_ranges[insert_at].physical_base;

    if (!merge_previous && !merge_next &&
        pmm->free_range_count >= STARSTRUCK_PMM_MAX_RANGES)
        return 0;

    if (!remove_single_page(pmm->allocated_ranges,
                            &pmm->allocated_range_count,
                            &pmm->allocated_pages, physical_address))
        return 0;
    if (!insert_single_page(pmm->free_ranges, &pmm->free_range_count,
                            &pmm->free_pages, physical_address))
        return 0;

    return 1;
}
