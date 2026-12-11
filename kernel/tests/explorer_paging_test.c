#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include "explorer_paging.h"

int main(void)
{
    size_t page = 0U;
    size_t index = 0U;

    assert(starstruck_explorer_page_count(0U) == 0U);
    assert(starstruck_explorer_page_count(1U) == 1U);
    assert(starstruck_explorer_page_count(7U) == 1U);
    assert(starstruck_explorer_page_count(8U) == 2U);
    assert(starstruck_explorer_page_count(14U) == 2U);
    assert(starstruck_explorer_page_count(15U) == 3U);
    assert(starstruck_explorer_page_count(64U) == 10U);

    assert(starstruck_explorer_page_clamp(0U, 0U) == 0U);
    assert(starstruck_explorer_page_clamp(9U, 8U) == 1U);
    assert(starstruck_explorer_page_clamp(1U, 7U) == 0U);

    assert(!starstruck_explorer_page_move(&page, 8U, -1));
    assert(starstruck_explorer_page_move(&page, 8U, 1));
    assert(page == 1U);
    assert(!starstruck_explorer_page_move(&page, 8U, 1));
    assert(starstruck_explorer_page_move(&page, 8U, -1));
    assert(page == 0U);
    page = 99U;
    assert(!starstruck_explorer_page_move(&page, 8U, 1));
    assert(page == 1U);
    assert(!starstruck_explorer_page_move(&page, 8U, 0));
    assert(!starstruck_explorer_page_move(0, 8U, 1));

    assert(starstruck_explorer_page_entry_index(8U, 0U, 6U, &index));
    assert(index == 6U);
    assert(starstruck_explorer_page_entry_index(8U, 1U, 0U, &index));
    assert(index == 7U);
    assert(!starstruck_explorer_page_entry_index(8U, 1U, 1U, &index));
    assert(!starstruck_explorer_page_entry_index(8U, 0U, 7U, &index));
    assert(!starstruck_explorer_page_entry_index(0U, 0U, 0U, &index));
    assert(!starstruck_explorer_page_entry_index(8U, 0U, 0U, 0));
    assert(starstruck_explorer_page_entry_index(64U, 99U, 0U, &index));
    assert(index == 63U);

    puts("x86-64 Explorer pagination tests passed");
    return 0;
}
