/*
 * Host-side helper that writes the byte layout of a boot manifest
 * (docs/security/BOOT_MANIFEST.md). Used by the signing tool and by tests.
 * The loader never writes manifests.
 */
#ifndef STARSTRUCK_BOOT_MANIFEST_WRITER_H
#define STARSTRUCK_BOOT_MANIFEST_WRITER_H

#include <stddef.h>
#include <stdint.h>

#include "boot_manifest.h"

/*
 * Writes `manifest` (version, key_id, SVN, release and build ids, entries and
 * signature) into out. Returns the total size, or 0 if it does not fit or
 * entry_count is out of range. Fills nothing outside the returned size.
 * The signature field is copied as is; sign out[0 .. size - 64) afterwards.
 */
size_t starstruck_boot_manifest_write(
    const struct starstruck_boot_manifest *manifest,
    uint8_t *out, size_t capacity);

#endif
