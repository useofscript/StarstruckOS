#ifndef STARSTRUCK_X64_USER_ELF_H
#define STARSTRUCK_X64_USER_ELF_H

#include <stddef.h>
#include <stdint.h>

#include "address_space.h"

#define STARSTRUCK_X64_USER_ELF_MAX_SEGMENTS 16U
#define STARSTRUCK_X64_USER_ELF_MAX_PROGRAM_HEADERS 64U
#define STARSTRUCK_X64_USER_ELF_MAX_IMAGE_SIZE (64U * 1024U * 1024U)
#define STARSTRUCK_X64_USER_ELF_MAX_MEMORY_SIZE (16U * 1024U * 1024U)
#define STARSTRUCK_X64_USER_ELF_MAX_PAGES 128U

enum starstruck_x64_user_elf_error {
    STARSTRUCK_X64_USER_ELF_OK = 0,
    STARSTRUCK_X64_USER_ELF_ERROR_ARGUMENT = 1,
    STARSTRUCK_X64_USER_ELF_ERROR_SIZE = 2,
    STARSTRUCK_X64_USER_ELF_ERROR_HEADER = 3,
    STARSTRUCK_X64_USER_ELF_ERROR_FORMAT = 4,
    STARSTRUCK_X64_USER_ELF_ERROR_BOUNDS = 5,
    STARSTRUCK_X64_USER_ELF_ERROR_SEGMENT = 6,
    STARSTRUCK_X64_USER_ELF_ERROR_OVERLAP = 7,
    STARSTRUCK_X64_USER_ELF_ERROR_ENTRY = 8,
    STARSTRUCK_X64_USER_ELF_ERROR_LIMIT = 9,
    STARSTRUCK_X64_USER_ELF_ERROR_MEMORY = 10
};

struct starstruck_x64_user_elf_segment {
    uint64_t file_offset;
    uint64_t virtual_address;
    uint64_t file_size;
    uint64_t memory_size;
    uint64_t page_base;
    uint64_t page_count;
    uint32_t flags;
};

struct starstruck_x64_user_elf_plan {
    uint64_t entry_point;
    uint64_t image_size;
    uint64_t total_memory_size;
    uint64_t total_page_count;
    uint32_t segment_count;
    struct starstruck_x64_user_elf_segment
        segments[STARSTRUCK_X64_USER_ELF_MAX_SEGMENTS];
};

/* Validate a static x86-64 ET_EXEC image. Dynamic linking is not supported. */
int starstruck_x64_user_elf_validate(
    const void *image,
    size_t image_size,
    struct starstruck_x64_user_elf_plan *plan);

/*
 * Allocate zeroed user pages, copy PT_LOAD bytes, and apply final RO/RX
 * permissions. Writable segments remain RW/NX. All newly allocated pages are
 * rolled back on failure. On success, the caller owns the mappings through
 * the address space and receives the validated entry point.
 */
int starstruck_x64_user_elf_load(
    struct starstruck_address_space *address_space,
    const void *image,
    size_t image_size,
    uint64_t *entry_point_out);

/*
 * Unmap exactly the PT_LOAD pages described by a previously loaded image.
 * The image must still be available and the address space must be unbound.
 * Unrelated mappings are preserved; the complete page set is preflighted
 * before teardown begins.
 */
int starstruck_x64_user_elf_unload(
    struct starstruck_address_space *address_space,
    const void *image,
    size_t image_size);

#endif
