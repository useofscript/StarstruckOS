#ifndef STARSTRUCK_X64_BOOT_PAGE_TABLES_H
#define STARSTRUCK_X64_BOOT_PAGE_TABLES_H

#include <stdint.h>

/* Confirms an identity-mapped, supervisor RW/NX range using the active root. */
int starstruck_x64_identity_range_rw_nx(
    const uint64_t *root_table,
    uint64_t physical_base,
    uint64_t byte_size);

int starstruck_x64_identity_range_readable_nx(
    const uint64_t *root_table,
    uint64_t physical_base,
    uint64_t byte_size);

#endif
