#include "explorer_paging.h"

size_t starstruck_explorer_page_count(size_t entry_count)
{
    return entry_count / STARSTRUCK_EXPLORER_PAGE_SIZE +
        (entry_count % STARSTRUCK_EXPLORER_PAGE_SIZE != 0U);
}

size_t starstruck_explorer_page_clamp(size_t page, size_t entry_count)
{
    size_t pages = starstruck_explorer_page_count(entry_count);
    if (pages == 0U)
        return 0U;
    return page < pages ? page : pages - 1U;
}

int starstruck_explorer_page_move(
    size_t *page, size_t entry_count, int direction)
{
    size_t current, pages;
    if (page == 0 || (direction != -1 && direction != 1))
        return 0;
    pages = starstruck_explorer_page_count(entry_count);
    current = starstruck_explorer_page_clamp(*page, entry_count);
    *page = current;
    if (direction < 0) {
        if (current == 0U)
            return 0;
        *page = current - 1U;
        return 1;
    }
    if (current + 1U >= pages)
        return 0;
    *page = current + 1U;
    return 1;
}

int starstruck_explorer_page_entry_index(
    size_t entry_count, size_t page, size_t row, size_t *index_out)
{
    size_t start;
    if (index_out == 0 || row >= STARSTRUCK_EXPLORER_PAGE_SIZE)
        return 0;
    page = starstruck_explorer_page_clamp(page, entry_count);
    start = page * STARSTRUCK_EXPLORER_PAGE_SIZE;
    if (start >= entry_count || row >= entry_count - start)
        return 0;
    *index_out = start + row;
    return 1;
}
