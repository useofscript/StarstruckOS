#ifndef STARSTRUCK_ROOT_ROTATION_H
#define STARSTRUCK_ROOT_ROTATION_H

#include <stddef.h>
#include <stdint.h>

#include "boot_verify.h"

/*
 * Root key rotation (docs/security/KEY_LIST.md, SECURITY_DESIGN.md §5.2).
 *
 * A rotation record names the current root and the next one, and is signed
 * by BOTH: the old root says "this is my successor", the new root proves it
 * holds its private half. A machine that accepts it pins the new root in
 * place of the old one and stores the rotation number, which only goes up,
 * so the record can't be replayed and the old root can't be brought back.
 * A machine that missed several rotations applies them in order.
 *
 * This is for planned replacement (a key getting old, a safer algorithm
 * later). It can't defend against a stolen root: whoever holds the old root
 * could sign a rotation to a key of their own. Recovery from that is a
 * fresh install from trusted media.
 *
 * Same rules as the other boot-chain files: byte-by-byte little-endian
 * parsing, no allocation, no C library.
 */

#define STARSTRUCK_ROOT_ROTATION_MAGIC 0x52525353u /* "SSRR" little-endian */
#define STARSTRUCK_ROOT_ROTATION_VERSION 1u
#define STARSTRUCK_ROOT_ROTATION_BODY_SIZE 80u
#define STARSTRUCK_ROOT_ROTATION_SIGNATURE_SIZE 64u
#define STARSTRUCK_ROOT_ROTATION_SIZE \
    (STARSTRUCK_ROOT_ROTATION_BODY_SIZE + 2u * STARSTRUCK_ROOT_ROTATION_SIGNATURE_SIZE)

enum starstruck_root_rotation_result {
    STARSTRUCK_ROOT_ROTATION_OK = 0,
    STARSTRUCK_ROOT_ROTATION_ERR_ARGUMENT = 1,
    STARSTRUCK_ROOT_ROTATION_ERR_SIZE = 2,
    STARSTRUCK_ROOT_ROTATION_ERR_MAGIC = 3,
    STARSTRUCK_ROOT_ROTATION_ERR_VERSION = 4,
    STARSTRUCK_ROOT_ROTATION_ERR_RESERVED = 5,
    STARSTRUCK_ROOT_ROTATION_ERR_NUMBER_ZERO = 6,
    STARSTRUCK_ROOT_ROTATION_ERR_SAME_KEY = 7,     /* new root equals the old one */
    STARSTRUCK_ROOT_ROTATION_ERR_NOT_CURRENT = 8,  /* names a root this machine doesn't pin */
    STARSTRUCK_ROOT_ROTATION_ERR_OLD_SIGNATURE = 9,
    STARSTRUCK_ROOT_ROTATION_ERR_NEW_SIGNATURE = 10,
    STARSTRUCK_ROOT_ROTATION_ERR_OLDER = 11        /* number not above the stored one */
};

struct starstruck_root_rotation {
    uint64_t number;     /* 1, 2, 3, ... */
    uint64_t issued_at;  /* seconds since 1970; informational, never checked */
    uint8_t old_root_key_id[STARSTRUCK_BOOT_MANIFEST_KEY_ID_SIZE];
    struct starstruck_boot_key new_root; /* key_id computed, not stored */
};

/* Structure only. On failure *out is zeroed. */
enum starstruck_root_rotation_result starstruck_root_rotation_parse(
    const void *data, size_t size, struct starstruck_root_rotation *out);

/*
 * Full check against the machine's current root and stored rotation number:
 * structure, old root is `current`, number above `stored_number`, both
 * signatures. On success *out holds the new root to pin and the number to
 * store; on failure it is zeroed. No time rules: a wrong clock must not
 * block a rotation, and replay is stopped by the number.
 */
enum starstruck_root_rotation_result starstruck_root_rotation_verify(
    const void *data, size_t size,
    const struct starstruck_boot_key *current, uint64_t stored_number,
    struct starstruck_root_rotation *out);

#endif
