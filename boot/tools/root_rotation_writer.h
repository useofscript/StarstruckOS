/*
 * Host-side helper that writes and signs a root rotation record
 * (docs/security/KEY_LIST.md). Used by tests and the signing tool; needs
 * both secret keys, so it only ever runs on the offline signing machine.
 */
#ifndef STARSTRUCK_ROOT_ROTATION_WRITER_H
#define STARSTRUCK_ROOT_ROTATION_WRITER_H

#include <stdint.h>

#include "root_rotation.h"

/*
 * Writes the 208-byte record: number, issued_at, the old root's key id,
 * the new root's public key, then the old root's and the new root's
 * signatures. Secret keys are Monocypher's 64-byte form (seed + public).
 */
void starstruck_root_rotation_write(
    uint64_t number, uint64_t issued_at,
    const uint8_t old_secret[64], const uint8_t new_secret[64],
    uint8_t out[STARSTRUCK_ROOT_ROTATION_SIZE]);

#endif
