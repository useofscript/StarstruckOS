/*
 * Host-side helper that writes the byte layout of a key list
 * (docs/security/KEY_LIST.md). Used by tests and the signing tool.
 * Machines only read key lists.
 */
#ifndef STARSTRUCK_KEY_LIST_WRITER_H
#define STARSTRUCK_KEY_LIST_WRITER_H

#include <stddef.h>
#include <stdint.h>

#include "key_list.h"

/*
 * Writes `list` (header fields, keys and signature) into out. Returns the
 * total size, or 0 if it does not fit or key_count is 0 or too large. Key
 * ids are not stored (they are computed from each public key). The
 * signature field is copied as is; sign out[0 .. size - 64) afterwards.
 */
size_t starstruck_key_list_write(const struct starstruck_key_list *list,
                                 uint8_t *out, size_t capacity);

#endif
