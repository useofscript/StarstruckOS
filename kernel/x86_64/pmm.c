#include <stdint.h>

#include "pmm.h"

struct normalized_reservation {
    uint64_t start;
    uint64_t end;
};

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

int starstruck_pmm_init(
    struct starstruck_pmm *pmm,
    const struct starstruck_memory_map_entry *entries,
    size_t entry_count,
    const struct starstruck_pmm_reservation *reservations,
    size_t reservation_count)
{
    struct normalized_reservation normalized[STARSTRUCK_PMM_MAX_RESERVATIONS];
    struct starstruck_pmm candidate;
    uint64_t previous_map_end = 0U;
    size_t normalized_count = 0U;
    size_t i;

    if (pmm == NULL || entries == NULL || entry_count == 0U ||
        entry_count > STARSTRUCK_MEMORY_MAP_MAX_ENTRIES ||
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

    candidate.free_range_count = 0U;
    candidate.managed_range_count = 0U;
    candidate.free_pages = 0U;
    candidate.managed_pages = 0U;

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

        if (entry->type != (uint32_t)STARSTRUCK_MEMORY_USABLE)
            continue;

        cursor = entry->physical_base;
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

    *pmm = candidate;
    return 1;
}

int starstruck_pmm_alloc_page(
    struct starstruck_pmm *pmm,
    uint64_t *physical_address_out)
{
    struct starstruck_pmm_range *range;

    if (pmm == NULL || physical_address_out == NULL ||
        pmm->free_range_count == 0U || pmm->free_pages == 0U)
        return 0;

    range = &pmm->free_ranges[0];
    *physical_address_out = range->physical_base;
    range->physical_base += STARSTRUCK_PMM_PAGE_SIZE;
    --range->page_count;
    --pmm->free_pages;

    if (range->page_count == 0U) {
        size_t i;
        for (i = 1U; i < pmm->free_range_count; ++i)
            pmm->free_ranges[i - 1U] = pmm->free_ranges[i];
        --pmm->free_range_count;
    }

    return 1;
}

int starstruck_pmm_free_page(
    struct starstruck_pmm *pmm,
    uint64_t physical_address)
{
    uint64_t page_end;
    size_t i;
    size_t insert_at = 0U;
    int managed = 0;
    int merge_previous;
    int merge_next;

    if (pmm == NULL ||
        (physical_address & (STARSTRUCK_PMM_PAGE_SIZE - 1U)) != 0U ||
        physical_address > UINT64_MAX - STARSTRUCK_PMM_PAGE_SIZE ||
        pmm->free_pages >= pmm->managed_pages)
        return 0;
    page_end = physical_address + STARSTRUCK_PMM_PAGE_SIZE;

    for (i = 0U; i < pmm->managed_range_count; ++i) {
        uint64_t managed_end;
        if (!checked_range_end(pmm->managed_ranges[i].physical_base,
                               pmm->managed_ranges[i].page_count, &managed_end))
            return 0;
        if (physical_address >= pmm->managed_ranges[i].physical_base &&
            page_end <= managed_end) {
            managed = 1;
            break;
        }
    }
    if (!managed)
        return 0;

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

    if (merge_previous && merge_next) {
        pmm->free_ranges[insert_at - 1U].page_count +=
            1U + pmm->free_ranges[insert_at].page_count;
        for (i = insert_at + 1U; i < pmm->free_range_count; ++i)
            pmm->free_ranges[i - 1U] = pmm->free_ranges[i];
        --pmm->free_range_count;
    } else if (merge_previous) {
        ++pmm->free_ranges[insert_at - 1U].page_count;
    } else if (merge_next) {
        pmm->free_ranges[insert_at].physical_base = physical_address;
        ++pmm->free_ranges[insert_at].page_count;
    } else {
        if (pmm->free_range_count >= STARSTRUCK_PMM_MAX_RANGES)
            return 0;
        for (i = pmm->free_range_count; i > insert_at; --i)
            pmm->free_ranges[i] = pmm->free_ranges[i - 1U];
        pmm->free_ranges[insert_at].physical_base = physical_address;
        pmm->free_ranges[insert_at].page_count = 1U;
        ++pmm->free_range_count;
    }

    ++pmm->free_pages;
    return 1;
}
