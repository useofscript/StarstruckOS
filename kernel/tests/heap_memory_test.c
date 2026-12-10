#include <stdint.h>
#include <stdio.h>
#include <stdint.h>

#include "heap_memory.h"

static int expect(int condition, const char *message)
{
    if (!condition) {
        fprintf(stderr, "FAIL: %s\n", message);
        return 0;
    }
    return 1;
}

int main(void)
{
    uint64_t pages = 0U;
    int ok = 1;

    ok &= expect(starstruck_heap_memory_page_count(64U * 1024U, &pages) &&
                 pages == 16U, "64 KiB arena requires sixteen pages");
    ok &= expect(starstruck_heap_memory_page_count(4097U, &pages) &&
                 pages == 2U, "non-page-sized arena rounds upward");
    ok &= expect(starstruck_heap_memory_page_count(64U, &pages) &&
                 pages == 1U, "minimum heap arena is accepted");
    ok &= expect(!starstruck_heap_memory_page_count(63U, &pages),
                 "undersized heap arena is rejected");
    ok &= expect(!starstruck_heap_memory_page_count(
                     (size_t)STARSTRUCK_HEAP_MEMORY_MAX_PAGES *
                         (size_t)STARSTRUCK_HEAP_MEMORY_PAGE_SIZE + 1U,
                     &pages),
                 "arena larger than fixed backing capacity is rejected");
    ok &= expect(!starstruck_heap_memory_page_count(4096U, NULL),
                 "null page-count output is rejected");

    if (!ok)
        return 1;
    puts("x86-64 heap backing tests passed");
    return 0;
}
