#ifndef STARSTRUCK_X86_64_EXPLORER_PAGING_H
#define STARSTRUCK_X86_64_EXPLORER_PAGING_H

#include <stddef.h>

#define STARSTRUCK_EXPLORER_PAGE_SIZE 7U

size_t starstruck_explorer_page_count(size_t entry_count);
size_t starstruck_explorer_page_clamp(size_t page, size_t entry_count);
int starstruck_explorer_page_move(
    size_t *page, size_t entry_count, int direction);
int starstruck_explorer_page_entry_index(
    size_t entry_count, size_t page, size_t row, size_t *index_out);

#endif
