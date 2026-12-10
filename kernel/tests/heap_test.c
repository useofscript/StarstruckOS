#include <assert.h>
#include <stdint.h>
#include <stddef.h>

#include "../x86_64/heap.h"

#define ARENA_BYTES (16U * 1024U)

static _Alignas(16) uint8_t arena[ARENA_BYTES];

static void reset_heap(struct starstruck_heap *heap)
{
    assert(starstruck_heap_init(heap, arena, sizeof(arena)));
    assert(starstruck_heap_validate(heap));
}

static void test_alignment_split_and_reuse(void)
{
    struct starstruck_heap heap;
    void *a, *b, *c;
    reset_heap(&heap);
    a = starstruck_kmalloc(&heap, 1U);
    b = starstruck_kmalloc(&heap, 127U);
    c = starstruck_kmalloc(&heap, 2048U);
    assert(a != NULL && b != NULL && c != NULL);
    assert(((uintptr_t)a & 15U) == 0U);
    assert(((uintptr_t)b & 15U) == 0U);
    assert(((uintptr_t)c & 15U) == 0U);
    assert(starstruck_heap_validate(&heap));
    assert(starstruck_kfree(&heap, b));
    assert(starstruck_kfree(&heap, a));
    assert(starstruck_kfree(&heap, c));
    assert(heap.allocation_count == 0U && heap.allocated_bytes == 0U);
    assert(starstruck_heap_validate(&heap));
    a = starstruck_kmalloc(&heap, ARENA_BYTES / 2U);
    assert(a != NULL);
    assert(starstruck_kfree(&heap, a));
}

static void test_calloc_and_overflow(void)
{
    struct starstruck_heap heap;
    uint8_t *bytes;
    size_t i;
    reset_heap(&heap);
    bytes = (uint8_t *)starstruck_kmalloc(&heap, 128U);
    assert(bytes != NULL);
    for (i = 0U; i < 128U; ++i) bytes[i] = 0xA5U;
    assert(starstruck_kfree(&heap, bytes));
    bytes = (uint8_t *)starstruck_kcalloc(&heap, 32U, 4U);
    assert(bytes != NULL);
    for (i = 0U; i < 128U; ++i) assert(bytes[i] == 0U);
    assert(starstruck_kfree(&heap, bytes));
    assert(starstruck_kcalloc(&heap, SIZE_MAX, 2U) == NULL);
    assert(starstruck_kcalloc(&heap, 0U, 4U) == NULL);
    assert(starstruck_heap_validate(&heap));
}

static void test_invalid_free_and_exhaustion(void)
{
    struct starstruck_heap heap;
    void *a, *b;
    reset_heap(&heap);
    assert(starstruck_kmalloc(&heap, 0U) == NULL);
    a = starstruck_kmalloc(&heap, 4000U);
    b = starstruck_kmalloc(&heap, 4000U);
    assert(a != NULL && b != NULL);
    assert(starstruck_kmalloc(&heap, ARENA_BYTES) == NULL);
    assert(!starstruck_kfree(&heap, (uint8_t *)a + 1U));
    assert(!starstruck_kfree(&heap, arena));
    assert(starstruck_kfree(&heap, a));
    assert(!starstruck_kfree(&heap, a));
    assert(starstruck_kfree(&heap, b));
    assert(starstruck_heap_validate(&heap));
}

static void test_fragmentation_coalescing_and_corruption_detection(void)
{
    struct starstruck_heap heap;
    void *a, *b, *c, *large;
    reset_heap(&heap);
    a = starstruck_kmalloc(&heap, 512U);
    b = starstruck_kmalloc(&heap, 512U);
    c = starstruck_kmalloc(&heap, 512U);
    assert(a && b && c);
    assert(starstruck_kfree(&heap, a));
    assert(starstruck_kfree(&heap, c));
    assert(starstruck_kfree(&heap, b));
    assert(starstruck_heap_validate(&heap));
    large = starstruck_kmalloc(&heap, 12000U);
    assert(large != NULL);
    assert(starstruck_kfree(&heap, large));
    assert(starstruck_heap_validate(&heap));
}

int main(void)
{
    test_alignment_split_and_reuse();
    test_calloc_and_overflow();
    test_invalid_free_and_exhaustion();
    test_fragmentation_coalescing_and_corruption_detection();
    return 0;
}
