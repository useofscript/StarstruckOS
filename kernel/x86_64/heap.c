#include "heap.h"

#define HEAP_MAGIC 0x53544850U
#define BLOCK_MAGIC 0xB10C4A11U
#define BLOCK_FREE 1U
#define BLOCK_USED 2U
#define BLOCK_HEADER_SIZE 32U
#define SIZE_MASK (~(size_t)(STARSTRUCK_HEAP_ALIGNMENT - 1U))

struct heap_block {
    size_t block_size;
    size_t previous_size;
    uint32_t magic;
    uint32_t state;
    size_t requested_size;
};

_Static_assert(sizeof(struct heap_block) == BLOCK_HEADER_SIZE,
               "heap block header must remain 32 bytes");

static size_t align_up(size_t value)
{
    return (value + (STARSTRUCK_HEAP_ALIGNMENT - 1U)) & SIZE_MASK;
}

static struct heap_block *block_at(const struct starstruck_heap *heap, size_t offset)
{
    return (struct heap_block *)(void *)(heap->base + offset);
}

static int heap_header_valid(const struct starstruck_heap *heap)
{
    return heap != NULL && heap->magic == HEAP_MAGIC && heap->base != NULL &&
        heap->size >= STARSTRUCK_HEAP_MINIMUM_BYTES &&
        (((uintptr_t)heap->base & (STARSTRUCK_HEAP_ALIGNMENT - 1U)) == 0U) &&
        (heap->size & (STARSTRUCK_HEAP_ALIGNMENT - 1U)) == 0U;
}

int starstruck_heap_init(struct starstruck_heap *heap, void *arena, size_t arena_size)
{
    uintptr_t raw;
    uintptr_t aligned;
    size_t adjustment;
    size_t usable;
    struct heap_block *first;

    if (heap == NULL || arena == NULL || arena_size < STARSTRUCK_HEAP_MINIMUM_BYTES)
        return 0;
    raw = (uintptr_t)arena;
    if (raw > UINTPTR_MAX - (STARSTRUCK_HEAP_ALIGNMENT - 1U))
        return 0;
    aligned = (raw + STARSTRUCK_HEAP_ALIGNMENT - 1U) &
        ~(uintptr_t)(STARSTRUCK_HEAP_ALIGNMENT - 1U);
    adjustment = (size_t)(aligned - raw);
    if (adjustment >= arena_size)
        return 0;
    usable = (arena_size - adjustment) & SIZE_MASK;
    if (usable < STARSTRUCK_HEAP_MINIMUM_BYTES)
        return 0;

    heap->base = (uint8_t *)aligned;
    heap->size = usable;
    heap->allocated_bytes = 0U;
    heap->allocation_count = 0U;
    heap->magic = HEAP_MAGIC;

    first = block_at(heap, 0U);
    first->block_size = usable;
    first->previous_size = 0U;
    first->magic = BLOCK_MAGIC;
    first->state = BLOCK_FREE;
    first->requested_size = 0U;
    return 1;
}

int starstruck_heap_validate(const struct starstruck_heap *heap)
{
    size_t offset = 0U;
    size_t previous_size = 0U;
    size_t allocated_bytes = 0U;
    size_t allocation_count = 0U;
    uint32_t previous_state = 0U;

    if (!heap_header_valid(heap))
        return 0;
    while (offset < heap->size) {
        const struct heap_block *block;
        size_t payload_capacity;
        if (heap->size - offset < BLOCK_HEADER_SIZE)
            return 0;
        block = (const struct heap_block *)(const void *)(heap->base + offset);
        if (block->magic != BLOCK_MAGIC || block->previous_size != previous_size ||
            block->block_size < BLOCK_HEADER_SIZE ||
            (block->block_size & (STARSTRUCK_HEAP_ALIGNMENT - 1U)) != 0U ||
            block->block_size > heap->size - offset ||
            (block->state != BLOCK_FREE && block->state != BLOCK_USED))
            return 0;
        payload_capacity = block->block_size - BLOCK_HEADER_SIZE;
        if (block->state == BLOCK_FREE) {
            if (block->requested_size != 0U || previous_state == BLOCK_FREE)
                return 0;
        } else {
            if (block->requested_size == 0U || block->requested_size > payload_capacity ||
                allocated_bytes > SIZE_MAX - block->requested_size ||
                allocation_count == SIZE_MAX)
                return 0;
            allocated_bytes += block->requested_size;
            ++allocation_count;
        }
        previous_size = block->block_size;
        previous_state = block->state;
        offset += block->block_size;
    }
    return offset == heap->size && allocated_bytes == heap->allocated_bytes &&
        allocation_count == heap->allocation_count;
}

