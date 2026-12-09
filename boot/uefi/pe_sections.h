#ifndef STARSTRUCK_PE_SECTIONS_H
#define STARSTRUCK_PE_SECTIONS_H

#include <stddef.h>
#include <stdint.h>
#include "x64_paging.h"

#define STARSTRUCK_PE_MAX_SECTIONS 96U
#define STARSTRUCK_PE_PAGE_SIZE 4096ULL

enum starstruck_pe_sections_status {
    STARSTRUCK_PE_SECTIONS_OK = 0,
    STARSTRUCK_PE_SECTIONS_ARGUMENT = 1,
    STARSTRUCK_PE_SECTIONS_FORMAT = 2,
    STARSTRUCK_PE_SECTIONS_RANGE = 3,
    STARSTRUCK_PE_SECTIONS_LIMIT = 4,
    STARSTRUCK_PE_SECTIONS_PERMISSIONS = 5
};

/*
 * Parse an already-loaded PE32+ x86-64 image. Output ranges are physical
 * identity-map candidates rounded to 4 KiB pages. Page permissions are the
 * union of all sections sharing a page; writable+executable pages are rejected.
 *
 * The caller must pass the firmware-reported loaded image size, not the file
 * size. This parser does not authenticate the image or activate page tables.
 */
enum starstruck_pe_sections_status starstruck_pe_sections_parse(
    const void *loaded_image,
    size_t loaded_image_size,
    uint64_t physical_image_base,
    struct starstruck_x64_map_range *ranges,
    size_t range_capacity,
    size_t *range_count);

#endif
