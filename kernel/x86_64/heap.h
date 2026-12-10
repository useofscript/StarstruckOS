#ifndef STARSTRUCK_X64_HEAP_H
#define STARSTRUCK_X64_HEAP_H

#include <stddef.h>
#include <stdint.h>

#define STARSTRUCK_HEAP_ALIGNMENT 16U
#define STARSTRUCK_HEAP_MINIMUM_BYTES 64U

struct starstruck_heap {
    uint8_t *base;
    size_t size;
    size_t allocated_bytes;
    size_t allocation_count;
    uint32_t magic;
};

int starstruck_heap_init(struct starstruck_heap *heap, void *arena, size_t arena_size);
void *starstruck_kmalloc(struct starstruck_heap *heap, size_t size);
void *starstruck_kcalloc(struct starstruck_heap *heap, size_t count, size_t size);
int starstruck_kfree(struct starstruck_heap *heap, void *pointer);
int starstruck_heap_validate(const struct starstruck_heap *heap);

#endif
