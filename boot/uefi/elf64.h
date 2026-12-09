#ifndef STARSTRUCK_ELF64_H
#define STARSTRUCK_ELF64_H

#include <stddef.h>
#include <stdint.h>

#define STARSTRUCK_ELF64_MAX_SEGMENTS 16U
#define STARSTRUCK_ELF64_MAX_IMAGE_SIZE (64U * 1024U * 1024U)
#define STARSTRUCK_ELF64_MIN_PHYSICAL 0x00100000ULL
#define STARSTRUCK_ELF64_MAX_PHYSICAL 0x100000000ULL

enum starstruck_elf64_error {
    STARSTRUCK_ELF64_OK = 0,
    STARSTRUCK_ELF64_ERROR_ARGUMENT = 1,
    STARSTRUCK_ELF64_ERROR_SIZE = 2,
    STARSTRUCK_ELF64_ERROR_HEADER = 3,
    STARSTRUCK_ELF64_ERROR_FORMAT = 4,
    STARSTRUCK_ELF64_ERROR_BOUNDS = 5,
    STARSTRUCK_ELF64_ERROR_SEGMENT = 6,
    STARSTRUCK_ELF64_ERROR_OVERLAP = 7,
    STARSTRUCK_ELF64_ERROR_ENTRY = 8,
    STARSTRUCK_ELF64_ERROR_LIMIT = 9
};

struct starstruck_elf64_segment {
    uint64_t file_offset;
    uint64_t physical_address;
    uint64_t file_size;
    uint64_t memory_size;
    uint64_t alignment;
    uint32_t flags;
};

struct starstruck_elf64_plan {
    uint64_t entry_point;
    uint64_t image_size;
    uint32_t segment_count;
    struct starstruck_elf64_segment segments[STARSTRUCK_ELF64_MAX_SEGMENTS];
};

struct starstruck_elf64_loaded_segment {
    uint64_t physical_address;
    uint64_t page_count;
    void *mapping;
};

struct starstruck_elf64_loaded_image {
    uint64_t entry_point;
    uint32_t segment_count;
    struct starstruck_elf64_loaded_segment segments[STARSTRUCK_ELF64_MAX_SEGMENTS];
};

typedef int (*starstruck_elf64_allocate_fn)(
    uint64_t physical_address, uint64_t page_count, void **mapping, void *context);
typedef void (*starstruck_elf64_release_fn)(
    uint64_t physical_address, uint64_t page_count, void *context);

/* Validates an x86-64 little-endian ET_EXEC image without allocating memory. */
int starstruck_elf64_validate(
    const void *image,
    size_t image_size,
    struct starstruck_elf64_plan *plan);

/* Loads validated segments at their requested physical addresses. */
int starstruck_elf64_load(
    const void *image,
    size_t image_size,
    const struct starstruck_elf64_plan *plan,
    starstruck_elf64_allocate_fn allocate_pages,
    starstruck_elf64_release_fn release_pages,
    void *context,
    struct starstruck_elf64_loaded_image *loaded);

void starstruck_elf64_unload(
    starstruck_elf64_release_fn release_pages,
    void *context,
    struct starstruck_elf64_loaded_image *loaded);

#endif
