#ifndef STARSTRUCK_FRAMEBUFFER_H
#define STARSTRUCK_FRAMEBUFFER_H

#include <stdint.h>
#include "../include/boot_info.h"

#define STARSTRUCK_FRAMEBUFFER_PAGE_SIZE 4096ULL
#define STARSTRUCK_FRAMEBUFFER_LOWER_CANONICAL_LIMIT 0x0000800000000000ULL

struct starstruck_framebuffer_mapping {
    uint64_t physical_base;
    uint64_t byte_size;
};

/* Validate firmware-supplied framebuffer metadata before reserving or mapping it. */
int starstruck_framebuffer_validate(const struct starstruck_framebuffer_info *info);

/* Return a page-aligned identity-mapping range covering the complete framebuffer. */
int starstruck_framebuffer_mapping_range(
    const struct starstruck_framebuffer_info *info,
    struct starstruck_framebuffer_mapping *mapping);

#endif