void *starstruck_kmalloc(struct starstruck_heap *heap, size_t size)
{
    size_t needed;
    size_t offset = 0U;

    if (size == 0U || size > SIZE_MAX - (STARSTRUCK_HEAP_ALIGNMENT - 1U) ||
        !starstruck_heap_validate(heap))
        return NULL;
    needed = align_up(size);
    if (needed > SIZE_MAX - BLOCK_HEADER_SIZE)
        return NULL;
    needed += BLOCK_HEADER_SIZE;

    while (offset < heap->size) {
        struct heap_block *block = block_at(heap, offset);
        if (block->state == BLOCK_FREE && block->block_size >= needed) {
            size_t remainder = block->block_size - needed;
            if (remainder >= BLOCK_HEADER_SIZE + STARSTRUCK_HEAP_ALIGNMENT) {
                size_t next_offset = offset + needed;
                struct heap_block *split = block_at(heap, next_offset);
                split->block_size = remainder;
                split->previous_size = needed;
                split->magic = BLOCK_MAGIC;
                split->state = BLOCK_FREE;
                split->requested_size = 0U;
                block->block_size = needed;
                if (next_offset + remainder < heap->size)
                    block_at(heap, next_offset + remainder)->previous_size = remainder;
            }
            block->state = BLOCK_USED;
            block->requested_size = size;
            if (heap->allocated_bytes > SIZE_MAX - size ||
                heap->allocation_count == SIZE_MAX) {
                block->state = BLOCK_FREE;
                block->requested_size = 0U;
                return NULL;
            }
            heap->allocated_bytes += size;
            ++heap->allocation_count;
            return (void *)(heap->base + offset + BLOCK_HEADER_SIZE);
        }
        offset += block->block_size;
    }
    return NULL;
}

void *starstruck_kcalloc(struct starstruck_heap *heap, size_t count, size_t size)
{
    size_t total;
    size_t i;
    uint8_t *memory;

    if (count == 0U || size == 0U || count > SIZE_MAX / size)
        return NULL;
    total = count * size;
    memory = (uint8_t *)starstruck_kmalloc(heap, total);
    if (memory == NULL)
        return NULL;
    for (i = 0U; i < total; ++i)
        memory[i] = 0U;
    return memory;
}

int starstruck_kfree(struct starstruck_heap *heap, void *pointer)
{
    size_t offset = 0U;
    uintptr_t target;

    if (pointer == NULL || !starstruck_heap_validate(heap))
        return 0;
    target = (uintptr_t)pointer;
    if (target < (uintptr_t)heap->base + BLOCK_HEADER_SIZE ||
        target >= (uintptr_t)heap->base + heap->size)
        return 0;

    while (offset < heap->size) {
        struct heap_block *block = block_at(heap, offset);
        uintptr_t payload = (uintptr_t)(heap->base + offset + BLOCK_HEADER_SIZE);
        if (payload == target) {
            size_t released = block->requested_size;
            size_t next_offset;
            if (block->state != BLOCK_USED)
                return 0;
            block->state = BLOCK_FREE;
            block->requested_size = 0U;
            heap->allocated_bytes -= released;
            --heap->allocation_count;

            next_offset = offset + block->block_size;
            if (next_offset < heap->size) {
                struct heap_block *next = block_at(heap, next_offset);
                if (next->state == BLOCK_FREE) {
                    block->block_size += next->block_size;
                    next_offset = offset + block->block_size;
                    if (next_offset < heap->size)
                        block_at(heap, next_offset)->previous_size = block->block_size;
                }
            }
            if (block->previous_size != 0U) {
                struct heap_block *previous =
                    (struct heap_block *)(void *)(heap->base + offset - block->previous_size);
                if (previous->state == BLOCK_FREE) {
                    previous->block_size += block->block_size;
                    next_offset = offset - block->previous_size + previous->block_size;
                    if (next_offset < heap->size)
                        block_at(heap, next_offset)->previous_size = previous->block_size;
                }
            }
            return starstruck_heap_validate(heap);
        }
        offset += block->block_size;
    }
    return 0;
}
