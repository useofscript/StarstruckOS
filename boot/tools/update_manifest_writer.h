/*
 * Host-side helper that writes the byte layout of an update manifest
 * (docs/security/UPDATE_MANIFEST.md). Used by tests and, later, by the
 * release signing tool. The updater never writes manifests.
 */
#ifndef STARSTRUCK_UPDATE_MANIFEST_WRITER_H
#define STARSTRUCK_UPDATE_MANIFEST_WRITER_H

#include <stddef.h>
#include <stdint.h>

#include "update_manifest.h"

/*
 * Writes `manifest` (header fields, entries and signature) into out. Returns
 * the total size, or 0 if it does not fit or entry_count is out of range.
 * Names are copied up to their first NUL; the rest of each name field is
 * zero. The signature field is copied as is; sign out[0 .. size - 64)
 * afterwards.
 */
size_t starstruck_update_manifest_write(
    const struct starstruck_update_manifest *manifest,
    uint8_t *out, size_t capacity);

#endif
